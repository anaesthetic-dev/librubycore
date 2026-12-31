"""Distill the frozen V5 + V7 controller, then learn when to skip the student."""
import argparse
import copy
import json
from pathlib import Path
import random
import re
from statistics import median
import time

import torch
from torch import nn
import torch.nn.functional as F

from fused import CONSULT, DEPTH, LEAF, features, options, publish, route, scores
from lab import save
from plan import SHAPE as PLAN
from plan_train import fit, legal
from residual import SHAPE as RES, override
from residual_train import update
from split_train import replay
from wide import records
from wide_train import Local, rounded


@torch.no_grad()
def frozen(header,name,dims):
    """Read the exact integers linked into the paired control, without a pickle."""
    net = Local(dims)
    for j,layer in enumerate(net.layers,1):
        for kind,param,scale in (("w",layer.weight,256),("b",layer.bias,16384)):
            match = re.findall(r"\b"+name+"_"+kind+str(j)+r"\[\] = \{([^}]+)\};",header)
            if len(match)!=1:
                raise ValueError("expected one frozen "+name+" layer")
            ints = torch.tensor(list(map(int,match[0].split(","))))
            param.copy_(ints.reshape_as(param)/scale)
    return net.requires_grad_(False)


class Student(nn.Module):
    """One shared trunk, 16 preserved compilation logits, one learned wait row."""
    def __init__(self,plan):
        super().__init__()
        self.plan = plan
        self.wait = nn.Linear(48,1)
        with torch.no_grad():
            self.wait.weight[:,:32].copy_(plan.layers[2].weight[16])
            self.wait.weight[:,32:].zero_()
            # Missing immediate bounds were masked out for V5. Start nested
            # sites near compile and let paired observations correct this.
            self.wait.weight[0,38] = -.45
            self.wait.bias.copy_(plan.layers[2].bias[16])

    def forward(self,x):
        h = x[:,:48]
        for layer in self.plan.layers[:2]:
            h = rounded(layer(h),64,0,127)
        compile_scores = self.plan.layers[2](h)[:,:16]
        wait = F.linear(torch.cat((h,x[:,48:]),1),rounded(self.wait.weight,256,-127,127),
                        rounded(self.wait.bias,16384,-2**20,2**20))
        return torch.cat((compile_scores,wait),1)

    def pack(self):
        layers = self.plan.pack()
        w = (self.wait.weight.detach()[0]*256+.5).floor().clamp(-127,127).int().tolist()
        layers[-1][0][16] = w[:32]
        layers[-1][1][16] = int((self.wait.bias.detach()[0]*16384+.5).floor().clamp(-2**20,2**20))
        return dict(fuse=layers,skip=w[32:])


@torch.no_grad()
def targets(rows,plan,res):
    raw,obs,anchor,horizon,verified,penalty,cal = [],[],[],[],[],[],[]
    for r in rows:
        hold = random.Random(8081+r["index"]).random()<.2
        trials = {t["site"]:t["pairs"] for t in r["trials"]}
        repeat = r.get("repeat")
        if repeat:
            trials[repeat["site"]] = repeat["pairs"]
        for i,(x,h,a) in enumerate(zip(r["x"],r["horizon"],r["anchor"],strict=True)):
            raw.append(x)
            obs.append(features(x,h))
            anchor.append(a)
            horizon.append(h)
            confirmed = r.get("confirmed",{})
            verified.append(int((a==16)^confirmed["switch"]) if i==confirmed.get("site") else -1)
            # Cost in ns of accidentally changing admission. Mask substitutions
            # have no equivalent paired measurements and need high agreement.
            pairs = trials.get(i,[])
            penalty.append(abs(median(p[0]-p[2] for p in pairs)) if pairs else 0)
            cal.append(hold)
    x = torch.tensor(raw)/64
    v = torch.tensor(obs)/64
    scores = plan(x[:,:48])
    allowed = legal(x)
    if scores.masked_fill(~allowed,-1e4).argmax(-1).tolist()!=anchor:
        raise ValueError("frozen V5 mismatch")
    extra = (res(x)*16384).round().int().tolist()
    wait = torch.tensor([(a==16)^override(y,h,a==16)
                         for a,y,h in zip(anchor,extra,horizon,strict=True)])
    masks = scores[:,:16].masked_fill(~allowed[:,:16],-1e4).argmax(-1)
    return (v,scores,torch.tensor(horizon)>0,wait,torch.tensor(verified),masks,
            torch.tensor(cal),torch.tensor(penalty))


def train_epoch(nets,optimizer,data,distilling):
    # Calibrate direct leaves on separate programs from the training split.
    fit_ids = (~data[6]).nonzero().flatten()
    for idx in fit_ids[torch.randperm(len(fit_ids))].split(128):
        x,teacher,eligible,waiting,verified,masks = [t[idx] for t in data[:6]]
        raw = nets["student"](x)
        if not eligible.any():
            continue
        best = raw.gather(1,masks[:,None]).squeeze(1)
        margin = raw[:,16]-best
        old = teacher[:,16]-best
        correct = (verified>=0) & (not distilling)
        want = torch.where(correct,verified.bool(),waiting)
        # Preserve the original confidence for stable sites. A residual flip
        # or a repeatable timing correction supplies a new target margin.
        flip = (old>0)!=want
        size = torch.where(flip|correct,.06,old.abs())
        target = torch.where(want,size,-size)
        # A nested wait score is unconstrained in V5. Do not penalize an
        # already confident compile at a site which has no immediate bound.
        diff = margin-target
        diff = torch.where((x[:,8]==0)&~want,diff.clamp_min(0),diff)
        loss = F.smooth_l1_loss(diff,torch.zeros_like(diff),beta=.03,reduction="none")
        loss = (loss*(1+2*correct+flip))[eligible].mean()
        optimizer.zero_grad(set_to_none=True)
        loss.backward()
        nn.utils.clip_grad_norm_(nets["student"].parameters(),1.)
        optimizer.step()
        update(nets["serving"],nets["student"],.97)


