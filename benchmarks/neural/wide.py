"""Connected programs and bounded, paired search over safepoint plans."""
import argparse
import json
import math
import os
from pathlib import Path
import random
import tempfile
import time

from cases import FAMILIES, NAMES, lifetime
from lab import graph, measure, run, save

ACTIONS = ("base", "lean", "watch", "facts", "call", "soon")
FEATURES = 48
SEED = 4804
WINDOW = 2400
LIVES = ("short", "medium", "long", "reused")


def program(index):
    """Hold out whole pipeline families. Only the recurrent driver sees repeats."""
    rng = random.Random((SEED << 32) + index)
    family = NAMES[index % len(NAMES)]
    split = ("validation" if family in ("nested", "phase", "mask", "rotate") else
             "test" if family in ("mixed", "optional", "stages", "coercion") else "train")
    life = lifetime(index)
    n = rng.randint(*dict(short=(82,135), medium=(136,620), long=(621,1900),
                          reused=(84,550))[life])
    count = rng.randint(3,9) if life=="reused" else 1
    width = rng.randint(3,9)
    defs, calls = [], []
    for i in range(width):
        expr = FAMILIES[family]
        for _ in range(rng.randrange(1,5)):
            k = rng.randrange(1,78)
            expr = rng.choice([f"({expr})+{k}", f"(({expr})^{k})", f"(({expr})*{k})%991",
                               f"(({expr})+@cut)%{k+83}", f"({expr})+b"])
        if i and rng.random()<.35:
            expr = f"({expr})+step{i-1}(x,b)%127"
        defs.append(f"  def step{i}(x,b)\n    {expr}\n  end")
        calls.append(f"  t=(t+obj.step{i}(i,{rng.randrange(1,97)}))%1000003")
    return dict(index=index, family=family, split=split, lifetime=life, count=count, source=f"""class Sample
  def initialize
    @cut={rng.randrange(40,n)}
    @a=1
    @b=2
    @z=0
  end
  def bias
    @cut
  end
  def part(x)
    @z=x+{rng.randrange(1,97)}
    (@z*{rng.randrange(2,23)}+@cut)%{rng.randrange(70,256)}
  end
{chr(10).join(defs)}
end
# measure
obj=Sample.new
i=0
t=0
while i<{n}
  t+=obj.bias
{chr(10).join(calls)}
  i+=1
end
t
""")


def trace(build, path, row, prefix="wide-"):
    path.write_text(row["source"])
    check = row["checksum"] = int(run([build/"ruby-core",path]).stdout)
    idle,_ = measure(build,path,check,row["count"],"idle")
    metrics,text = measure(build,path,check,row["count"],prefix+"trace")
    row["steps"] = idle["vm_steps"]
    if metrics["vm_steps"]!=row["steps"]:
        raise ValueError("trace steps differ")
    nodes, edges = graph(text,FEATURES)
    if len(nodes)!=metrics["nn_visits"] or not 1<=len(nodes)<=32:
        row["status"] = "ambiguous"
        return
    if prefix == "v6-":
        caps = [list(map(int, line.split()[1:])) for line in text.splitlines()
                if line.startswith("v6_caps ")]
        if len(caps) != len(nodes) or any(len(a)!=17 or a[0]!=i for i,a in enumerate(caps)):
            raise ValueError("missing or out-of-order IR capabilities")
        for node, cap in zip(nodes, caps):
            node["x"].extend(cap[1:])
    positions = {n["key"]:i for i,n in enumerate(nodes)}
    signature = 0
    for node in nodes:
        signature = ((signature^node["key"])*1099511628211) % (1<<64)
    row.update(path=signature, x=[n["x"] for n in nodes],
               edges=[[positions[a],positions[b]] for a,_,b in edges if a in positions and b in positions])
    return text


def options(x):
    # Avoid assigning credit to an unavailable transformation.
    return [0,1,2,5] + ([3] if x[37] and not x[11] else []) + ([4] if x[11] and x[3] else [])


