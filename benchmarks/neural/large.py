"""Offline joint admission teachers and matched 316-byte student experiments."""
import argparse
import copy
import fcntl
import hashlib
import itertools
import json
import math
from pathlib import Path
import time

import torch
from torch import nn
import torch.nn.functional as F

from lab import ADMISSION, ADAPTIVE, save
from train import Student, export, integer_predict, joint_score, pack

TEACHERS = ("dense", "graph", "diffusion")
WIDTH = 176
BATCH = 256


def replay(root, generation):
    # Match train.py's anchor and rolling window, without copying raw timings.
    groups = {"train": [], "validation": []}
    for path in sorted((root/"replay").glob("batch-*.json")):
        i = int(path.stem.split("-")[1])
        if i >= generation or (i >= 1000 and i < generation-4020):
            continue
        for row in json.loads(path.read_text()):
            i = row["index"]
            if i >= generation or (i >= 1000 and i < generation-4000):
                continue
            if row["split"] in groups and row["status"] == "ok":
                groups[row["split"]].append({k:row[k] for k in
                    ("nodes","edges","discovery","joint_ratios","lifetime")})
    return groups["train"], groups["validation"]


def inputs(rows):
    # [program, site, feature]. Padding has no self or neighbor contribution.
    x = torch.zeros(len(rows),2,12)
    valid = torch.zeros(len(rows),2,dtype=torch.bool)
    edges = torch.zeros(len(rows),2,2)
    for i,r in enumerate(rows):
        keys = {n["key"]:j for j,n in enumerate(r["nodes"])}
        if len(keys) not in (1,2):
            raise ValueError("expected one or two sites")
        for j,n in enumerate(r["nodes"]):
            x[i,j] = torch.tensor(n["x"])/64
            valid[i,j] = True
        for a,_,b in r["edges"]:
            if a in keys and b in keys:
                edges[i,keys[a],keys[b]] = 1
    return x,valid,edges


def targets(rows):
    # Use every arm. Both halves must support large gains. Wins smaller than
    # timing jitter are soft ties, with a slight preference for the default.
    values = []
    for row in rows:
        costs = []
        for p in itertools.product(ADMISSION,repeat=len(row["nodes"])):
            key = ",".join(p)
            a,b = (math.log(row[k][key]) for k in ("discovery","joint_ratios"))
            costs.append(max(-.8,min(.8, .5*(a+b)+.25*abs(a-b))) + .01*sum(v!="base" for v in p))
        if len(costs)==3:
            costs = [c if j==0 else math.inf for c in costs for j in range(3)]
        values.append(costs)
    return (-torch.tensor(values)/.075).softmax(-1)


def plan_loss(logits, target):
    loss = F.cross_entropy(logits,target)
    if not ADAPTIVE:
        return loss
    # The temperature and log CPU objective give the logits units. Fit
    # relative cost as well as rank so the default can win marginal ties.
    # In a partially masked step the reference must be a feasible plan.
    anchor = target.argmax(1,keepdim=True)
    log_target = target.clamp_min(1e-20).log()
    rel = logits-logits.gather(1,anchor)
    actual = log_target-log_target.gather(1,anchor)
    valid = target>0
    return loss + 2*F.smooth_l1_loss(-.075*rel[valid],-.075*actual[valid],beta=.05)


def context(z, t):
    return torch.cat((F.one_hot(z,4).float(), t.expand(-1,2,-1)),dim=-1)


