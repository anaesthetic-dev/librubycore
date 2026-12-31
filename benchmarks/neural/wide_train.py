"""Offline graph cost model and quantization-aware local policies."""
import argparse
import json
from pathlib import Path
import statistics
import time

import torch
from torch import nn
import torch.nn.functional as F

from lab import save
from wide import ACTIONS, FEATURES, records, predict
from wide_export import SHAPES, export

NA=len(ACTIONS)
WIDTH=176


def dataset(rows,decode=int):
    """One graph per program. Pad measured plans, never impute missing timings."""
    n=len(rows)
    nodes=max(len(r["x"]) for r in rows)
    plans=max(len(r["costs"]) for r in rows)
    x=torch.zeros(n,nodes,len(rows[0]["x"][0]))
    edges=torch.zeros(n,nodes,nodes)
    active=torch.zeros(n,nodes,dtype=torch.bool)
    labels=torch.zeros(n,plans,nodes,dtype=torch.long)
    cost=torch.zeros(n,plans)
    known=torch.zeros(n,plans,dtype=torch.bool)
    for i,r in enumerate(rows):
        k=len(r["x"])
        x[i,:k]=torch.tensor(r["x"])/64
        active[i,:k]=True
        for a,b in r["edges"]:
            edges[i,a,b]+=1
        for p,(plan,samples) in enumerate(r["costs"].items()):
            labels[i,p,:k]=torch.tensor(list(map(decode,plan)))
            a,b=statistics.mean(samples[:2]),statistics.mean(samples[2:])
            cost[i,p]=max(-.85,min(.85,.5*(a+b)+.2*abs(a-b)))
            known[i,p]=True
    return x,edges,active,labels,cost,known


class Graph(nn.Module):
    """Learn additive log-CPU contributions in a two-hop call context."""
    def __init__(self,outputs=NA,features=FEATURES):
        super().__init__()
        self.embed=nn.Linear(features,WIDTH)
        self.layers=nn.ModuleList(nn.Sequential(nn.Linear(WIDTH*3,WIDTH),nn.SiLU(),
            nn.Linear(WIDTH,2*WIDTH),nn.SiLU(),nn.Linear(2*WIDTH,WIDTH)) for _ in range(2))
        self.head=nn.Sequential(nn.Linear(WIDTH,WIDTH),nn.SiLU(),nn.Linear(WIDTH,outputs))

    def forward(self,x,edges):
        h=self.embed(x)
        incoming=edges.transpose(1,2)
        src=incoming/incoming.sum(-1,keepdim=True).clamp_min(1)
        dst=edges/edges.sum(-1,keepdim=True).clamp_min(1)
        for layer in self.layers:
            h=h+layer(torch.cat([h,src@h,dst@h],dim=-1))
        return self.head(h)


def rounded(x,scale,low,high):
    # Straight-through gradient. Half-up activation rounding matches C.
    x=x.clamp(low/scale,high/scale)
    q=(x.detach()*scale+.5).floor()/scale
    return x+(q-x).detach()


class Local(nn.Module):
    def __init__(self,dims):
        super().__init__()
        self.layers=nn.ModuleList(nn.Linear(n,m) for n,m in zip(dims,dims[1:]))

    def forward(self,x,qat=True):
        for i,layer in enumerate(self.layers):
            if qat:
                w=rounded(layer.weight,256,-127,127)
                b=rounded(layer.bias,16384,-2**20,2**20)
                x=F.linear(x,w,b)
            else:
                x=layer(x)
            if i!=2:
                x=rounded(x,64,0,127) if qat else x.clamp(0,127/64)
        return x

    def pack(self):
        def ints(x,scale,limit):
            return (x.detach()*scale+.5).floor().clamp(-limit,limit).int().tolist()
        return [(ints(layer.weight,256,127),ints(layer.bias,16384,2**20)) for layer in self.layers]


def mask(x):
    ok=torch.ones((*x.shape[:-1],NA),dtype=torch.bool)
    ok[...,3]=(x[...,37]>0)&(x[...,11]==0)
    ok[...,4]=(x[...,11]>0)&(x[...,3]>0)
    return ok


def plan_loss(scores,active,labels,cost,known):
    relative=scores-scores[:,:,:1]
    # Averaging bounds the scale as graphs grow. Baseline cost is exactly zero.
    parts=relative.transpose(1,2).gather(1,labels)*active[:,None,:]
    est=-parts.sum(-1)/active.sum(-1,keepdim=True)
    return F.smooth_l1_loss(est[known],cost[known],beta=.045)


