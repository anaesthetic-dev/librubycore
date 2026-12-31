"""End-to-end V7 vs frozen controls and separate per-site explanations."""
import argparse
from collections import Counter
import json
import math
import os
from pathlib import Path
from statistics import median, mean
import tempfile

from lab import measure, save
from plan import logits
from plan_live import locate
from plan_verify import verify
from residual import override, sites
from wide import LIVES, records, timed
from wide_live import compare, summarize

POLICIES = ("base","wide-rule","v5-model","v6-model","v7-shadow","v7-model")


def saving(row, control):
    times = row["times"]
    return median(a/b for a,b in zip(times["v7-model"],times[control],strict=True))


def summary(rows):
    return {c:dict(ratio=math.exp(mean(math.log(saving(r,c)) for r in rows)),
                   wins=sum(saving(r,c)<1 for r in rows),n=len(rows))
            for c in ("base","v5-model","v7-shadow")}


def trace(build,path,row,model,policy="model"):
    path.write_text(row["source"])
    m,text = measure(build,path,row["checksum"],row["count"],"v7-log-"+policy)
    info = sites(text)
    if m["vm_steps"]!=row["steps"] or not info or len(info)!=m["nn_visits"]:
        raise ValueError("V7 trace diverged")
    lines = row["source"].splitlines()
    for s in info:
        x,h = s["x"],s["h"]
        scores = logits(model,x) if h else [0]*3
        change = override(scores,h,x[52]) and policy=="model"
        want = (s["compile"] if x[52] else 16) if change else s["anchor"]
        if scores!=s["scores"] or s["action"]!=want:
            raise ValueError(f"V7 parity failure on {row['index']} site {s['index']}")
        s.update(locate(lines,s["line"]))
        s["status"] = "deferred" if s["action"]==16 else "missing"
        s["changed"] = change
    for line in text.splitlines():
        if line.startswith("v7_emit "):
            _,i,status,size,guards,*_ = line.split()
            info[int(i)].update(status=status,size=int(size),guards=int(guards))
    proposed = sum(override(s["scores"],s["h"],s["x"][52]) for s in info)
    if (any(s["status"]=="missing" for s in info) or m["nn_proposals"]!=proposed or
        m["nn_changes"]!=sum(s["changed"] for s in info) or
        m["nn_eligible"]!=sum(s["h"]>0 for s in info)):
        raise ValueError("incomplete admission diagnostics")
    return dict(index=row["index"],family=row["family"],lifetime=row["lifetime"],
                path=m["nn_path"],sites=info,steps=row["steps"],checksum=row["checksum"],
                bits="".join(str(int(s["changed"])) for s in info))


def intervention(build,path,row,info,i):
    """Toggle just this intervention, recomputing downstream V5 decisions."""
    path.write_text(row["source"])
    yes = info["bits"][:i]+"1"+info["bits"][i+1:]
    no = info["bits"][:i]+"0"+info["bits"][i+1:]
    pairs = []
    for k in range(8):
        sample = {}
        for bits in ((no,yes) if (k+i)%2 else (yes,no)):
            m = timed(build,path,row,"v7-"+bits)
            if (m["nn_path"]!=info["path"] or m["nn_visits"]!=len(bits) or
                    m["nn_clipped"] or m["nn_changes"]!=bits.count("1")):
                return dict(rejected=True)
            sample[bits] = m["cpu_ms"]
        pairs.append([sample[no],sample[yes]])
    delta = [1-b/a for a,b in pairs]
    return dict(pairs=pairs,saving=median(delta),wins=sum(v>0 for v in delta),
                halves=[median(delta[:4]),median(delta[4:])])


def diagnose(build,path,group,details,counts):
    # Select probes once, before measuring any counterfactual. Keep negative
    # and inconclusive outcomes. This ledger is never read by the trainer.
    changed,near = [],[]
    for row in group:
        info = details[str(row["index"])]
        if len(info["sites"])>32:
            continue
        for s in info["sites"]:
            if s["changed"]:
                changed.append((row,s))
            elif s["h"]:
                near.append((row,s))
    def confidence(pair):
        s = pair[1]
        return s["scores"][2]*(1 if s["anchor"]==16 else -1)
    probes = sorted(changed,key=confidence,reverse=True)[:12]
    probes += sorted(near,key=confidence,reverse=True)[:4]
    for row,s in probes:
        info = details[str(row["index"])]
        test = s["test"] = intervention(build,path,row,info,s["index"])
        if test.get("rejected"):
            counts["rejected"] += 1
            continue
        result = ("helps" if test["wins"]>=7 and min(test["halves"])>.01 else
                  "hurts" if test["wins"]<=1 and max(test["halves"])<-.01 else "unclear")
        counts[("changed_" if s["changed"] else "held_")+result] += 1


def check(build,root,goal):
    folder = root/f"gen-{goal:06}"
    model = json.loads((folder/"residual_models.json").read_text())["res"]
    critic = json.loads((folder/"critic.json").read_text())
    speeds = verify(build,folder,v7=True)
    valid = list(records(root,goal,"validation"))
    anchor = [r for r in valid if r["index"]<200]
    recent = [r for r in valid if r["index"]>=200][-40:]
    if len(anchor)!=40 or set(r["lifetime"] for r in anchor)!=set(LIVES):
        raise ValueError("missing validation anchor")
    details,counts = {},Counter()
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)/"sample.rb"
        results = [compare(build,r,path,POLICIES,rounds=8) for r in anchor+recent]
        for r,sample in zip(anchor+recent,results,strict=True):
            if sample["counts"]["v5-model"]!=sample["counts"]["v7-shadow"]:
                raise ValueError("shadow changed V5 admission")
            key = str(r["index"])
            info = details[key] = trace(build,path,r,model)
            info["ratio"] = saving(sample,"v5-model")
            same_path = info["path"]==r["path"] and len(info["sites"])==len(r["x"])
            for s in info["sites"]:
                i = s["index"]
                counts["sites"] += 1
                counts["eligible"] += int(s["h"]>0)
                if s["changed"]:
                    counts["wait" if s["action"]==16 else "compile"] += 1
                if same_path and s["h"] and s["x"]==r["x"][i] and s["h"]==r["horizon"][i]:
                    s["teacher"] = critic[key][i]
                    counts["comparable"] += 1
                    counts["disagree"] += int(s["changed"]!=override(s["teacher"],s["h"],s["x"][52]))
        for group in (anchor,recent):
            diagnose(build,path,group,details,counts)
    save(folder/"debug.json",details)
    n = len(anchor)
    save(folder/"live.json",dict(n=n,cpu_ns=speeds,diagnostics=counts,rows=results,
         anchor=summarize(results[:n],POLICIES),recent=summarize(results[n:],POLICIES) if recent else {},
         paired=summary(results[:n]),paired_recent=summary(results[n:]) if recent else {}))
    print(f"live={goal} anchor={n} recent={len(recent)} ns={speeds}",flush=True)


if __name__=="__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    a = cli.parse_args()
    os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
    check(a.build,a.root,a.goal)
