"""Read-only V8 dashboard, paired comparisons and auditable tree decisions."""
from functools import lru_cache
import math

from fused import CONSULT, LEAF, options, route, scores
from plan_live import FEATURES
from plan_status import action, main, read, RULE
from residual_status import INPUTS as OLD_INPUTS, panel, percent, progress

LABELS = {"wide-rule":"Manual rule","v5-model":"V5","v7-model":"V7",
          "v8-full":"V8 net","v8-shadow":"V8 shadow","v8-model":"V8 routed"}
INPUTS = FEATURES+("up to 16","up to 32","up to 64","up to 128","up to 256",
                  "known short span","outer loop")+OLD_INPUTS[55:]


@lru_cache(maxsize=None)
def recent(path):
    return read(path)["paired_recent"]


def history(root,done):
    # A recent panel is fresh at every cut. Never pool the repeated 40 anchors.
    panels = [recent(p) for p in sorted(root.glob("gen-*/live.json"))
              if int(p.parent.name[4:])<=done and recent(p)]
    if panels:
        n = sum(p["jit"]["n"] for p in panels)
        def total(tag):
            return percent(math.exp(sum(p[tag]["n"]*math.log(p[tag]["ratio"]) for p in panels)/n))
        print(f"  {n:,} recent cases pooled    vs JIT {total('jit')}    vs V5 {total('v5')}    "
              f"vs V7 {total('v7')}")


def display(root,folder,active,tail):
    done = progress(root,folder,active,tail,8)
    if not folder:
        return
    live,info = read(folder/"live.json"),read(folder/"report.json")
    print(f"  Completed {done:,}   INT8 + tree with {info['nodes']} nodes   {info['bytes']:,} B")
    print(f"  Training {info['train']:,} programs   Validation {info['valid']:,}   "
          f"Confirmed errors {info['confirmed']}")
    panel(live,LABELS)
    print("  Paired savings     vs V7     vs V5    Fusion    Routing     Skipping only")
    for key,label in (("paired","Fixed"),("paired_recent","Recent")):
        if live[key]:
            p = live[key]
            print(f"  {label:16}"+ "".join(f"{percent(p[k]['ratio']):>8}  " for k in
                  ("v7","v5","fusion","routing"))+f"{percent(p['skipped']['ratio']):>12}")
    history(root,done)
    print(RULE)
    d = live["diagnostics"]
    print(f"  Skipped net {d['direct']}/{d['sites']} ({d['direct']/d['sites']:.1%})   "
          f"Network only {live['cpu_ns']['auto']:.0f} ns   Router changes {d['changed']} "
          f"({d['changed_wait']} admission changes)")
    print(f"  V7 disagreements on identical inputs {info['disagree']}/{info['sites']} before routing")
    print(f"  Shadow uses routed decisions and pays for inference. See --explain --cut {done}")
    print(RULE)


def explain(folder,case,index,features):
    data = read(folder/"debug.json")
    model = read(folder/"fused_models.json")
    if case is None:
        case = max(data.values(),key=lambda r:(any(s["action"]!=s["full"] for s in r["sites"]),
                                               r["ratios"]["routing"]))["index"]
    if str(case) not in data:
        raise SystemExit("Case outside the panels for this checkpoint")
    row = data[str(case)]
    print(f"  Checkpoint {int(folder.name[4:])}    #{case} {row['family']} / {row['lifetime']}    "
          f"V8 vs V7 {percent(row['ratios']['v7'])}")
    print(f"  Checksum {row['checksum']}   Steps {row['steps']:,}   "
          f"Skipping the network {percent(row['ratios']['skipped'])} for the whole program")
    print(RULE)
    print("  Site   Line   Path      Full network                    V8 routed")
    for s in row["sites"]:
        via = "direct" if s["direct"] else "net"
        print(f"  {'*' if s['action']!=s['full'] else ' '} {s['index']:3}   {s['line']:4}   "
              f"{via:9} {action(s['full']):31} {action(s['action'])}")
    if index is None:
        index = max(row["sites"],key=lambda s:(s["action"]!=s["full"],s["direct"]))["index"]
    if index<0 or index>=len(row["sites"]):
        raise SystemExit("Site outside this case")
    site = row["sites"][index]
    x = site["x"]
    print(RULE)
    print(f"  Site {index}  PC {site['pc']}  L{site['line']}  {site['source']}")
    print(f"  Emission {site['status']}   {site.get('size',0)} B   Guards {site.get('guards',0)}")
    for i in site["route"]:
        k,t,_,_ = model["tree"][i]
        if k!=LEAF:
            print(f"  Node {i:2}    {INPUTS[k]}   {x[k]} {'<=' if x[k]<=t else '>'} {t}")
            continue
        stats = read(folder/"leaves.json")[str(i)]
        decision = "query" if t==CONSULT else action(t) if site["direct"] else "invalid, query"
        print(f"  Leaf {i:2}    {decision}    Calibration matches "
              f"{stats['agree']}/{stats['check']} for {action(stats['candidate'])}")
    ranking = sorted(options(x),key=site["scores"].__getitem__,reverse=True)
    print("  Network replayed outside timed run" if site["direct"] else "  Network queried")
    for a in ranking[:3]:
        print(f"    {action(a):32} {site['scores'][a]:7} Q14")
    if features:
        print("  * marks a decision change when zeroing this input with eligibility fixed.")
        for i,(k,v) in enumerate(zip(INPUTS,x,strict=True)):
            alt = x.copy()
            alt[i] = 0
            # Hold the legal set fixed, including the original horizon.
            path = []
            route(model["tree"],alt,path)
            leaf = model["tree"][path[-1]][1]
            a = leaf if leaf in ranking else max(options(x),key=scores(model,alt).__getitem__)
            print(f"  {'*' if a!=site['action'] else ' '} x[{i:2}] {k:24} {v:3}")


if __name__=="__main__":
    try:
        main(display,explain)
    except KeyboardInterrupt:
        pass
