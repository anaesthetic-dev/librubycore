"""Offline, single-core policy tournament. No Torch dependency in the runtime."""
import argparse
import json
import math
import random
from pathlib import Path
import time

import torch
from torch import nn
import torch.nn.functional as F

from lab import ACTIONS, ADMISSION, ADAPTIVE, save

torch.set_num_threads(1)
torch.set_num_interop_threads(1)


def examples(history, split):
    feats, edges, targets, actions, rewards, random_actions = [], [], [], [], [], []
    for r in history:
        if r["status"] != "ok" or r["split"] != split:
            continue
        index = {v["key"]: len(feats)+i for i, v in enumerate(r["nodes"])}
        if "joint_ratios" in r:
            # Supervise every node. Compare alternate actions with the
            # remaining sites held at their confirmed decisions.
            plan = r["joint_winner"]
            rng = random.Random(r["index"] + 17*r["seed"])
            for i, action in enumerate(plan):
                targets.append(len(feats)+i)
                actions.append(ADMISSION.index(action))
                random_actions.append(rng.randrange(len(ADMISSION)))
                costs = [r["joint_ratios"][",".join(plan[:i]+[a]+plan[i+1:])] for a in ADMISSION]
                rewards.append([math.log(c/costs[0]) for c in costs])
        else:
            targets.append(len(feats)+r["target"])
            actions.append(ACTIONS.index(r["winner"]))
            random_actions.append(ACTIONS.index(r["random_action"]))
            rewards.append([math.log(r["ratios"][a]) for a in ACTIONS])
        feats.extend(n["x"] for n in r["nodes"])
        edges.extend((index[a], index[b]) for a, _, b in r["edges"] if a in index and b in index)
    if not targets:
        raise RuntimeError("missing eligible " + split + " programs")
    return (torch.tensor(feats).float()/64, torch.tensor(edges, dtype=torch.long).reshape(-1,2),
            torch.tensor(targets), torch.tensor(actions), torch.tensor(rewards),
            torch.tensor(random_actions))


class Student(nn.Sequential):
    def __init__(self):
        super().__init__(nn.Linear(12,16), nn.Hardtanh(0,127/64), nn.Linear(16,3))


class Graph(nn.Module):
    """Sparse message passing. All targeted decisions are masked together at inference."""
    def __init__(self, denoise):
        super().__init__()
        self.denoise = denoise
        self.embed = nn.Linear(17 if denoise else 12,24)
        self.layers = nn.ModuleList(nn.Linear(72,24) for _ in range(2))
        self.policy = nn.Linear(24,3)
        self.critic = nn.Linear(24,3)

    def forward(self, x, edges, target, noisy=None, t=None):
        if self.denoise:
            context = x.new_zeros(len(x),5)
            context[target,:4] = F.one_hot(noisy,4).float()
            context[target,4] = t
            x = torch.cat((x,context),1)
        h = F.relu(self.embed(x))
        for layer in self.layers:
            parts = [h]
            for src,dst in (edges.T, edges.T.flip(0)):
                degree = torch.bincount(dst,minlength=len(h)).clamp_min(1)
                parts.append(torch.zeros_like(h).index_add_(0,dst,h[src])/degree[:,None])
            h = F.relu(h + layer(torch.cat(parts,1)))
        return self.policy(h[target]), self.critic(h[target])


def predict(net, data, train=False):
    x,e,k,y,log_cost,_ = data
    if isinstance(net, Student):
        return net(x[k]), None
    if not net.denoise:
        return net(x,e,k)
    if train:
        t = torch.randint(1,9,y.shape)/8
        noise = torch.rand_like(t)
        z = torch.where(noise < t, 3, torch.randint_like(y,3))
        # Learn from masked or corrupted actions, never the clean label as input.
        return net(x,e,k,z,t)
    z = torch.full_like(y,3)
    for step in range(8,0,-1):
        logits,cost = net(x,e,k,z,step/8)
        z = (logits-cost).argmax(1)
    return logits,cost


def score(data, picks):
    log = data[4].gather(1,picks[:,None]).flatten()
    return dict(cpu_ratio=math.exp(float(log.mean())), count=len(picks),
                changes=int((picks!=0).sum()), losses=int((log>math.log(1.03)).sum()))


