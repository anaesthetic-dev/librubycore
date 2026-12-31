"""Estimate opportunity on measured plans only, using held-out timing pairs."""
import argparse
import json
import math
from pathlib import Path
import statistics

from wide import LIVES


def compare(row):
    samples=row["costs"]
    rule="".join("2" if 0<x[8]<=80 else "0" for x in row["x"])
    base="0"*len(rule)
    if base not in samples or rule not in samples:
        return None
    if any(len(v)!=4 for v in samples.values()):
        raise ValueError("expected two reversed pairs per plan")
    def best(costs):
        return min(costs,key=lambda p:(costs[p],p!=base,p))
    a={p:statistics.mean(v[:2]) for p,v in samples.items()}
    b={p:statistics.mean(v[2:]) for p,v in samples.items()}
    first,second=best(a),best(b)
    return dict(rule=(a[rule]+b[rule])/2,
                cross=(b[first]+a[second])/2,
                optimistic=min((a[p]+b[p])/2 for p in samples),
                plans=len(samples),agree=int(first==second))


def report(root,goal):
    rows=[]
    skipped=0
    for path in sorted((root/"replay").glob("batch-*.json")):
        if int(path.stem.split("-")[1])>=goal:
            break
        for row in json.loads(path.read_text()):
            if row["index"]>=goal or row["split"]!="validation":
                continue
            stat=compare(row) if row["status"]=="ok" else None
            if stat is None:
                skipped+=1
                continue
            rows.append((row["lifetime"],stat))
    print(f"Validation through {goal:,}    excluded={skipped}    no inference cost")
    print("group         cases   plans    rule    cross   optimistic   same pick")
    for group in ("all",*LIVES):
        items=[v for k,v in rows if group=="all" or k==group]
        if not items:
            continue
        def mean(key):
            return statistics.mean(v[key] for v in items)
        gains=[1-math.exp(mean(key)) for key in ("rule","cross","optimistic")]
        print(f"{group:10} {len(items):8} {mean('plans'):7.1f} {gains[0]:7.2%} "
              f"{gains[1]:8.2%} {gains[2]:11.2%} {mean('agree'):11.2%}")


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    args=cli.parse_args()
    report(args.root,args.goal)