def train_epoch(networks,opt,data,teacher):
    for idx in torch.randperm(len(data[0])).split(64):
        x,e,active,labels,cost,known=[v[idx] for v in data]
        if teacher:
            net=networks["teacher"]
            out=net(x,e)
            loss=plan_loss(out,active,labels,cost,known)+.005*out.square().mean()
        else:
            allowed=mask(x)
            def logits(out):
                return (out/.055).masked_fill(~allowed,-1e4)[active]
            with torch.no_grad():
                target=logits(networks["teacher"](x,e)).softmax(-1)
            loss=0
            for name in SHAPES:
                scores=networks[name](x)
                loss=loss+plan_loss(scores,active,labels,cost,known)+.15*F.cross_entropy(logits(scores),target)
        opt.zero_grad(set_to_none=True)
        loss.backward()
        nn.utils.clip_grad_norm_([p for group in opt.param_groups for p in group["params"]],
                                 1.,error_if_nonfinite=True)
        opt.step()


def train(root,goal,previous):
    folder=root/f"gen-{goal:06}"
    folder.mkdir(exist_ok=True)
    if (folder/"report.json").exists():
        return
    start=time.monotonic()
    rows=list(records(root,goal,"train"))
    valid=list(records(root,goal,"validation"))
    if not rows or not valid:
        raise ValueError("incomplete data")
    data=dataset(rows)
    torch.manual_seed(4804)
    nets=nn.ModuleDict({"teacher":Graph(),**{k:Local(d) for k,d in SHAPES.items()}})
    opts=[torch.optim.AdamW(nets["teacher"].parameters(),lr=.0008),
          torch.optim.AdamW([p for k in SHAPES for p in nets[k].parameters()],lr=.003)]
    checkpoint=folder/"state.pt"
    epoch=0
    if checkpoint.exists() or previous:
        state=torch.load(checkpoint if checkpoint.exists() else previous,
                         map_location="cpu",weights_only=True)
        nets.load_state_dict(state["nets"])
        for opt,saved in zip(opts,state["opts"]):
            opt.load_state_dict(saved)
        torch.set_rng_state(state["rng"])
        if checkpoint.exists():
            epoch=state["epoch"]
    turns,epochs=(12,28) if previous else (38,88)
    print(f"training={goal} programs={len(rows)} valid={len(valid)} resume_epoch={epoch}",flush=True)
    for i in range(epoch,epochs):
        train_epoch(nets,opts[int(i>=turns)],data,i<turns)
        torch.save(dict(epoch=i+1,nets=nets.state_dict(),opts=[o.state_dict() for o in opts],
                        rng=torch.get_rng_state()),folder/"state.tmp")
        (folder/"state.tmp").replace(checkpoint)
        if (i+1)%5==0:
            print(f"epoch={i+1}/{epochs} time={time.monotonic()-start:.1f}",flush=True)
    nets.eval()
    with torch.no_grad():
        models={k:nets[k].pack() for k in SHAPES}
        sizes=export(folder,root/"legacy.h",models)
        x,e,active,*_=dataset(valid)
        def picks(y):
            return y.masked_fill(~mask(x),-1e4).argmax(-1)[active]
        ref=picks(nets["teacher"](x,e))
        stats={}
        raw=[v for r in valid for v in r["x"]]
        for key in SHAPES:
            actions=picks(nets[key](x))
            if actions.tolist()!=[predict(models[key],v) for v in raw]:
                raise ValueError("QAT and integer decisions differ")
            stats[key]=dict(bytes=sizes[key],different_fp=int((actions!=picks(nets[key](x,False))).sum()),
                            different_teacher=int((actions!=ref).sum()))
    report=dict(goal=goal,train=len(rows),valid=len(valid),sites=len(raw),unique=len(set(map(tuple,raw))),
                edges=sum(len(r["edges"]) for r in valid),max_sites=max(len(r["x"]) for r in valid),
                params=sum(p.numel() for p in nets["teacher"].parameters()),students=stats,
                seconds=round(time.monotonic()-start,1))
    save(folder/"report.json",report)
    print(json.dumps(report),flush=True)


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    cli.add_argument("--previous",type=Path)
    args=cli.parse_args()
    torch.set_num_threads(1)
    torch.set_num_interop_threads(1)
    train(args.root,args.goal,args.previous)
