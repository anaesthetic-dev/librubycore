"""V9. Compare entire loop strategies, allowing the downstream site order to change."""
import argparse
import math
import os
from pathlib import Path
import random
from statistics import median

from lab import measure, run
from plan import logits, program as template
from wide import collect
from wide_export import export

SHAPE = {"group": (48,32,16,4)}
STRATEGIES = ("local", "wait", "all", "light", "early")
MIN_GAIN = 164
GROUPS = tuple("nn_group"+str(i) for i in range(5))
COUNTERS = ("nn_visits","nn_members","nn_infers","nn_direct","nn_watch","nn_wakes",
            "code_bytes","native","exits","helpers","compile_ns",*GROUPS)


def program(index):
    # Reuse V8's fixed panel only. Other indices are outside the earlier campaign.
    row = template(index if index<200 else index+1_000_000)
    row["index"] = index
    return row


def predict(net,x):
    scores = logits(net,x)
    choice = max([0,2,3,4]+([1] if x[1] else []),
                 key=lambda i: (scores[i-1] if i else MIN_GAIN,-i))
    return choice,scores


def groups(log):
    for line in log.splitlines():
        if not line.startswith("v9_group "):
            continue
        pc,hits,choice,*rest = map(int,line.split()[1:])
        if len(rest)!=52 or hits!=16 or choice not in range(5) or not all(0<=v<=127 for v in rest[:48]):
            raise ValueError("malformed loop decision")
        yield dict(pc=pc,hits=hits,choice=choice,x=rest[:48],scores=rest[48:])


def prepare(build,path,row):
    path.write_text(row["source"])
    row["checksum"] = int(run([build/"ruby-core",path]).stdout)
    idle,_ = measure(build,path,row["checksum"],row["count"],"idle")
    row["steps"] = idle["vm_steps"]


def batch(build,path,row,modes):
    """The launcher forks before rb_open and waits for each child in order."""
    output = run([build/"ruby-steady",path,row.get("marker","# measure"),str(row["checksum"]),
                  str(row["count"]),"--batch",*modes],"direct")
    parts = output.stdout.split("checksum=")
    if parts[0] or len(parts)!=1+len(modes):
        raise ValueError("incomplete batch")
    for mode,result in zip(modes,parts[1:],strict=True):
        m = {k:float(v) if "." in v else int(v) for k,v in
             (field.split("=",1) for field in ("checksum="+result).split() if "=" in field)}
        if (m["checksum"]!=row["checksum"] or m["warmups"] or m["iterations"]!=row["count"] or
                m["vm_steps"]!=row["steps"] or not math.isfinite(m["cpu_ms"]) or m["cpu_ms"]<=0):
            raise ValueError(f"invalid {mode} sample for {row['index']}")
        yield m


def ordered(modes,rounds,seed):
    if rounds%2:
        raise ValueError("need balanced pairs")
    rng = random.Random(seed)
    order = list(modes)
    for _ in range(rounds//2):
        rng.shuffle(order)
        yield from order
        yield from reversed(order)


def qualify(build,path,row,previous):
    prepare(build,path,row)
    m,log = measure(build,path,row["checksum"],row["count"],"v9-log-0")
    observations = list(groups(log))
    if m["vm_steps"]!=row["steps"] or len(observations)!=m[GROUPS[0]]:
        raise ValueError("invalid reference")
    # A cost label is the effect of one group, including different subsequent
    # compiles, cold calls and wakeups. Do not assign a multi-group outcome.
    if len(observations)!=1:
        row["status"]="ambiguous"
        return
    x = observations[0]["x"]
    row.update(x=x,status="ok")
    if row["split"]!="train":
        return
    legal = [0,2,3,4]+([1] if x[1] else [])
    modes = list(ordered(["v9-"+str(i) for i in legal],4,9029+row["index"]))
    times = [[] for _ in STRATEGIES]
    for mode,sample in zip(modes,batch(build,path,row,modes),strict=True):
        i = int(mode[-1])
        if sample[GROUPS[i]]!=1 or sum(sample[k] for k in GROUPS)!=1:
            raise ValueError("group intervention changed the decision count")
        times[i].append(round(sample["cpu_ms"]*1e6))
    row["times"]=times
    # Fresh repeats for costly decisions made by the deployed student.
    # Save even the refutations. Do not pick the faster of the two trials.
    if previous:
        chosen = predict(previous["group"],x)[0]
        gains = {i:median(math.log(a/b) for a,b in zip(times[chosen],times[i])) for i in legal}
        alt = max(gains,key=gains.get)
        if gains[alt]>.035 and sum(a>b for a,b in zip(times[chosen],times[alt]))>=3:
            subset = sorted({0,chosen,alt})
            modes = list(ordered(["v9-"+str(i) for i in subset],6,9059+row["index"]))
            extra = [[] for _ in STRATEGIES]
            for mode,sample in zip(modes,batch(build,path,row,modes),strict=True):
                i = int(mode[-1])
                if sample[GROUPS[i]]!=1 or sum(sample[k] for k in GROUPS)!=1:
                    raise ValueError("unstable repeat")
                extra[i].append(round(sample["cpu_ms"]*1e6))
            row["extra"]=extra
            delta = [math.log(a/b) for a,b in zip(extra[chosen],extra[alt])]
            if sum(d>0 for d in delta)>=5 and median(delta)>.02:
                row["confirmed"]=dict(before=chosen,after=alt)


def fixture(folder):
    rng = random.Random(9009)
    dims = SHAPE["group"]
    net = [([[rng.randint(-127,127) for _ in range(n)] for _ in range(m)],
            [rng.randint(-4096,4096) for _ in range(m)]) for n,m in zip(dims,dims[1:])]
    export(folder,folder/"fused.h",{"group":net},SHAPE,"RB_NN_V9","group")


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
        collect(a.build,a.root,a.goal,a.previous,program,qualify)
