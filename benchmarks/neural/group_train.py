"""Train the loop controller on paired CPU savings, with V8 frozen."""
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

from group import predict, SHAPE
from lab import save
from plan_train import fit
from residual_train import update
from split_train import replay
from wide import records
from wide_export import export
from wide_train import Local


def labels(row):
    result = []
    for i in range(1,5):
        extra = row.get("extra")
        times = extra if extra and extra[i] else row["times"]
        if not times[i]:
            result.append((0.,0.))
            continue
        delta = [math.log(a/b) for a,b in zip(times[0],times[i],strict=True)]
        wins = sum(v>0 for v in delta)
        weight = 1. if max(wins,len(delta)-wins)*4>=len(delta)*3 else .25
        result.append((max(-.45,min(.45,median(delta))),weight))
    return result


def epoch(nets,opt,data,first):
    x,target,weight = data
    net = nets["policy"]
    for idx in torch.randperm(len(x)).split(128):
        scores = net(x[idx])
        err = F.smooth_l1_loss(scores,target[idx],beta=.04,reduction="none")
        loss = (err*weight[idx]).sum()/weight[idx].sum()
        opt.zero_grad(set_to_none=True)
        loss.backward()
        nn.utils.clip_grad_norm_(net.parameters(),1.,error_if_nonfinite=True)
        opt.step()
        update(nets["mean"],net,.95)


def train(root,goal,previous):
    folder = root/f"gen-{goal:06}"
    folder.mkdir(exist_ok=True)
    if (folder/"report.json").exists():
        return
    start = time.monotonic()
    recent = list(records(root,goal,"train"))
    rows = replay(folder,previous,recent)
    valid = list(records(root,goal,"validation"))
    torch.manual_seed(9009)
    net = Local(SHAPE["group"])
    nets = nn.ModuleDict(dict(policy=net,mean=copy.deepcopy(net).requires_grad_(False)))
    opts = [torch.optim.AdamW(net.parameters(),lr=lr) for lr in (.002,.0007)]
    x = torch.tensor([r["x"] for r in rows])/64
    y,w = torch.tensor([labels(r) for r in rows]).unbind(-1)
    if not fit(folder,previous,nets,opts,epoch,(x,y,w),len(valid)):
        return
    layers = nets["mean"].pack()
    raw = nets["mean"](torch.tensor([r["x"] for r in valid])/64)
    counts = [0]*5
    for r,values in zip(valid,(raw*16384).round().int().tolist(),strict=True):
        choice,expected = predict(layers,r["x"])
        if values!=expected:
            raise ValueError("QAT and exported group scores differ")
        counts[choice]+=1
    size = export(folder,root/"legacy.h",dict(group=layers),SHAPE,"RB_NN_V9","group")["group"]
    report = dict(goal=goal,train=len(rows),valid=len(valid),retained=len(rows)-len(recent),
                  confirmed=sum("confirmed" in r for r in rows),groups=counts,
                  bytes=size,seconds=round(time.monotonic()-start,2))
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