def plans(row, previous):
    """Measured controls, single changes and correlated mutations, never 6**N."""
    rng = random.Random(SEED+row["index"])
    vectors = row["x"]
    choices = [options(x) for x in vectors]
    base = "0"*len(vectors)
    rule = "".join("2" if 0<x[8]<=80 else "0" for x in vectors)
    candidates = dict.fromkeys((base,rule))
    for a in range(1,len(ACTIONS)):
        candidates["".join(str(a) if a in legal else "0" for legal in choices)] = None
    if previous:
        for net in previous.values():
            candidates["".join(str(predict(net,x)) for x in vectors)] = None
    for _ in range(6):
        plan = list(rng.choice(list(candidates)))
        for i in rng.sample(range(len(plan)),rng.randint(1,len(plan))):
            plan[i] = str(rng.choice(choices[i]))
        candidates["".join(plan)] = None
    return list(candidates)


def timed(build, path, row, policy):
    m,_ = measure(build,path,row["checksum"],row["count"],policy)
    if m["vm_steps"]!=row["steps"] or m["cpu_ms"]<=0:
        raise ValueError(f"unexpected steps or timing for {policy}")
    return m


def matches(metrics, row, plan):
    return (metrics["nn_path"] == row["path"] and metrics["nn_visits"] == len(plan)
            and not metrics.get("nn_clipped", 0))


def qualify(build, path, row, previous, rounds=4, prefix="wide-", propose=plans):
    trace(build,path,row,prefix)
    if "x" not in row:
        return
    candidates = propose(row,previous)
    base = candidates[0]
    samples = {p:[] for p in candidates}
    rng = random.Random(SEED*7+row["index"])
    for k in range(rounds):
        if k%2:
            candidates.reverse()
        else:
            rng.shuffle(candidates)
        for p in candidates:
            m = timed(build,path,row,prefix+p)
            if matches(m, row, p):
                samples[p].append(m["cpu_ms"])
    if len(samples[base])!=rounds:
        row["status"]="unstable"
        return
    costs = {p:[math.log(t/b) for t,b in zip(ts,samples[base])]
             for p,ts in samples.items() if len(ts)==rounds}
    row.update(status="ok" if len(costs)>1 else "unstable", costs=costs,
               discarded=len(samples)-len(costs))


def predict(layers,x):
    legal = options(x)
    for k,(w,b) in enumerate(layers):
        x = [bias+sum(a*t for a,t in zip(v,x)) for v,bias in zip(w,b)]
        if k!=2:
            x = [min(127,max(0,(a+128)//256)) for a in x]
    # Match torch.argmax and the ascending, strict-greater C scan on ties.
    # Keep the original exploration order in options() for seeded mutations.
    return max(legal, key=lambda action: (x[action], -action))



def records(root,goal,split):
    for path in sorted((root/"replay").glob("batch-*.json")):
        start=int(path.stem.split("-")[1])
        if start>=goal or (start>=200 and start+20<=goal-WINDOW):
            continue
        for row in json.loads(path.read_text()):
            if (row["index"]<goal and (row["index"]<200 or row["index"]>=goal-WINDOW)
                    and row["split"]==split and row["status"]=="ok"):
                yield row


def collect(build,root,goal,previous,generate=program,evaluate=qualify):
    replay=root/"replay"
    replay.mkdir(exist_ok=True)
    files=sorted(replay.glob("batch-*.json"))
    first=json.loads(files[-1].read_text())[-1]["index"]+1 if files else 0
    prior=json.loads(previous.read_text()) if previous and previous.exists() else {}
    print(f"resume={first} goal={goal}",flush=True)
    start=time.monotonic()
    with tempfile.TemporaryDirectory() as tmp:
        path=Path(tmp)/"sample.rb"
        for j in range(first,goal,20):
            if (replay/"STOP").exists():
                return
            batch=[]
            for i in range(j,min(j+20,goal)):
                row=generate(i)
                try:
                    evaluate(build,path,row,prior)
                except Exception as exc:
                    save(root/"failure.json",dict(row,reason=str(exc)))
                    raise
                batch.append(row)
            save(replay/f"batch-{j:07}.json",batch)
            print(f"checkpoint={j+len(batch)} elapsed={time.monotonic()-start:.1f} "
                  f"ok={sum(r['status']=='ok' for r in batch)}",flush=True)


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("build",type=Path)
    cli.add_argument("root",type=Path)
    cli.add_argument("goal",type=int)
    cli.add_argument("--previous",type=Path)
    a=cli.parse_args()
    os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
    collect(a.build,a.root,a.goal,a.previous)
