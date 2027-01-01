"""Matched loop experiment. Freeze a V9 checkpoint and vary only future reuse."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
from statistics import geometric_mean, median
import tempfile

from group import batch, groups, ordered, predict, prepare, program
from lab import measure, save

MODES = ("v8-model","v9-2","v9-model","v9-reuse")


def matched(build,path,row,net):
    trials = []
    for count in (1,2,8):
        row["count"] = count
        prepare(build,path,row)
        m,log = measure(build,path,row["checksum"],count,"v9-log-reuse")
        obs, = groups(log)
        if (m["vm_steps"]!=row["steps"] or predict(net,obs["x"])!=(obs["choice"],obs["scores"])
                or (trials and obs!=trials[0]["observation"])):
            raise ValueError(f"first observation changed on {row['index']}")
        times = {mode:[] for mode in MODES}
        order = list(ordered(MODES,8,90217+row["index"]+count))
        actions = set()
        signatures = {}
        for mode,stats in zip(order,batch(build,path,row,order),strict=True):
            times[mode].append(stats["cpu_ms"])
            if mode in ("v9-model","v9-reuse"):
                if stats["nn_group"+str(obs["choice"])]!=1:
                    raise ValueError("initial choice disagrees")
                signatures[mode] = [stats[k] for k in
                                    ("nn_visits","nn_wakes","native","exits","code_bytes","helpers")]
            if mode=="v9-reuse":
                actions.add(stats["nn_changes"])
        if actions!={m["nn_changes"]} or not actions<={0,1} or (count==1 and actions!={0}):
            raise ValueError("invalid wake count")
        if actions=={0} and signatures["v9-model"]!=signatures["v9-reuse"]:
            raise ValueError("different execution without a wake")
        trials.append(dict(count=count,observation=obs,applied=m["nn_changes"],
                           times=times,steps=row["steps"],checksum=row["checksum"]))
    return dict(index=row["index"],family=row["family"],trials=trials)


def report(rows):
    print("First decisions",dict(Counter(r["trials"][0]["observation"]["choice"] for r in rows)))
    for panel in zip(*(r["trials"] for r in rows)):
        print(f"Calls {panel[0]['count']}   Reuse requests {sum(t['applied'] for t in panel)}/{len(panel)}")
        for mode in MODES[:-1]:
            gains = [[a/b for a,b in zip(t["times"]["v9-reuse"],t["times"][mode],strict=True)]
                     for t in panel]
            ratios = [median(v) for v in gains]
            print(f"  vs {mode:9} {100*(1-geometric_mean(ratios)):+.2f}% CPU saved   "
                  f"Wins {sum(v<1 for v in ratios)}/{len(ratios)}   "
                  f"Won >=7 rounds {sum(sum(x<1 for x in v)>=7 for v in gains)}")


if __name__=="__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build",type=Path)
    cli.add_argument("folder",type=Path)
    cli.add_argument("output",type=Path)
    args = cli.parse_args()
    os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
    net = json.loads((args.folder/"group_models.json").read_text())["group"]
    with tempfile.TemporaryDirectory() as tmp:
        cases = (program(i) for i in range(2_000_000,2_001_600))
        rows = [matched(args.build,Path(tmp)/"probe.rb",r,net) for r in cases
                if r["split"]=="validation" and r["lifetime"]=="short"]
    if len(rows)!=80:
        raise ValueError("unexpected panel size")
    save(args.output,rows)
    report(rows)
