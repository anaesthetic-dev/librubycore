"""Read-only V9 dashboard and loop-level counterfactual explanations."""
from functools import lru_cache
import sys
from statistics import geometric_mean

from group import MIN_GAIN, STRATEGIES, program
from group_live import paired
from plan import logits
from plan_live import FEATURES
from plan_status import action, main, read, RULE
from residual_status import panel, percent, progress

LABELS = {"wide-rule":"Site rule","v8-model":"V8","v9-rule":"Group rule",
          "v9-shadow":"V8 + query","v9-model":"V9"}
NAMES = ("distance log","wait eligible","distance / 2","span","loop size","registers",
         "hot calls","callee size","mean size","mean hits","branches","nested calls",
         "pending sends","compiled","frame depth","estimated work") + tuple(
             prefix+k for prefix in ("loop ","callee ") for k in FEATURES[32:])


@lru_cache(maxsize=None)
def recent(path):
    return read(path)["paired_recent"]


def summary(label,pairs):
    print(f"  {label:12}"+ "".join(f"{percent(pairs[k]['ratio']):>11}"
                                      for k in ("base","wide-rule","v8-model","v9-rule","v9-shadow")))


def display(root,folder,active,tail):
    done = progress(root,folder,active,tail,9)
    if not folder:
        return
    live,info = read(folder/"live.json"),read(folder/"report.json")
    print(f"  Closed {done:,}   Train {info['train']:,}   Validation {info['valid']:,}   "
          f"Confirmed misses {info['confirmed']}")
    print(f"  INT8 loop controller +{info['bytes']:,} B   {live['cpu_ns']['auto']:.0f} ns/query")
    panel(live,LABELS)
    print("  V9 paired        vs JIT    vs site      vs V8   vs group   vs query")
    summary("Fixed",live["paired"])
    if live["paired_recent"]:
        summary("Recent",live["paired_recent"])
        history = [recent(p) for p in sorted(root.glob("gen-*/live.json"))
                   if int(p.parent.name[4:])<=done and recent(p)]
        if history and all(h["base"]["n"]==40 for h in history):
            summary(f"New {len(history)*40:,}",{k:dict(ratio=geometric_mean(h[k]["ratio"] for h in history))
                                           for k in history[0]})
    if live["real"]:
        summary("Real (8)",paired(live["real"]))
    if live.get("holdout"):
        summary("Test (160)",paired(live["holdout"]))
    print(RULE)
    decisions = [r["counts"]["v9-model"] for r in live["rows"]]
    print("  Decisions   "+"   ".join(f"{k} {sum(v)}" for k,v in zip(STRATEGIES,zip(*decisions))))
    stages = folder/"stages.txt"
    if stages.exists():
        parts = stages.read_text().split()
        print("  Wall time   "+"   ".join(f"{k} {v}s" for k,v in
              zip(("collect","train","build","measure"),parts)))
    print(f"  New = pooled recent panels. Real last measured at {max(200,500 if done>=500 else 0,done//5000*5000):,}.")
    print(f"  Debug   --explain --cut {done} --features    Training errors   --misses")
    print(RULE)


def explain(folder,case,index,features):
    live = read(folder/"live.json")
    model = read(folder/"group_models.json")["group"]
    rows = {r["index"]:r for r in live["rows"]}
    if case is None:
        case = max(rows,key=lambda i:paired([rows[i]])["v9-rule"]["ratio"])
    if case not in rows or index not in (None,0):
        raise SystemExit("Choose a case in this panel and group 0")
    row = rows[case]
    obs = read(folder/"debug.json")[str(case)]
    x,choice = obs["x"],obs["choice"]
    print(f"  #{case} {row['family']} / {row['lifetime']}   Loop PC {obs['pc']}   "
          f"hit {obs['hits']}   {STRATEGIES[choice]}")
    print("  "+next(line for line in program(case)["source"].splitlines() if line.startswith("while ")))
    print(f"  Checksum {obs['checksum']}   Steps {obs['steps']:,}   Whole-program paired savings")
    print("  V9 paired        vs JIT    vs site      vs V8   vs group   vs query")
    summary("This case",paired([row]))
    print(RULE)
    print("  Predicted log CPU advantage over local decisions. Q14 scores, not timings.")
    for i,v in enumerate([MIN_GAIN]+obs["scores"]):
        label = "threshold" if not i else "masked" if i==1 and not x[1] else ""
        print(f"  {'*' if i==choice else ' '} {STRATEGIES[i]:8} {v:6}   {label}")
    for key in ("v8-model","v9-rule","v9-model"):
        stats = row["counters"][key]
        print(f"  {key:9}  Code {stats['code_bytes']:6} B   Site nets {stats['nn_infers']:2}   "
              f"Wakes {stats['nn_wakes']:2}   Exits {stats['exits']}")
    for site,pc,depth,plan in obs["members"]:
        print(f"  Site {site:2}   PC {pc:4}   Depth {depth}   {action(plan)}")
    if features:
        legal = [0,2,3,4]+([1] if x[1] else [])
        print("  Zero one input, holding eligibility fixed. * means the choice changed.")
        for i,label in enumerate(NAMES):
            if not x[i]:
                continue
            alt = x.copy()
            alt[i]=0
            values = [MIN_GAIN]+logits(model,alt)
            a = max(legal,key=lambda k:(values[k],-k))
            print(f"  {'*' if a!=choice else ' '} x[{i:2}] {label:27} {x[i]:3}   {STRATEGIES[a]}")


if __name__=="__main__":
    try:
        if "--misses" in sys.argv:
            import group_audit
            group_audit.main()
        else:
            main(display,explain)
    except KeyboardInterrupt:
        pass
