"""V6. Admission before analysis, legal optimizations after analysis."""
import argparse
import math
import os
from pathlib import Path
import random
from statistics import median

from plan import DIGITS, logits, program
import wide
from wide_export import export

SHAPE = {"gate": (48, 16, 8, 2), "opt": (64, 64, 32, 16)}


def mask(x):
    return sum(1 << i for i in range(4) if x[48+i])


def options(x):
    allowed = mask(x)
    return [a for a in range(16) if not a & ~allowed] + ([16] if 0 < x[8] <= 80 else [])


def scores(gate, opt, legal):
    # Compare margin to the best legal compilation, not absolute logits of
    # independently trained networks. On a tie, admission favors compilation.
    best = max(opt[a] for a in legal if a < 16)
    return [v-best for v in opt]+[gate[1]-gate[0]]


def predict(models, x):
    if 0 < x[8] <= 80:
        a,b = logits(models["gate"], x[:48])
        if b > a:
            return 16
    return max((a for a in options(x) if a < 16), key=logits(models["opt"], x).__getitem__)


def incumbent(row, previous):
    if previous:
        return "".join(DIGITS[predict(previous, x)] for x in row["x"])
    return "".join("w" if 0 < x[8] <= 64 else DIGITS[mask(x)] for x in row["x"])


def plans(row, previous):
    rng = random.Random(6011+row["index"])
    legal = [options(x) for x in row["x"]]
    start = incumbent(row, previous)
    choices = dict.fromkeys(("0"*len(start), start,
                             "".join("w" if 16 in opts else "0" for opts in legal)))
    for bits in (15, 1, 2, 4, 8, 14, 13, 11, 7):
        choices["".join(DIGITS[bits & mask(x)] for x in row["x"])] = None
    # Always test the other admission decision at sampled sites. Random
    # neighboring mutations can also improve the joint cost model.
    sites = [j for j,opts in enumerate(legal) if len(opts)>1]
    for j in rng.sample(sites, min(5,len(sites))):
        alts = [DIGITS[a] for a in legal[j] if DIGITS[a]!=start[j]]
        for action in dict.fromkeys((rng.choice(alts), "w" if "w" in alts else "0")):
            choices[start[:j]+action+start[j+1:]] = None
    for edge in rng.sample(row["edges"], min(2,len(row["edges"]))):
        p = list(start)
        for j in edge:
            p[j] = DIGITS[rng.choice(legal[j])]
        choices["".join(p)] = None
    return list(choices)


def robust(gains, wins):
    half = len(gains)//2
    return (sum(v>0 for v in gains)>=wins and
            min(median(gains[:half]),median(gains[half:])) > .01)


def confirm(build, path, row, start):
    """Select at most one error, then independently remeasure in AB/BA order."""
    costs = row["costs"]
    if start not in costs:
        return
    candidates = []
    for p,ts in costs.items():
        diff = [j for j,c in enumerate(p) if c!=start[j]]
        if len(diff)!=1:
            continue
        gains = [1-math.exp(t-b) for t,b in zip(ts,costs[start])]
        if robust(gains, 3):
            candidates.append((median(gains),p,diff[0]))
    if not candidates:
        return
    _,alt,j = max(candidates)
    gains = []
    for k in range(8):
        cpu = {}
        for p in ((alt,start) if k%2 else (start,alt)):
            m = wide.timed(build, path, row, "v6-"+p)
            if not wide.matches(m,row,p):
                return
            cpu[p] = m["cpu_ms"]
        gains.append(1-cpu[alt]/cpu[start])
    if robust(gains, 7):
        row["confirmed"] = dict(site=j, before=start, after=alt, gains=gains)


def qualify(build, path, row, previous):
    wide.qualify(build, path, row, previous, prefix="v6-", propose=plans)
    if row["status"]=="ok" and row["split"]=="train":
        confirm(build, path, row, incumbent(row, previous))


def fixture(folder):
    rng = random.Random(6006)
    models = {k: [([[rng.randint(-127,127) for _ in range(n)] for _ in range(m)],
                   [rng.randint(-4096,4096) for _ in range(m)]) for n,m in zip(d,d[1:])]
              for k,d in SHAPE.items()}
    export(folder,folder/"plan.h",models,SHAPE,"RB_NN_V6","split")


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build", type=Path)
    cli.add_argument("root", type=Path, nargs="?")
    cli.add_argument("goal", type=int, nargs="?")
    cli.add_argument("--previous", type=Path)
    args = cli.parse_args()
    if args.root is None:
        fixture(args.build)
    else:
        os.sched_setaffinity(0, {min(os.sched_getaffinity(0))})
        wide.collect(args.build, args.root, args.goal, args.previous, program, qualify)