class Teacher(nn.Module):
    """Joint distribution over plans. Shared weights make site order immaterial."""
    def __init__(self, kind):
        super().__init__()
        self.kind = kind
        if kind=="dense":
            # Each ordering sees both sites. No graph connectivity is supplied.
            self.net = nn.Sequential(nn.Linear(25,492), nn.GELU(),
                                     nn.Linear(492,492), nn.GELU(),
                                     nn.Linear(492,492), nn.GELU(), nn.Linear(492,9))
        else:
            self.embed = nn.Linear(17 if kind=="diffusion" else 12,WIDTH)
            self.layers = nn.ModuleList(nn.Sequential(nn.Linear(4*WIDTH,WIDTH),
                                       nn.LayerNorm(WIDTH),nn.GELU()) for _ in range(4))
            self.out = nn.Linear(WIDTH,9)

    def forward(self, x, valid, edges, z=None, t=None):
        mask = valid.unsqueeze(-1)
        if self.kind=="dense":
            pair = torch.cat((x,x.flip(1),mask.flip(1).float()),dim=-1)
            logits = self.net(pair)
        else:
            if z is not None:
                x = torch.cat((x,context(z,t)),dim=-1)
            h = self.embed(x)*mask
            for layer in self.layers:
                messages = torch.cat((h,h.flip(1),edges@h,edges.transpose(1,2)@h),dim=-1)
                h = h + .5*layer(messages)*mask
            logits = self.out(h)
        v = logits.reshape(-1,2,3,3)
        pair = .5*(v[:,0]+v[:,1].transpose(1,2))
        scores = torch.where(mask[:,1:],pair,v[:,0])
        # A singleton has just three plans in column zero.
        absent = (~mask[:,1:]) & (torch.arange(3)>0)
        return scores.masked_fill(absent,-1e4).flatten(1)

    def loss(self, data, y):
        if self.kind!="diffusion":
            return plan_loss(self(*data),y)
        # Two-step absorbing-mask diffusion. At step one reveal exactly one
        # sampled action on a pair and learn the conditional for the other.
        x,valid,_ = data
        indices = torch.multinomial(y,1)
        clean = torch.cat((indices//3,indices%3),1)
        partial = valid[:,1] & (torch.rand(len(x))<.5)
        reveal = F.one_hot(torch.randint(2,(len(x),)),2).bool() & partial[:,None]
        z = torch.where(reveal,clean,3)
        t = (1-.5*partial.float()).view(-1,1,1)
        allowed = compatible(z)
        logits = self(*data,z,t).masked_fill(~allowed,-1e4)
        conditional = y * allowed
        return plan_loss(logits,conditional/conditional.sum(-1,keepdim=True))

    def distribution(self, data):
        if self.kind!="diffusion":
            return self(*data).softmax(-1)
        # Start entirely masked. Marginalize over each possible first reveal
        # instead of feeding any measured action into validation.
        x,valid,_ = data
        z = torch.full(valid.shape,3,dtype=torch.long)
        t = torch.ones(len(x),1,1)
        first = self(*data,z,t).softmax(-1)
        prob = marginal(first)
        refined = torch.zeros_like(first)
        for site in range(2):
            for action in range(3):
                known = z.clone()
                known[:,site] = action
                logits = self(*data,known,t*.5).masked_fill(~compatible(known),-1e4)
                refined += .5*prob[:,site,action,None]*logits.softmax(-1)
        return torch.where(valid[:,1:],refined,first)


def compatible(z):
    actions = torch.arange(3)
    ok = (z[:,:,None]==3) | (z[:,:,None]==actions)
    return (ok[:,0,:,None] & ok[:,1,None,:]).flatten(1)


def marginal(p):
    matrix = p.view(-1,3,3)
    return torch.stack((matrix.sum(2),matrix.sum(1)),dim=1)


def score_teacher(prob, valid, rows):
    k = prob.argmax(1)
    if ADAPTIVE:
        # Estimate risk-adjusted log CPU time relative to the normal JIT.
        logp = prob.clamp_min(1e-20).log()
        delta = -.075*(logp.gather(1,k[:,None])-logp[:,:1]).flatten()
        k = torch.where(delta < math.log(.985),k,0)
    result = joint_score(torch.stack((k//3,k%3),1)[valid], rows)
    if ADAPTIVE:
        result["forecast_ratio"] = math.exp(float(torch.where(k!=0,delta,0.).mean()))
    return result


def step(loss, model, optimizer):
    optimizer.zero_grad(set_to_none=True)
    loss.backward()
    for net in model.values():
        nn.utils.clip_grad_norm_(net.parameters(),1.,error_if_nonfinite=True)
    optimizer.step()


def tournament(root, generation, epochs, student_epochs):
    start = time.monotonic()
    original = json.loads((root/f"gen-{generation:06}/report.json").read_text())
    if original["generation"] != generation:
        raise ValueError("reference generation mismatch")
    rows, validation = replay(root,generation)
    if len(rows)!=original["training_programs"] or len(validation)!=original["valid"]:
        raise ValueError("reference split mismatch")
    tr,va = inputs(rows), inputs(validation)
    y = targets(rows)
    dst = root/"large"/f"gen-{generation:06}"
    dst.mkdir(parents=True,exist_ok=True)
    checkpoint = dst/"state.pt"
    if (dst/"report.json").exists():
        return
    torch.manual_seed(4701)
    teachers = nn.ModuleDict({k:Teacher(k) for k in TEACHERS})
    initial = Student()
    students = nn.ModuleDict({k:copy.deepcopy(initial) for k in ("direct",*TEACHERS)})
    nets = nn.ModuleDict({"teachers":teachers,"students":students})
    large_opt = torch.optim.AdamW(teachers.parameters(),lr=.0008)
    small_opt = torch.optim.AdamW(students.parameters(),lr=.012)
    epoch = 0
    previous = dst.parent/f"gen-{generation-1000:06}"/"state.pt"
    if checkpoint.exists() or previous.exists():
        state = torch.load(checkpoint if checkpoint.exists() else previous,
                           weights_only=True,map_location="cpu")
        nets.load_state_dict(state["nets"])
        large_opt.load_state_dict(state["large"])
        small_opt.load_state_dict(state["small"])
        if checkpoint.exists():
            epoch = state["epoch"]
            torch.set_rng_state(state["rng"])
        del state
    if not epoch:
        torch.manual_seed(4701+generation)
    params = {k:sum(p.numel() for p in v.parameters()) for k,v in teachers.items()}
    print(f"large generation={generation} params={params} resume={epoch} programs={len(rows)}",flush=True)

    def save_state(done):
        torch.save(dict(nets=nets.state_dict(),large=large_opt.state_dict(),
                        small=small_opt.state_dict(),epoch=done,rng=torch.get_rng_state()),
                   dst/"state.tmp")
        (dst/"state.tmp").replace(checkpoint)
        print(f"large checkpoint={generation} epoch={done} seconds={time.monotonic()-start:.1f}",flush=True)

    for ep in range(epoch,epochs):
        for idx in torch.randperm(len(rows)).split(BATCH):
            batch = tuple(a[idx] for a in tr)
            loss = sum(net.loss(batch,y[idx]) for net in teachers.values())
            step(loss,teachers,large_opt)
        if (ep+1)%5==0 or ep+1==epochs:
            save_state(ep+1)

    teachers.eval()
    with torch.no_grad():
        targets_by_net = {"direct":marginal(y)[tr[1]]}
        scores = {k:original["scores"][k] for k in ("base","span_rule","gnn","denoise","int8")}
        if ADAPTIVE:
            scores["fixed_rule"] = original["scores"]["fixed_rule"]
            scores["lean"] = original["scores"]["lean"]
        for k,net in teachers.items():
            prob = net.distribution(tr)
            targets_by_net[k] = marginal(.8*prob+.2*y)[tr[1]]
            scores["large_"+k] = score_teacher(net.distribution(va),va[1],validation)

    x = tr[0][tr[1]]
    for ep in range(max(epoch,epochs),epochs+student_epochs):
        loss = sum(F.cross_entropy(model(x),targets_by_net[k]) for k,model in students.items())
        step(loss,students,small_opt)
        if (ep+1)%5==0 or ep+1==epochs+student_epochs:
            save_state(ep+1)

    with torch.no_grad():
        x = va[0][va[1]]
        for k,model in students.items():
            q = pack(model)
            out = dst/k
            out.mkdir(exist_ok=True)
            export(q,out,admission=True)
            scores["fp32_"+k] = joint_score(model(x).argmax(1),validation)
            scores["int8_"+k] = joint_score(integer_predict(q,x),validation)
    elapsed = round(time.monotonic()-start,2)
    result = dict(generation=generation,params=params,train=len(rows),valid=len(validation),
                  epochs=epochs,student_epochs=student_epochs,seconds=elapsed,scores=scores)
    save(dst/"report.json",result)
    print(f"large validation={generation} seconds={elapsed} cpu_ratio="+json.dumps(
        {k:round(v["cpu_ratio"],5) for k,v in scores.items()}),flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("root",type=Path)
    parser.add_argument("generation",type=int)
    parser.add_argument("--epochs",type=int,default=15)
    parser.add_argument("--student-epochs",type=int,default=60)
    args = parser.parse_args()
    if args.generation<1000 or args.generation%1000 or min(args.epochs,args.student_epochs)<1:
        parser.error("invalid schedule")
    with (args.root/"replay/lab.lock").open("a") as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        directory = args.root/"large"
        directory.mkdir(exist_ok=True)
        manifest = directory/"manifest.json"
        def digest(p):
            return hashlib.sha256(p.read_bytes()).hexdigest()
        dataset = json.loads((args.root/"replay/manifest.json").read_text())
        if dataset.get("actions") != list(ADMISSION):
            raise ValueError("wrong RB_LAB_ADAPT for replay")
        config = dict(epochs=args.epochs,student_epochs=args.student_epochs,
                      script=digest(Path(__file__)),replay=digest(args.root/"replay/manifest.json"))
        if not manifest.exists():
            save(manifest,config)
        if json.loads(manifest.read_text())!=config:
            raise SystemExit("use a fresh large experiment directory for different code or settings")
        tournament(args.root,args.generation,args.epochs,args.student_epochs)
