"""Paired live validation for separately built, frozen INT8 students."""
import argparse
import fcntl
import json
import math
import os
from pathlib import Path
import random
import statistics
import tempfile

from lab import ADMISSION, PREFIX, measure, records, save
from verify import verify


def check(root, generation, builds):
    folder = root/"large"/f"gen-{generation:06}"
    report = json.loads((folder/"report.json").read_text())
    names = ["direct","dense","graph","diffusion"]
    for name in names:
        verify(builds/name,folder/name/"vectors.json")
    os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
    rng = random.Random(52021)
    results = []
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)/"sample.rb"
        for r in records(root/"replay"):
            if r["index"] >= generation:
                break
            if (1000 <= r["index"] < generation-4000 or r["split"]!="validation"
                    or r["status"]!="ok"):
                continue
            path.write_text(r["source"])
            samples = []
            for k in range(4):
                if k%2==0:
                    rng.shuffle(names)
                    order = [(name,mode) for name in names for mode in ("base",PREFIX+"model")]
                else:
                    order.reverse()
                row = {}
                for name,mode in order:
                    m,_ = measure(builds/name,path,r["checksum"],r["count"],mode)
                    if m["vm_steps"] != r["idle"]["vm_steps"]:
                        raise ValueError((r["index"],name,"steps"))
                    if mode==PREFIX+"model" and not sum(m["nn_"+a] for a in ADMISSION):
                        raise ValueError((r["index"],name,"inactive policy"))
                    row.setdefault(name,{})[mode] = m["cpu_ms"]
                samples.append(row)
            results.append(dict(index=r["index"],lifetime=r["lifetime"],samples=samples))
    if len(results)!=report["valid"]:
        raise ValueError("incomplete validation set")
    scores = {}
    for name in names:
        logs = []
        buckets = {}
        for r in results:
            ratio = statistics.median(row[name][PREFIX+"model"]/row[name]["base"]
                                      for row in r["samples"])
            logs.append(math.log(ratio))
            buckets.setdefault(r["lifetime"],[]).append(logs[-1])
        scores[name] = dict(cpu_ratio=math.exp(statistics.mean(logs)),count=len(logs),
                            by_lifetime={k:math.exp(statistics.mean(v)) for k,v in buckets.items()})
    save(folder/"live.json",dict(scores=scores,results=results))
    print(json.dumps(scores))


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("root",type=Path)
    cli.add_argument("generation",type=int)
    cli.add_argument("builds",type=Path)
    args=cli.parse_args()
    with (args.root/"session.lock").open("a") as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        check(args.root,args.generation,args.builds)
