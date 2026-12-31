"""Fresh, serial comparisons including inference and compiler costs."""
import argparse
import collections
import math
import os
from pathlib import Path
import random
import statistics
import tempfile

from lab import save
from wide import ACTIONS, LIVES, records, timed
from wide_export import verify

POLICIES = ("base","wide-rule","adapt-model","wide-small","wide-big")


def compare(build, row, path, policies=POLICIES, rounds=4, seed=4983, inspect=None):
    path.write_text(row["source"])
    rng=random.Random(seed+row["index"])
    times={p:[] for p in policies}
    counts={}
    order=list(policies)
    for i in range(rounds):
        if i%2:
            order.reverse()
        else:
            rng.shuffle(order)
        for p in order:
            m=timed(build,path,row,p)
            if inspect:
                inspect(i,p,m)
            if p!="base":
                hits=[m["nn_"+key] for key in ACTIONS]
                if not sum(hits) or (p=="wide-big-nowatch" and m["nn_watch"]):
                    raise ValueError(f"no active policy for {p} on {row['index']}")
                if i==0:
                    counts[p]=hits
            times[p].append(m["cpu_ms"])
    return dict(index=row["index"],lifetime=row["lifetime"],times=times,counts=counts)


def summarize(rows,policies=POLICIES):
    result={}
    for p in policies[1:]:
        values=[]
        buckets=collections.defaultdict(list)
        counts=[0]*len(ACTIONS)
        for r in rows:
            t=r["times"]
            v=math.log(statistics.median(a/b for a,b in zip(t[p],t["base"])))
            values.append(v)
            buckets[r["lifetime"]].append(v)
            counts=[a+b for a,b in zip(counts,r["counts"][p])]
        result[p]=dict(cpu_ratio=math.exp(statistics.mean(values)),actions=counts,
                       by_lifetime={k:math.exp(statistics.mean(v)) for k,v in buckets.items()})
    return result


def check(build,root,goal):
    folder=root/f"gen-{goal:06}"
    speeds=verify(build,folder)
    rows=list(records(root,goal,"validation"))
    # Identical anchor across cuts. Report the newest validation cases separately.
    anchor=[r for r in rows if r["index"]<200]
    recent=[r for r in rows if r["index"]>=200][-40:]
    if not anchor or set(r["lifetime"] for r in anchor)!=set(LIVES):
        raise ValueError("need a balanced validation anchor")
    results=[]
    with tempfile.TemporaryDirectory() as tmp:
        for row in anchor+recent:
            try:
                results.append(compare(build,row,Path(tmp)/"sample.rb"))
            except Exception as exc:
                save(root/"failure.json",dict(row,reason=str(exc)))
                raise
    save(folder/"live.json",dict(n=len(anchor),cpu_ns=speeds,anchor=summarize(results[:len(anchor)]),
                                recent=summarize(results[len(anchor):]) if recent else {},rows=results))
    print(f"live={goal} anchor={len(anchor)} recent={len(recent)} ns={speeds}",flush=True)


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("build",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    args=cli.parse_args()
    os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
    check(args.build,args.root,args.goal)
