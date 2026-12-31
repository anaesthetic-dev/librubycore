"""V6 graph teacher, two QAT heads and bounded replay of confirmed mistakes."""
import argparse
import json
from pathlib import Path
import random
import time

import torch
from torch import nn
import torch.nn.functional as F

from lab import save
from plan import DIGITS
from plan_train import factors, fit, NA, RANK, refine, utility
from split import predict, SHAPE
from wide import records
from wide_export import export
from wide_train import dataset, Graph, Local


def replay(folder, previous, recent):
    """Two deterministic bottom-k samples. Only training rows enter either pool."""
    pool = {}
    if previous:
        pool.update((r["index"],r) for r in json.loads(previous.with_name("memory.json").read_text()))
    pool.update((r["index"],r) for r in recent)
    if any(r["split"]!="train" or r["status"]!="ok" for r in pool.values()):
        raise ValueError("non-training data in replay")
    def priority(r):
        return random.Random(6083+r["index"]).random()
    ordered = sorted(pool.values(), key=priority)
    memory = [r for r in ordered if "confirmed" not in r][:256]
    memory += [r for r in ordered if "confirmed" in r][:192]
    save(folder/"memory.json", memory)
    current = {r["index"] for r in recent}
    return recent+[r for r in memory if r["index"] not in current]


def legal(x):
    bits = (x[...,48:52]>0).long() @ torch.tensor([1,2,4,8])
    compile_mask = (torch.arange(16) & ~bits[...,None]) == 0
    wait = (x[...,8:9]>0) & (x[...,8:9]<=80/64)
    return torch.cat((compile_mask,wait),dim=-1)


def supervision(rows):
    """Pair indices in the measured plan matrix, never imputed timings."""
    pairs = []
    for r in rows:
        c = r.get("confirmed")
        if c:
            keys = list(r["costs"])
            pairs.append([keys.index(c["before"]),keys.index(c["after"])])
        else:
            pairs.append([-1,-1])
    return torch.tensor(pairs)


def students(nets, x, allowed):
    gate = nets["gate"](x[...,:48])
    opt = nets["opt"](x).masked_fill(~allowed[...,:16],-1e4)
    best = opt.amax(-1, keepdim=True)
    scores = torch.cat((opt-best,gate[...,1:]-gate[...,:1]),-1)
    return gate, opt, scores.masked_fill(~allowed,-1e4)


def distill(raw, values, eligible):
    if not eligible.any():
        return raw.new_zeros(())
    return F.cross_entropy(raw[eligible]/.06, (values[eligible]/.06).softmax(-1))


def train_epoch(nets, optimizer, data, fitting):
    for idx in torch.randperm(len(data[0])).split(64):
        x, edges, active, labels, cost, known, pairs = [v[idx] for v in data]
        if fitting:
            raw = nets["teacher"](x, edges)
            parts = factors(raw)
            loss = .003*raw.square().mean()
        else:
            allowed = legal(x)
            with torch.no_grad():
                target = refine(factors(nets["teacher"](x,edges)), edges, allowed)
                gate_target = torch.stack((target[...,:16].amax(-1),target[...,16]),-1)
            gate, opt, scores = students(nets,x,allowed)
            parts = (scores-scores[...,:1],None,None)
            loss = .08*distill(gate,gate_target,active & allowed[...,16])
            loss += .08*distill(opt,target[...,:16],active & allowed[...,1:16].any(-1))
        gain = utility(parts,edges,active,labels)
        loss += F.smooth_l1_loss(gain[known],-cost[known],beta=.045)
        proven = pairs[:,0]>=0
        if proven.any():
            delta = gain[proven].gather(1,pairs[proven])
            # Ranking only. Do not fit the optimistic size of a selected win.
            loss += .006*F.softplus((delta[:,0]-delta[:,1]+.01)/.03).mean()
        nets.zero_grad(set_to_none=True)
        loss.backward()
        nn.utils.clip_grad_norm_(optimizer.param_groups[0]["params"],1.)
        optimizer.step()


def train(root, goal, previous):
    folder = root/f"gen-{goal:06}"
    folder.mkdir(exist_ok=True)
    if (folder/"report.json").exists():
        return
    recent = list(records(root,goal,"train"))
    rows = replay(folder,previous,recent)
    valid = list(records(root,goal,"validation"))
    started = time.monotonic()
    data = (*dataset(rows,DIGITS.index),supervision(rows))
    torch.manual_seed(6006)
    nets = nn.ModuleDict({"teacher":Graph(NA*(1+2*RANK),features=64),
                          **{k:Local(d) for k,d in SHAPE.items()}})
    opts = [torch.optim.AdamW(nets["teacher"].parameters(),lr=.0008),
            torch.optim.AdamW([p for k in SHAPE for p in nets[k].parameters()],lr=.003)]
    if not fit(folder,previous,nets,opts,train_epoch,data,len(valid)):
        return
    with torch.no_grad():
        models = {k:nets[k].pack() for k in SHAPE}
        sizes = export(folder,root/"legacy.h",models,SHAPE,"RB_NN_V6","split")
        x, edges, active, labels, cost, known = dataset(valid,DIGITS.index)
        allowed = legal(x)
        parts = factors(nets["teacher"](x,edges))
        values = refine(parts,edges,allowed)
        estimates = utility(parts,edges,active,labels)
        teacher = values.argmax(-1)[active]
        student = students(nets,x,allowed)[2].argmax(-1)[active]
        raw = [v for r in valid for v in r["x"]]
        if student.tolist() != [predict(models,v) for v in raw]:
            raise ValueError("V6 QAT and exported decisions differ")
        ledger = {}
        for j,row in enumerate(valid):
            n = len(row["x"])
            ledger[str(row["index"])] = dict(
                teacher=values[j,:n].argmax(-1).tolist(),
                estimates=dict(zip(row["costs"],estimates[j,known[j]].tolist(),strict=True)))
        save(folder/"critic.json",ledger)
        report = dict(goal=goal,train=len(rows),valid=len(valid),sites=len(raw),
                      retained=len(rows)-len(recent),confirmed=sum("confirmed" in r for r in rows),
                      edges=sum(len(r["edges"]) for r in valid),bytes=sum(sizes.values()),heads=sizes,
                      params=sum(p.numel() for p in nets["teacher"].parameters()),
                      disagreements=int((student!=teacher).sum()),
                      gate_disagreements=int(((student==16)!=(teacher==16)).sum()),
                      mae=float((estimates[known]+cost[known]).abs().mean()),
                      seconds=round(time.monotonic()-started,1))
    save(folder/"report.json",report)
    print(json.dumps(report),flush=True)


if __name__=="__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    cli.add_argument("--previous",type=Path)
    args = cli.parse_args()
    torch.set_num_threads(1)
    torch.set_num_interop_threads(1)
    train(args.root,args.goal,args.previous)