def best_split(x,y):
    """Weighted Gini reduction. Confusing wait with compile is more expensive."""
    n = len(x)
    counts = torch.zeros(64,128,17)
    f = torch.arange(64)[:,None]
    counts.index_put_((f,x.T,y[None,:]),torch.ones(64,n),accumulate=True)
    hist = counts.cumsum(1)
    total = hist[:,-1:]
    def purity(bins):
        size = bins.sum(-1)
        w = bins[...,16]
        return (bins.square().sum(-1)+2*(w.square()+(size-w).square()))/size.clamp_min(1)
    left = hist.sum(-1)
    gain = purity(hist)+purity(total-hist)-purity(total)
    gain.masked_fill_((left<8)|(n-left<8),-1)
    if gain.max()<=.01:
        return None
    return divmod(int(gain.argmax()),128)


def tree_for(data,labels):
    x = (data[0]*64).long()
    calibration,cost = data[6:]
    nodes,stats = [],{}
    def grow(ids,check,depth):
        i = len(nodes)
        nodes.append([LEAF,CONSULT,0,0])
        y = labels[ids]
        choice = int(torch.bincount(y,minlength=17).argmax())
        if depth<DEPTH and len(ids)>=16 and (y!=choice).any():
            split = best_split(x[ids],y)
            if split:
                k,t = split
                a,b = x[ids,k]<=t,x[check,k]<=t
                left = grow(ids[a],check[b],depth+1)
                right = grow(ids[~a],check[~b],depth+1)
                if nodes[left]!=nodes[right] or nodes[left][0]!=LEAF:
                    nodes[i] = [k,t,left,right]
                    return i
                del nodes[i+1:]
                stats.pop(str(left))
                stats.pop(str(right))
        # Reject weak leaves or ones whose measured admission misses alone
        # would consume >= 300 ns/site of the avoided inference.
        actual = labels[check]
        mismatch = (actual==16)!=(choice==16)
        loss = float(cost[check][mismatch].sum())/max(1,len(check))
        support = int((y==choice).sum())
        agree = int((actual==choice).sum())
        if (len(ids)>=8 and len(check)>=4 and support>=.94*len(ids) and
                agree>=.95*len(check) and loss<300):
            nodes[i][1] = choice
        stats[str(i)] = dict(rows=len(ids),hits=support,check=len(check),agree=agree,
                             candidate=choice,loss_ns=round(loss,2))
        return i
    grow((~calibration).nonzero().flatten(),calibration.nonzero().flatten(),0)
    return nodes,stats


@torch.no_grad()
def decisions(student,data):
    raw = student(data[0])
    allowed = legal(data[0])
    allowed[:,16] = data[2]
    return raw.masked_fill(~allowed,-1e4).argmax(-1), (raw*16384).round().int()


@torch.no_grad()
def train_report(valid,student,plan,res,model):
    data = targets(valid,plan,res)
    actions,quant = decisions(student,data)
    teacher = torch.where(data[3],16,data[5])
    direct,miss = 0,0
    for v,a,y in zip((data[0]*64).int().tolist(),actions.tolist(),quant.tolist(),strict=True):
        if y!=scores(model,v) or a!=max(options(v),key=y.__getitem__):
            raise ValueError("V8 integer mismatch")
        shortcut = route(model["tree"],v)
        if shortcut!=CONSULT:
            direct += 1
            miss += int(shortcut!=a)
    return dict(sites=len(actions),direct=direct,miss=miss,disagree=int((actions!=teacher).sum()))


def train(root,goal,previous):
    folder = root/f"gen-{goal:06}"
    folder.mkdir(exist_ok=True)
    if (folder/"report.json").exists():
        return
    start = time.monotonic()
    recent = list(records(root,goal,"train"))
    rows = replay(folder,previous,recent)
    valid = list(records(root,goal,"validation"))
    torch.manual_seed(8008)
    header = (root/"legacy.h").read_text()
    plan = frozen(header,"plan",PLAN["plan"])
    res = frozen(header,"res",RES["res"])
    student = Student(plan)
    nets = nn.ModuleDict(dict(student=student,serving=copy.deepcopy(student).requires_grad_(False)))
    opts = [torch.optim.AdamW(student.wait.parameters(),lr=lr,weight_decay=0) for lr in (.00035,.00015)]
    data = targets(rows,plan,res)
    if not fit(folder,previous,nets,opts,train_epoch,data,len(valid)):
        return
    serving = nets["serving"]
    tree,stats = tree_for(data,decisions(serving,data)[0])
    model = dict(serving.pack(),tree=tree)
    size = publish(folder,root/"legacy.h",model)
    report = train_report(valid,serving,plan,res,model)
    report.update(goal=goal,train=len(rows),calibration=int(data[6].sum()),valid=len(valid),
                  retained=len(rows)-len(recent),confirmed=sum("confirmed" in r for r in rows),
                  bytes=size,nodes=len(tree),seconds=round(time.monotonic()-start,1))
    save(folder/"leaves.json",stats)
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
