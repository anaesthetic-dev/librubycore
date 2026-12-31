"""Offline V5 graph critic and distillation to a single cheap site decision."""
import argparse
import json
from pathlib import Path
import time

import torch
from torch import nn
import torch.nn.functional as F

from lab import save
from plan import DIGITS, SHAPE, predict
from wide import records
from wide_export import export
from wide_train import Graph, Local, dataset

NA, RANK = len(DIGITS), 4


def legal(x):
    actions = torch.arange(NA)
    return (((actions & 1 == 0) | ((x[..., 3:4] > 0) & (x[..., 11:12] > 0))) &
            ((actions & 4 == 0) | (x[..., 37:38] > 0)) &
            ((actions != 16) | ((x[..., 8:9] > 0) & (x[..., 8:9] <= 80/64))))


def factors(raw):
    """A unary value per combination and directed low-rank edge potentials."""
    scores = raw.reshape(*raw.shape[:2], NA, 1+2*RANK)
    scores = scores - scores[..., :1, :]
    return scores[..., 0], scores[..., 1:1+RANK], scores[..., 1+RANK:]


def utility(parts, edges, active, labels):
    score, left, right = parts
    # A plan changes the contribution of an edge only when both ends change.
    # Rows are callers, columns callees. Padding has no edges or contribution.
    total = (score.transpose(1, 2).gather(1, labels)*active[:, None]).sum(-1)
    if left is not None:
        batch = torch.arange(len(active))[:, None, None]
        node = torch.arange(active.size(1))
        src = left[batch, node, labels]
        dst = right[batch, node, labels]
        total = total + (src * (edges[:, None] @ dst)).sum((-1, -2))
    return total / active.sum(-1, keepdim=True)


def refine(parts, edges, allowed):
    """Three parallel conditional updates from the ordinary JIT plan."""
    score, left, right = parts
    out = score
    for _ in range(3):
        prob = (out/.06).masked_fill(~allowed, -1e4).softmax(-1)[..., None]
        child = edges @ (right*prob).sum(-2)
        parent = edges.transpose(1, 2) @ (left*prob).sum(-2)
        out = score + (left*child.unsqueeze(2) + right*parent.unsqueeze(2)).sum(-1)
    return out.masked_fill(~allowed, -1e4)


def train_epoch(nets, optimizer, data, fitting):
    for idx in torch.randperm(len(data[0])).split(64):
        x, edges, active, labels, cost, known = [v[idx] for v in data]
        if fitting:
            raw = nets["teacher"](x, edges)
            parts = factors(raw)
            loss = .003*raw.square().mean()
        else:
            allowed = legal(x)
            with torch.no_grad():
                target = refine(factors(nets["teacher"](x, edges)), edges, allowed)
            raw = nets["plan"](x)
            score = raw - raw[..., :1]
            parts = (score, None, None)
            loss = .08*F.cross_entropy((score/.06).masked_fill(~allowed, -1e4)[active],
                                       (target[active]/.06).softmax(-1))
        gain = utility(parts, edges, active, labels)
        loss = loss + F.smooth_l1_loss(gain[known], -cost[known], beta=.045)
        nets.zero_grad(set_to_none=True)
        loss.backward()
        nn.utils.clip_grad_norm_(nets["teacher" if fitting else "plan"].parameters(), 1.)
        optimizer.step()


def fit(folder, previous, nets, opts, step, data, nvalid):
    """Resume an interrupted cut exactly, including optimizer and shuffle state."""
    root = folder.parent
    goal = int(folder.name[4:])
    ntrain = len(data[0])
    started = time.monotonic()
    checkpoint = folder/"state.pt"
    epoch = 0
    if checkpoint.exists() or previous:
        state = torch.load(checkpoint if checkpoint.exists() else previous,
                           map_location="cpu", weights_only=True)
        nets.load_state_dict(state["nets"])
        for opt, saved in zip(opts, state["opts"]):
            opt.load_state_dict(saved)
        torch.set_rng_state(state["rng"])
        if checkpoint.exists():
            epoch = state["epoch"]
    turns, epochs = (12, 28) if previous else (38, 88)
    print(f"training={goal} programs={ntrain} valid={nvalid} resume_epoch={epoch}", flush=True)
    for i in range(epoch, epochs):
        if (root/"replay/STOP").exists():
            return
        step(nets, opts[int(i >= turns)], data, i < turns)
        torch.save(dict(epoch=i+1, nets=nets.state_dict(), opts=[o.state_dict() for o in opts],
                        rng=torch.get_rng_state()), folder/"state.tmp")
        (folder/"state.tmp").replace(checkpoint)
        if (i+1)%5 == 0:
            print(f"epoch={i+1}/{epochs} time={time.monotonic()-started:.1f}", flush=True)
    nets.eval()
    return True


def train(root, goal, previous):
    folder = root/f"gen-{goal:06}"
    folder.mkdir(exist_ok=True)
    if (folder/"report.json").exists():
        return
    rows = list(records(root, goal, "train"))
    valid = list(records(root, goal, "validation"))
    started = time.monotonic()
    data = dataset(rows, DIGITS.index)
    torch.manual_seed(5005)
    nets = nn.ModuleDict({"teacher": Graph(NA*(1+2*RANK)), "plan": Local(SHAPE["plan"])})
    opts = [torch.optim.AdamW(nets[name].parameters(), lr=lr)
            for name, lr in (("teacher", .0008), ("plan", .003))]
    if not fit(folder, previous, nets, opts, train_epoch, data, len(valid)):
        return
    with torch.no_grad():
        models = {"plan": nets["plan"].pack()}
        sizes = export(folder, root/"legacy.h", models, SHAPE, "RB_NN_V5", "plan")
        x, edges, active, labels, cost, known = dataset(valid, DIGITS.index)
        allowed = legal(x)
        parts = factors(nets["teacher"](x, edges))
        values = refine(parts, edges, allowed)
        estimates = utility(parts, edges, active, labels)
        teacher = values.argmax(-1)[active]
        student = nets["plan"](x).masked_fill(~allowed, -1e4).argmax(-1)[active]
        raw = [v for r in valid for v in r["x"]]
        if student.tolist() != [predict(models["plan"], v) for v in raw]:
            raise ValueError("V5 QAT and exported decisions differ")
        # The validation ledger never enters training, search or checkpoint ranking.
        ledger = {}
        for j, row in enumerate(valid):
            n = len(row["x"])
            ledger[str(row["index"])] = dict(
                teacher=values[j, :n].argmax(-1).tolist(),
                estimates=dict(zip(row["costs"], estimates[j, known[j]].tolist(), strict=True)))
        save(folder/"critic.json", ledger)
        report = dict(goal=goal, train=len(rows), valid=len(valid), sites=len(raw),
                      edges=sum(len(r["edges"]) for r in valid), bytes=sizes["plan"],
                      params=sum(p.numel() for p in nets["teacher"].parameters()),
                      disagreements=int((student != teacher).sum()),
                      mae=float((estimates[known]+cost[known]).abs().mean()),
                      seconds=round(time.monotonic()-started, 1))
    save(folder/"report.json", report)
    print(json.dumps(report), flush=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("root", type=Path)
    cli.add_argument("goal", type=int)
    cli.add_argument("--previous", type=Path)
    args = cli.parse_args()
    torch.set_num_threads(1)
    torch.set_num_interop_threads(1)
    train(args.root, args.goal, args.previous)
