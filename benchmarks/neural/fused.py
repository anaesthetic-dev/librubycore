"""V8. Distill V7 and bypass expensive inference on high-confidence leaves."""
import argparse
import json
import os
from pathlib import Path
import random

from plan import logits, options as compile_options, program
import residual
import wide
from wide_export import export

SHAPE = {"fuse": (48,64,32,17)}
CONSULT = 17
LEAF = 255
DEPTH = 5


def features(x,h):
    """Remove every feature requiring V5 inference, including both margins."""
    buckets = [64*int(0<h<=limit) for limit in (16,32,64,128,256)]
    return x[:48]+buckets+[64*int(h>0),64*int(x[58]>32)]+x[55:]


def scores(model,x):
    y = logits(model["fuse"],x[:48])
    y[16] += sum(w*v for w,v in zip(model["skip"],x[48:],strict=True))
    return y


def options(x):
    return [a for a in compile_options(x) if a<16]+([16] if 0<x[55]<=80 else [])


def route(tree,x,path=None):
    i = 0
    for _ in range(DEPTH+1):
        if not 0<=i<len(tree):
            break
        k,t,left,right = tree[i]
        if path is not None:
            path.append(i)
        if k==LEAF:
            return t if t in options(x) else CONSULT
        if not 0<=k<64:
            break
        i = left if x[k]<=t else right
    return CONSULT


def propose(previous,row,i):
    # Confirm wrong waits AND missed waits with new paired measurements.
    x = features(row["x"][i],row["horizon"][i])
    action = route(previous["tree"],x)
    if action==CONSULT:
        action = max(options(x),key=scores(previous,x).__getitem__)
    return (action==16)!=(row["anchor"][i]==16)


def qualify(build,path,row,previous):
    residual.qualify(build,path,row,previous,propose)


def publish(folder,legacy,model):
    tree = model["tree"]
    if not 1<=len(tree)<=63:
        raise ValueError("invalid tree size")
    for i,(k,t,left,right) in enumerate(tree):
        if k==LEAF:
            if not 0<=t<=CONSULT or left or right:
                raise ValueError("invalid leaf")
        elif not (0<=k<64 and 0<=t<=127 and i<left<len(tree) and i<right<len(tree)):
            raise ValueError("invalid split")
    raw = ",".join(str(n) for node in tree for n in node)
    table = "static const uint8_t fuse_tree[] = {"+raw+"};"
    skip = model["skip"]
    if len(skip)!=16 or max(map(abs,skip))>127:
        raise ValueError("invalid skip weights")
    w,b = model["fuse"][-1]
    weights = "static const int8_t fuse_wait[] = {"+",".join(map(str,w[16]+skip))+"};"
    bias = f"static const int32_t fuse_bias = {b[16]};"
    sizes = export(folder,legacy,model,SHAPE,"RB_NN_V8","fused",extra=[weights,bias,table],shared=3)
    return sizes["fuse"]+len(skip)+4*len(tree)


def fixture(folder):
    rng = random.Random(8008)
    layers = json.loads((folder/"plan_models.json").read_text())["plan"]
    layers[-1][0][16] = [rng.randint(-127,127) for _ in range(32)]
    skip = [rng.randint(-127,127) for _ in range(16)]
    # Some leaves intentionally request an unavailable action.
    tree = [[11,0,1,2],[37,0,3,4],[LEAF,16,0,0],[LEAF,CONSULT,0,0],[LEAF,4,0,0]]
    publish(folder,folder/"residual.h",dict(fuse=layers,tree=tree,skip=skip))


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
