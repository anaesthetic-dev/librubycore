"""Controlled long-wait ablation. Link the given generation's header first."""
import argparse
import os
from pathlib import Path
import tempfile

from lab import save
from wide import records
from wide_live import compare, summarize

MODES=("base","wide-big","wide-big-nowatch","wide-big-bound","wide-rule")


def audit(build,root,goal,out):
    rows=list(records(root,goal,"validation"))
    anchor=[r for r in rows if r["index"]<200]
    recent=[r for r in rows if r["index"]>=200][-40:]
    results=[]
    with tempfile.TemporaryDirectory() as tmp:
        path=Path(tmp)/"sample.rb"
        for row in anchor+recent:
            results.append(compare(build,row,path,MODES,rounds=8,seed=4804))
    report=dict(goal=goal,rows=results)
    for name,group in (("anchor",results[:len(anchor)]),("recent",results[len(anchor):])):
        if not group:
            continue
        report[name]=summarize(group,MODES)
        for p,v in report[name].items():
            print(name,len(group),p,*(round(100*(1-z),2) for z in
                  (v["cpu_ratio"],v["by_lifetime"].get("long",1),v["by_lifetime"].get("short",1))))
    save(out,report)


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("build",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    cli.add_argument("out",type=Path)
    args=cli.parse_args()
    os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
    audit(args.build,args.root,args.goal,args.out)