def joint_score(picks, rows, *, fixed=False):
    # Static replay using first-visit features, without runtime inference cost.
    actions = iter(picks.tolist())
    logs, discovery = [], []
    changes = 0
    buckets = {}
    for r in rows:
        if fixed:
            changes += bool(r["fixed_samples"])
            first,second = r["fixed_rule"]
        else:
            plan = [ADMISSION[next(actions)] for _ in r["nodes"]]
            changes += any(a != "base" for a in plan)
            key = ",".join(plan)
            first,second = r["discovery"][key],r["joint_ratios"][key]
        logs.append(math.log(second))
        discovery.append(math.log(first))
        buckets.setdefault(r["lifetime"], []).append(logs[-1])
    return dict(cpu_ratio=math.exp(sum(logs)/len(logs)), count=len(logs), changes=changes,
                losses=sum(v>math.log(1.03) for v in logs),
                discovery_ratio=math.exp(sum(discovery)/len(discovery)),
                by_lifetime={k:math.exp(sum(v)/len(v)) for k,v in buckets.items()})


def pack(student):
    state = {}
    for i, layer in enumerate((student[0],student[2]),1):
        state["nn_w"+str(i)] = (layer.weight.detach()*64).round().clamp(-127,127).int()
        state["nn_b"+str(i)] = (layer.bias.detach()*4096).round().clamp(-1000000,1000000).int()
    return state


