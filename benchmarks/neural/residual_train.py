"""Train a smoothed graph teacher and a conservative V5 residual on one CPU."""
import argparse
import copy
import json
import math
from pathlib import Path
from statistics import median
import time

import torch
from torch import nn
import torch.nn.functional as F

from lab import save
from plan import logits
from plan_train import fit
from residual import override, SHAPE
from split_train import replay
from wide import records
from wide_export import export
from wide_train import Graph, Local

# Exponential averages over optimizer steps. The EMA modules and optimizer RNG
# live in the same epoch checkpoint, including during the very first cut.
TEACHER_DECAY = .98
STUDENT_DECAY = .95


def target(samples, waiting, horizon):
    """Always orient the labels as compile vs wait, independent of the anchor."""
    cost, rate, advantage = [],[],[]
    for a,ac,b,bc in samples:
        w,wc,c,cc = (a,ac,b,bc) if waiting else (b,bc,a,ac)
        cost.append(cc-wc)
        rate.append(((w-wc)-(c-cc))/horizon)
        advantage.append(math.log(w/c))
    # INT32 outputs are in ns, 128 * ns per estimated visit and 4 * Q14
    # log advantage. Keep disagreements near zero instead of forcing a winner.
    wins = sum(v>0 for v in advantage)
    decisive = max(wins,len(samples)-wins)*4 >= 3*len(samples)
    gain = median(advantage) if decisive else 0.
    return [max(-4.,min(4.,median(cost)/16384)),
            max(-6.,min(6.,median(rate)/128)),
            max(-2.,min(2.,4*gain))]


def tensors(rows):
    batch = len(rows)
    width = max(len(r["x"]) for r in rows)
    x = torch.zeros(batch,width,64)
    edges = torch.zeros(batch,width,width)
    y = torch.zeros(batch,width,3)
    weight = torch.zeros(batch,width)
    for i,r in enumerate(rows):
        x[i,:len(r["x"])] = torch.tensor(r["x"])/64
        for a,b in r["edges"]:
            edges[i,a,b] += 1
        for sample in r["trials"]:
            j = sample["site"]
            repeat = r.get("repeat")
            # Use the fresh measurement even if it refutes the selected win.
            pairs = repeat["pairs"] if repeat and repeat["site"]==j else sample["pairs"]
            y[i,j] = torch.tensor(target(pairs,r["anchor"][j]==16,r["horizon"][j]))
            weight[i,j] = 2. if r.get("confirmed",{}).get("site")==j else 1.
    return x,edges,y,weight


@torch.no_grad()
def update(average, net, decay):
    for a,b in zip(average.parameters(),net.parameters(),strict=True):
        a.lerp_(b,1.-decay)


def error(pred, target):
    # The relative advantage is the most directly observable signal.
    diff = F.smooth_l1_loss(pred,target,reduction="none",beta=.1)
    return .3*diff[:,0]+.25*diff[:,1]+2*diff[:,2]


def train_epoch(nets, optimizer, data, fitting):
    for idx in torch.randperm(len(data[0])).split(64):
        x,edges,y,w = [v[idx] for v in data]
        measured = w>0
        if not measured.any():
            continue
        if fitting:
            net,avg,decay = nets["teacher"],nets["ema"],TEACHER_DECAY
            loss = error(net(x,edges)[measured],y[measured])
        else:
            net,avg,decay = nets["student"],nets["serving"],STUDENT_DECAY
            pred = net(x[measured])
            with torch.no_grad():
                target_y = nets["ema"](x,edges)[measured]
            loss = .65*error(pred,target_y)+.35*error(pred,y[measured])
        loss = (loss*w[measured]).sum()/w.sum()
        optimizer.zero_grad(set_to_none=True)
        loss.backward()
        nn.utils.clip_grad_norm_(net.parameters(),1.)
        optimizer.step()
        update(avg,net,decay)


@torch.no_grad()
def evaluate(nets,folder,valid,model):
    x,edges,y,w = tensors(valid)
    teacher = nets["ema"](x,edges)
    student = nets["serving"](x)
    # Compare every integer output, including ineligible sites, to the QAT
    # computation. Timed inference skips sites with unknown or long spans.
    quant = (student*16384).round().int().tolist()
    smooth = (teacher*16384).round().int().tolist()
    ledger,disagree,eligible,changes = {},0,0,0
    for i,r in enumerate(valid):
        decisions = []
        for j,v in enumerate(r["x"]):
            h = r["horizon"][j]
            if quant[i][j]!=logits(model,v):
                raise ValueError(f"residual QAT mismatch at {r['index']} site {j}")
            if h:
                a,b = [override(z[i][j],h,v[52]) for z in (smooth,quant)]
                disagree += int(a!=b)
                changes += int(b)
                eligible += 1
            decisions.append(smooth[i][j])
        ledger[str(r["index"])] = decisions
    save(folder/"critic.json",ledger)
    mask = w>0
    return dict(disagreements=disagree,eligible=eligible,changes=changes,
                mae=float((teacher[mask][:,2]-y[mask][:,2]).abs().mean()/4))


def train(root, goal, previous):
    folder = root/f"gen-{goal:06}"
    folder.mkdir(exist_ok=True)
    if (folder/"report.json").exists():
        return
    started = time.monotonic()
    recent = [r for r in records(root,goal,"train") if r["trials"]]
    rows = replay(folder,previous,recent)
    valid = list(records(root,goal,"validation"))
    torch.manual_seed(7007)
    teacher = Graph(3,features=64)
    student = Local(SHAPE["res"])
    # Initialize the small output head close to abstention.
    nn.init.zeros_(student.layers[-1].bias)
    nn.init.normal_(student.layers[-1].weight,std=.01)
    nets = nn.ModuleDict(dict(teacher=teacher,ema=copy.deepcopy(teacher).requires_grad_(False),
                              student=student,serving=copy.deepcopy(student).requires_grad_(False)))
    opts = [torch.optim.AdamW(net.parameters(),lr=lr)
            for net,lr in ((teacher,.0008),(student,.003))]
    if not fit(folder,previous,nets,opts,train_epoch,tensors(rows),len(valid)):
        return
    model = nets["serving"].pack()
    sizes = export(folder,root/"legacy.h",{"res":model},SHAPE,"RB_NN_V7","residual")
    report = evaluate(nets,folder,valid,model)
    report.update(goal=goal,train=len(rows),valid=len(valid),sites=sum(len(r["x"]) for r in valid),
                  retained=len(rows)-len(recent),confirmed=sum("confirmed" in r for r in rows),
                  trials=sum(len(r["trials"]) for r in rows),extra=sizes["res"],bytes=6116+sizes["res"],
                  params=sum(p.numel() for p in teacher.parameters()),teacher_decay=TEACHER_DECAY,
                  student_decay=STUDENT_DECAY,seconds=round(time.monotonic()-started,1))
    save(folder/"report.json",report)
    print(json.dumps(report),flush=True)


if __name__=="__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    cli.add_argument("--previous",type=Path)
    a = cli.parse_args()
    torch.set_num_threads(1)
    torch.set_num_interop_threads(1)
    train(a.root,a.goal,a.previous)
