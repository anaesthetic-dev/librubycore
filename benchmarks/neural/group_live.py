"""V9 live comparisons. Final timings include feature extraction and inference."""
import argparse
import json
import os
from pathlib import Path
from statistics import geometric_mean, median
import tempfile
import time

from group import batch, COUNTERS, GROUPS, groups, ordered, predict
from lab import measure, run, save
from plan_verify import verify
from wide import LIVES, records
from wide_live import summarize

POLICIES = ("base","wide-rule","v8-model","v9-rule","v9-shadow","v9-model")
# Cold diagnostics only. Keep separate from the generated family split.
REAL = dict(ast_eval=216457,event_fiber=743347,gc_churn=922181,json_tree=198929,
            middleware_stack=794150,model_hydrate=436785,model_hydrate_hard=514050,records=165370)


def paired(rows):
    results = {}
    for mode in POLICIES[:-1]:
        ratios = [median(v/b for v,b in zip(r["times"]["v9-model"],r["times"][mode],strict=True))
                  for r in rows]
        results[mode] = dict(ratio=geometric_mean(ratios),
                             n=len(rows),wins=sum(x<1 for x in ratios))
    return results


def timed(build,path,row,real_case=False):
    modes = list(ordered(POLICIES,8,9381+row["index"]))
    times = {mode:[] for mode in POLICIES}
    counters = {}
    # A fresh address layout can change weak-cache placement and helper
    # counts, even for the same policy. Pair shadows within one layout.
    block = 2*len(POLICIES) if real_case else len(modes)
    for start in range(0,len(modes),block):
        current = modes[start:start+block]
        same_layout = {}
        for mode,m in zip(current,batch(build,path,row,current),strict=True):
            times[mode].append(m["cpu_ms"])
            counters.setdefault(mode,{k:m[k] for k in COUNTERS})
            signature = [m[k] for k in COUNTERS if k!="compile_ns"]
            if signature!=same_layout.setdefault(mode,signature):
                raise ValueError(f"unstable {mode} on {row['index']}")
        if same_layout["v8-model"][:-len(GROUPS)]!=same_layout["v9-shadow"][:-len(GROUPS)]:
            raise ValueError(f"shadow changed execution on {row['index']}")
    return dict(index=row["index"],family=row["family"],lifetime=row["lifetime"],times=times,
                counts={k:[c[g] for g in GROUPS] for k,c in counters.items()},counters=counters)


def real(build):
    root = Path(__file__).resolve().parents[1]
    rows = []
    for i,(name,checksum) in enumerate(REAL.items()):
        records_case = name=="records"
        path = root/("lua_compare" if records_case else "real")/(name+".rb")
        marker = "checksum = 0" if records_case else "# timed"
        result = run([build/"ruby-steady",path,marker,str(checksum),"1","--cold"])
        stats = dict(field.split("=",1) for field in result.stdout.split() if "=" in field)
        r = dict(index=i,family=name,lifetime="real",marker=marker,count=1,
                 checksum=checksum,steps=int(stats["vm_steps"]))
        rows.append(timed(build,path,r,True))
    return rows


def check(build,root,goal):
    folder = root/f"gen-{goal:06}"
    model = json.loads((folder/"group_models.json").read_text())["group"]
    speeds = verify(build,folder,v9=True)
    valid = list(records(root,goal,"validation"))
    fixed = [r for r in valid if r["index"]<200]
    recent = [r for r in valid if r["index"]>=200][-40:]
    if len(fixed)!=40 or set(r["lifetime"] for r in fixed)!=set(LIVES):
        raise ValueError("missing validation anchors")
    started = time.monotonic()
    results,debug,holdout = [],{},[]
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)/"sample.rb"
        for r in fixed+recent:
            path.write_text(r["source"])
            sample = timed(build,path,r)
            results.append(sample)
            m,log = measure(build,path,r["checksum"],r["count"],"v9-log-model")
            obs, = groups(log)
            if (obs["x"]!=r["x"] or predict(model,obs["x"])!=(obs["choice"],obs["scores"]) or
                    m["vm_steps"]!=r["steps"] or m[GROUPS[obs["choice"]]]!=1 or
                    any(m[k]!=sample["counters"]["v9-model"][k] for k in COUNTERS if k!="compile_ns")):
                raise ValueError(f"live group parity on {r['index']}")
            obs["members"] = [list(map(int,line.split()[1:])) for line in log.splitlines()
                              if line.startswith("v9_member ")]
            if len(obs["members"])!=m["nn_members"]:
                raise ValueError("incomplete member trace")
            debug[str(r["index"])] = dict(obs,checksum=r["checksum"],steps=r["steps"])
        # One predeclared checkpoint, never pooled with development panels.
        if goal==10000:
            tests = list(records(root,goal,"test"))[-160:]
            if len(tests)!=160 or tests[0]["index"]<200:
                raise ValueError("incomplete holdout")
            for r in tests:
                path.write_text(r["source"])
                holdout.append(timed(build,path,r))
    save(folder/"debug.json",debug)
    n = len(fixed)
    rows = real(build) if goal in (200,500) or goal%5000==0 else []
    save(folder/"live.json",dict(n=n,cpu_ns=speeds,rows=results,
         anchor=summarize(results[:n],POLICIES),recent=summarize(results[n:],POLICIES) if recent else {},
         paired=paired(results[:n]),paired_recent=paired(results[n:]) if recent else {},
         real=rows,holdout=holdout,seconds=round(time.monotonic()-started,2)))
    print(f"live={goal} fixed={n} recent={len(recent)} real={len(rows)} ns={speeds}",flush=True)


if __name__=="__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    a = cli.parse_args()
    os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
    check(a.build,a.root,a.goal)