def integer_predict(q, x):
    a = (x*64).round().int()
    h = ((a@q["nn_w1"].T + q["nn_b1"]+32)//64).clamp(0,127)
    return (h@q["nn_w2"].T + q["nn_b2"]).argmax(1)


def export(q, directory, admission=False):
    # Export integer constants only. No pickle or dynamic code loading in the VM.
    lines = ["/* Generated by benchmarks/neural/train.py. Q6 weights and Q12 biases. */"]
    lines.append(f"#define RB_NN_ADMISSION_MODEL {3 if admission and ADAPTIVE else int(admission)}")
    for key,v in q.items():
        kind = "int8_t" if v.ndim==2 else "int32_t"
        dims = "".join(f"[{i}]" for i in v.shape)
        values = json.dumps(v.tolist()).replace("[","{").replace("]","}")
        lines.append(f"static const {kind} {key}{dims} = {values};")
    temp = directory/"policy.tmp"
    temp.write_text("\n".join(lines)+"\n")
    temp.replace(directory/"policy.h")
    # Test vectors include ties, clipped coordinates and unseen input combinations.
    gen = torch.Generator().manual_seed(7819)
    x = torch.cat((torch.zeros(1,12),torch.full((1,12),127),
                   torch.randint(128,(1024,12),generator=gen)))
    save(directory/"vectors.json", [x.int().tolist(),integer_predict(q,x/64).tolist()])


def train(root, generation, epochs):
    meta = json.loads((root/"replay/manifest.json").read_text())
    if meta.get("actions",list(ADMISSION)) != list(ADMISSION):
        raise ValueError("wrong RB_LAB_ADAPT for replay")
    start = time.monotonic()
    dst = root/f"gen-{generation:06}"
    dst.mkdir(exist_ok=True)
    torch.manual_seed(4701+generation)
    nets = nn.ModuleList([Graph(False),Graph(True),Student()])
    opt = torch.optim.AdamW(nets.parameters(),lr=.006)
    previous = root/f"gen-{generation-1000:06}"/"state.pt"
    checkpoint = dst/"state.pt"
    epoch = 0
    if checkpoint.exists() or previous.exists():
        state = torch.load(checkpoint if checkpoint.exists() else previous,
                           weights_only=True,map_location="cpu")
        nets.load_state_dict(state["nets"])
        opt.load_state_dict(state["opt"])
        if checkpoint.exists():
            epoch=state["epoch"]
            torch.set_rng_state(state["rng"])
    # Keep the first anchor set and a bounded window of recent challengers.
    history = []
    for name in sorted((root/"replay").glob("batch-*.json")):
        index = int(name.stem.split("-")[1])
        if index < 1000 or generation-4020 <= index < generation:
            history.extend(r for r in json.loads(name.read_text()) if r["index"]<generation
                           and (r["index"]<1000 or r["index"]>=generation-4000))
    joint = [r for r in history if r["split"] == "validation" and r["status"] == "ok"
             and "joint_ratios" in r]
    tr = examples(history,"train")
    va = examples(history,"validation")
    y = tr[3]
    costs = tr[4].clamp(-.7,.7)
    # Penalize choosing a losing arm in proportion to its measured slowdown.
    freq = torch.bincount(y,minlength=3).clamp_min(1)
    weights = (freq.max()/freq).pow(.8).clamp_max(25)
    if joint:
        # Several decisions are often tied. Avoid over-weighting a rare timing winner.
        weights = weights.sqrt()
    for ep in range(epoch,epochs):
        nets.train()
        opt.zero_grad()
        teachers = []
        loss = 0
        for net in nets:
            logits, critic = predict(net,tr,True)
            loss = loss + F.cross_entropy(logits,y,weight=weights)
            loss = loss + (logits.softmax(1)*costs).sum(1).mean()
            if critic is not None:
                # Regress all measured actions. Ignore differences inside a noise band.
                loss = loss + 3*F.smooth_l1_loss(critic,costs,beta=.05)
                margin = costs[:,None,:]-costs[:,:,None]
                logit_diff = logits[:,:,None]-logits[:,None,:]
                loss = loss + (F.softplus(-logit_diff)*margin*(margin>.03)).mean()
                teachers.append((logits-critic).detach())
            else:
                soft = torch.stack(teachers).mean(0).softmax(1)
                loss = loss + .5*F.kl_div(logits.log_softmax(1),soft,reduction="batchmean")
        if not torch.isfinite(loss):
            raise RuntimeError("training diverged")
        loss.backward()
        nn.utils.clip_grad_norm_(nets.parameters(),1.)
        opt.step()
        if (ep+1)%5==0 or ep+1==epochs:
            torch.save(dict(nets=nets.state_dict(),opt=opt.state_dict(),epoch=ep+1,
                            rng=torch.get_rng_state()),dst/"state.tmp")
            (dst/"state.tmp").replace(checkpoint)
    nets.eval()
    with torch.no_grad():
        q = pack(nets[2])
        export(q,dst,bool(joint))
        def evaluate(picks):
            return joint_score(picks,joint) if joint else score(va,picks)
        x = va[0][va[2]]
        scores = {"base":evaluate(torch.zeros_like(va[3])), "random":evaluate(va[5])}
        if joint:
            # A compiler can use this distance heuristic without a model.
            scores["span_rule"]=evaluate(torch.where((x[:,8]>0) & (x[:,8]<=80/64),2,0))
            if ADAPTIVE:
                scores["fixed_rule"]=joint_score(va[3],joint,fixed=True)
            for j,action in enumerate(ADMISSION[1:],1):
                scores[action]=evaluate(torch.full_like(va[3],j))
            picks = [ADMISSION.index(a) for r in joint for a in r["proposal"]]
            scores["retested"]=evaluate(torch.tensor(picks))
        else:
            scores["best_observed"]=score(va,va[4].argmin(1))
        for name,net in zip(("gnn","denoise","mlp"),nets):
            logits,critic = predict(net,va)
            scores[name]=evaluate((logits if critic is None else logits-critic).argmax(1))
        scores["int8"]=evaluate(integer_predict(q,x))
        champion = root/"champion.json"
        best = dict(generation=0,cpu_ratio=1.)
        if champion.exists():
            best=json.loads(champion.read_text())
            if best["generation"]:
                old = torch.load(root/f"gen-{best['generation']:06}"/"state.pt",weights_only=True)
                prev = Student()
                prev.load_state_dict({k[2:]:v for k,v in old["nets"].items() if k.startswith("2.")})
                scores["previous"]=evaluate(integer_predict(pack(prev),x))
                best["cpu_ratio"]=scores["previous"]["cpu_ratio"]
        candidate = scores["int8"]
        controls = ["span_rule",*ADMISSION] if joint else ["base"]
        if joint and ADAPTIVE:
            controls.append("fixed_rule")
        if "previous" in scores:
            controls.append("previous")
        metrics = ("cpu_ratio","discovery_ratio") if joint else ("cpu_ratio",)
        if all(candidate[k] < min(scores[c][k] for c in controls)*.995 for k in metrics):
            best = dict(generation=generation,cpu_ratio=candidate["cpu_ratio"])
        save(champion,best)
        result=dict(generation=generation,train=len(y),edges=len(tr[1]),valid=candidate["count"],
                    excluded=sum(r["status"]!="ok" for r in history),
                    training_programs=sum(r["status"]=="ok" and r["split"]=="train" for r in history),
                    seconds=round(time.monotonic()-start,3),scores=scores,champion=best)
        save(dst/"report.json",result)
        if joint:
            print("validation_cpu_ratio=" + json.dumps(
                {name:round(v["cpu_ratio"],5) for name,v in scores.items()}),flush=True)
        print(json.dumps(result),flush=True)


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("root",type=Path)
    cli.add_argument("generation",type=int)
    cli.add_argument("--epochs",type=int,default=40)
    args=cli.parse_args()
    train(args.root,args.generation,args.epochs)
