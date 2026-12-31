"""V7 measurements. Override one V5 admission at a time, never a Ruby guard."""
import argparse
import math
import os
from pathlib import Path
import random
from statistics import median

from plan import logits, program
from split import robust
import wide
from wide_export import export

SHAPE = {"res": (64,16,8,3)}
MIN_GAIN = 984
MIN_NS = 1000


def override(y, horizon, waiting):
    if not 1 <= horizon <= 512:
        return False
    net = y[1]*horizon-128*y[0]
    return (net>128*MIN_NS and y[2]>=MIN_GAIN if waiting else
            net< -128*MIN_NS and y[2]<=-MIN_GAIN)


def predict(layers, x, horizon):
    return override(logits(layers,x), horizon, bool(x[52])) if horizon else False


def sites(text):
    out = []
    for line in text.splitlines():
        if not line.startswith("v7_site "):
            continue
        i,key,pc,lineno,action,anchor,compile_plan,h,*rest = map(int,line.split()[1:])
        scores,x = rest[:3],rest[3:]
        if i!=len(out) or len(x)!=64 or not 0<=h<=512 or bool(x[52])!=(anchor==16):
            raise ValueError("invalid V7 trace")
        out.append(dict(index=i,key=key,pc=pc,line=lineno,action=action,anchor=anchor,
                        compile=compile_plan,h=h,scores=scores,x=x))
    return out


def trace(build,path,row):
    text = wide.trace(build,path,row,"v7-")
    if "x" not in row:
        return
    recorded = sites(text)
    if [s["x"][:48] for s in recorded]!=row["x"] or any(s["action"]!=s["anchor"] for s in recorded):
        raise ValueError("V5 reference and trace disagree")
    row.update(x=[s["x"] for s in recorded], horizon=[s["h"] for s in recorded],
               anchor=[s["anchor"] for s in recorded])


def flip(width, index):
    return "".join("1" if j==index else "0" for j in range(width))


def sample(build,path,row,index):
    mask = flip(len(row["x"]),index)
    m = wide.timed(build,path,row,"v7-"+mask)
    if not wide.matches(m,row,mask) or m["nn_changes"]!=int(index>=0):
        return None
    # Both values are thread CPU, including any downstream compile changes.
    return [round(m["cpu_ms"]*1e6),m["compile_ns"]]


def paired(build,path,row,indices,rounds,seed):
    """Randomize the shared control and reverse the order on alternate rounds."""
    rng = random.Random(seed)
    order = [-1,*indices]
    data = {j:[] for j in order}
    for k in range(rounds):
        if k%2:
            order.reverse()
        else:
            rng.shuffle(order)
        for j in order:
            data[j].append(sample(build,path,row,j))
    before = data.pop(-1)
    if None in before:
        raise ValueError("unstable V5 anchor")
    return {j:[a+b for a,b in zip(before,times)] for j,times in data.items() if None not in times}


def gains(pairs):
    return [1-after/before for before,_,after,_ in pairs]


def qualify(build,path,row,previous,propose=None):
    trace(build,path,row)
    if "x" not in row:
        return
    row.update(status="ok",trials=[])
    eligible = [i for i,h in enumerate(row["horizon"]) if h]
    if not eligible or row["split"]=="test":
        return
    data = paired(build,path,row,eligible,4,7017+row["index"])
    candidates = []
    for i,times in data.items():
        row["trials"].append(dict(site=i,pairs=times))
        if row["split"]!="train":
            continue
        improvement = gains(times)
        # Also confirm costly false positives by the previous student.
        proposed = bool(previous and (propose(previous,row,i) if propose else
                        predict(previous["res"],row["x"][i],row["horizon"][i])))
        signed = [-v for v in improvement] if proposed else improvement
        if robust(signed,3):
            candidates.append((median(signed),i,proposed))
    if not candidates:
        return
    _,i,proposed = max(candidates)
    repeat = paired(build,path,row,[i],8,71099+row["index"]).get(i)
    if repeat:
        improvement = gains(repeat)
        signed = [-v for v in improvement] if proposed else improvement
        row["repeat"] = dict(site=i,pairs=repeat,proposed=proposed)
        if robust(signed,7):
            row["confirmed"] = dict(site=i,switch=not proposed)


def fixture(folder):
    rng = random.Random(7007)
    dims = SHAPE["res"]
    model = [([[rng.randint(-127,127) for _ in range(n)] for _ in range(m)],
              [rng.randint(-4096,4096) for _ in range(m)]) for n,m in zip(dims,dims[1:])]
    export(folder,folder/"split.h",{"res":model},SHAPE,"RB_NN_V7","residual")


if __name__=="__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build",type=Path)
    cli.add_argument("root",type=Path,nargs="?")
    cli.add_argument("goal",type=int,nargs="?")
    cli.add_argument("--previous",type=Path)
    a = cli.parse_args()
    if a.root is None:
        fixture(a.build)
    else:
        os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
        wide.collect(a.build,a.root,a.goal,a.previous,program,qualify)
