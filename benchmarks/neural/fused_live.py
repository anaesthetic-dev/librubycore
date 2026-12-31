"""Measure fusion and routing separately. The shadow pays for the net regardless."""
import argparse
from collections import Counter
import json
import math
import os
from pathlib import Path
from statistics import mean, median
import tempfile

from fused import CONSULT, features, options, route, scores
from lab import measure, save
from plan_live import locate
from plan_verify import verify
from wide import LIVES, records
from wide_live import compare, summarize

POLICIES = ("base","wide-rule","v5-model","v7-model","v8-full","v8-shadow","v8-model")
PAIRS = dict(fusion=("v8-full","v7-model"),routing=("v8-model","v8-full"),
             skipped=("v8-model","v8-shadow"),v5=("v8-model","v5-model"),
             v7=("v8-model","v7-model"),jit=("v8-model","base"))


def ratio(row,tag):
    a,b = PAIRS[tag]
    return median(x/y for x,y in zip(row["times"][a],row["times"][b],strict=True))


def summary(rows):
    result = {}
    for tag in PAIRS:
        values = [ratio(r,tag) for r in rows]
        result[tag] = dict(n=len(rows),wins=sum(t<1 for t in values),
                           ratio=math.exp(mean(map(math.log,values))))
    return result


def trace(build,path,row,model,mode="model"):
    path.write_text(row["source"])
    metrics,text = measure(build,path,row["checksum"],row["count"],"v8-log-"+mode)
    src = row["source"].splitlines()
    sites = []
    for line in text.splitlines():
        words = line.split()
        if not words:
            continue
        if words[0]=="v8_site":
            i,key,pc,lineno,action,h,consulted,*data = map(int,words[1:])
            x,out = data[:64],data[64:]
            if i!=len(sites) or len(x)!=64 or not 0<=h<=512 or features(x,h)!=x:
                raise ValueError("bad V8 observation")
            path_ids = []
            bypass = CONSULT if mode=="full" else route(model["tree"],x,path_ids)
            need = bypass==CONSULT or mode=="shadow"
            # Replay on the same inputs, including the net skipped by the VM.
            y = scores(model,x)
            full = max(options(x),key=y.__getitem__)
            if (consulted!=need or out!=(y if need else []) or
                    action!=(full if bypass==CONSULT else bypass)):
                raise ValueError(f"V8 parity mismatch on {row['index']} site {i}")
            sites.append(dict(index=i,key=key,pc=pc,action=action,full=full,h=h,x=x,
                              direct=bypass!=CONSULT,consulted=consulted,route=path_ids,
                              scores=y,status="deferred" if action==16 else "missing",
                              **locate(src,lineno)))
        elif words[0]=="v8_emit":
            _,i,status,size,guards,*_ = words
            sites[int(i)].update(status=status,size=int(size),guards=int(guards))
    if (not sites or len(sites)!=metrics["nn_visits"] or metrics["vm_steps"]!=row["steps"] or
            any(s["status"]=="missing" for s in sites) or
            metrics["nn_direct"]!=sum(s["direct"] for s in sites) or
            metrics["nn_infers"]!=sum(s["consulted"] for s in sites) or
            metrics["nn_proposals"]!=sum(s["action"]!=s["full"] for s in sites if s["consulted"])):
        raise ValueError("incomplete V8 trace")
    return dict(index=row["index"],family=row["family"],lifetime=row["lifetime"],sites=sites,
                path=metrics["nn_path"],steps=row["steps"],checksum=row["checksum"])


def timed_panel(build,r,path):
    audit = {}
    def inspect(i,mode,m):
        if not mode.startswith("v8-"):
            return
        n,d,k = m["nn_visits"],m["nn_direct"],m["nn_infers"]
        if (k!=(n-d if mode=="v8-model" else n) or (mode=="v8-full" and d)):
            raise ValueError("inference count mismatch")
        audit[i,mode] = (n,d,m["nn_watch"],m["nn_wakes"],m["code_bytes"],m["native"],m["exits"])
    sample = compare(build,r,path,POLICIES,rounds=8,inspect=inspect)
    for i in range(8):
        if audit[i,"v8-shadow"]!=audit[i,"v8-model"]:
            raise ValueError(f"V8 shadow changed execution on {r['index']}")
    sample["visits"],sample["direct"] = audit[0,"v8-model"][:2]
    return sample


def check(build,root,goal):
    folder = root/f"gen-{goal:06}"
    model = json.loads((folder/"fused_models.json").read_text())
    speeds = verify(build,folder,v8=True)
    valid = list(records(root,goal,"validation"))
    fixed = [r for r in valid if r["index"]<200]
    recent = [r for r in valid if r["index"]>=200][-40:]
    if len(fixed)!=40 or set(r["lifetime"] for r in fixed)!=set(LIVES):
        raise ValueError("missing validation anchor")
    details,counts = {},Counter()
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)/"sample.rb"
        results = [timed_panel(build,r,path) for r in fixed+recent]
        for r,sample in zip(fixed+recent,results,strict=True):
            info = details[str(r["index"])] = trace(build,path,r,model)
            info["ratios"] = {tag:ratio(sample,tag) for tag in PAIRS}
            for s in info["sites"]:
                counts["sites"] += 1
                counts["direct"] += s["direct"]
                counts["changed"] += s["action"]!=s["full"]
                counts["changed_wait"] += (s["action"]==16)!=(s["full"]==16)
            if (len(info["sites"])!=sample["visits"] or
                    sum(s["direct"] for s in info["sites"])!=sample["direct"]):
                raise ValueError("debug and timed routing differ")
    save(folder/"debug.json",details)
    n = len(fixed)
    save(folder/"live.json",dict(n=n,cpu_ns=speeds,diagnostics=counts,rows=results,
         anchor=summarize(results[:n],POLICIES),recent=summarize(results[n:],POLICIES) if recent else {},
         paired=summary(results[:n]),paired_recent=summary(results[n:]) if recent else {}))
    print(f"live={goal} fixed={n} recent={len(recent)} ns={speeds}",flush=True)


if __name__=="__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    a = cli.parse_args()
    os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
    check(a.build,a.root,a.goal)
