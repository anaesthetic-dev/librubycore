"""V7 read-only dashboard. Never runs training or a benchmark."""
from functools import lru_cache
import math
import re

from plan import logits
from plan_live import FEATURES
from plan_status import action, main, read, RULE
from residual import MIN_GAIN, MIN_NS, override

LABELS = {"wide-rule":"Manual rule","v5-model":"V5","v6-model":"V6",
          "v7-shadow":"V5 + query","v7-model":"V7"}
INPUTS = FEATURES+("inline V5","V5 types","escape V5","V5 registers","V5 wait",
                   "compile margin","wait margin","outer span","visits",
                   "visits / 4","loop depth","work","calls","literals",
                   "weight","arithmetic")


def percent(ratio):
    return f"{100*(1-ratio):+.2f}%"


@lru_cache(maxsize=None)
def closed_pair(path):
    return read(path)["paired_recent"]


def history(root,done):
    # The fixed panel repeats. Only the disjoint recent panels enter this line.
    records = []
    for p in sorted(root.glob("gen-*/live.json")):
        if int(p.parent.name[4:])<=done:
            pair = closed_pair(p)
            if pair:
                records.append(pair["v5-model"])
    if records:
        n = sum(r["n"] for r in records)
        ratio = math.exp(sum(r["n"]*math.log(r["ratio"]) for r in records)/n)
        print(f"  All checkpoints, recent    V7 vs V5 {percent(ratio)}   "
              f"wins {sum(r['wins'] for r in records)}/{n}")


def progress(root,folder,active,tail,version):
    done = int(folder.name[4:]) if folder else 0
    goal = next((int(m[1]) for s in reversed(tail) if (m:=re.search(r"goal=(\d+)",s))),0)
    print(f"  LIBRUBYCORE  /  LAB V{version}  /", "RUNNING" if active else "STOPPED")
    if goal>done:
        batches = sorted(root.glob("replay/batch-*.json"))
        total = read(batches[-1])[-1]["index"]+1 if batches else 0
        frac = min(1,max(0,(total-done)/(goal-done)))
        if total<goal:
            stage = "measuring"
        elif (root/f"gen-{goal:06}"/"report.json").exists():
            stage = "JIT test"
        else:
            stage = "training"
        print(f"  Checkpoint {goal:,} [{'#'*int(frac*20):.<20}] {frac:4.0%}  Total {total:,}    {stage}")
    if tail and (not active or tail[-1].startswith("epoch=")):
        print(" ",tail[-1][:76])
    return done


def panel(live,labels):
    print(RULE)
    print("  CPU savings vs default JIT including inference. Positive = less CPU.")
    print("  Policy         40 fixed     Short    Medium      Long    Reused      Recent")
    for key,label in labels.items():
        a = live["anchor"][key]
        recent = live["recent"].get(key)
        vals = [a["cpu_ratio"]]+[a["by_lifetime"][k] for k in ("short","medium","long","reused")]
        print(f"  {label:13}"+"".join(f"{percent(v):>10}" for v in vals)+
              f"{percent(recent['cpu_ratio']) if recent else '-':>12}")
    print(RULE)


def display(root,folder,active,tail):
    done = progress(root,folder,active,tail,7)
    if not folder:
        return
    live,info = read(folder/"live.json"),read(folder/"report.json")
    print(f"  Completed {done:,}   GNN EMA {info['params']:,} parameters   "
          f"V5 + {info['extra']:,} B = {info['bytes']:,} B")
    print(f"  Training {info['train']:,} paired programs   "
          f"Measured sites {info['trials']:,}   Retained {info['retained']}")
    print(f"  Confirmed errors {info['confirmed']}   Validation {info['valid']} programs")
    panel(live,LABELS)
    print("  Paired CPU time, V7 vs V5. Eight rounds per program.")
    for key,label in (("paired","Fixed"),("paired_recent","Recent")):
        if live[key]:
            p = live[key]["v5-model"]
            s = live[key]["v7-shadow"]
            print(f"  {label:10} {percent(p['ratio']):>9}   wins {p['wins']:2}/{p['n']}   "
                  f"V7 vs shadow {percent(s['ratio'])}")
    history(root,done)
    print(RULE)
    d = live["diagnostics"]
    changes = d.get("wait",0)+d.get("compile",0)
    print(f"  Changes {changes}/{d['eligible']} eligible   Earlier {d.get('compile',0)}   "
          f"Later {d.get('wait',0)}   Extra network {live['cpu_ns']['auto']:.0f} ns")
    print(f"  Teacher disagreements on identical inputs {d.get('disagree',0)}/{d.get('comparable',0)}")
    print(f"  Paired changes    help {d.get('changed_helps',0)}   "
          f"hurt {d.get('changed_hurts',0)}   unclear {d.get('changed_unclear',0)}")
    print(f"  Details with --explain --cut {done}")
    print(RULE)


def explain(folder,case,index,features):
    data = read(folder/"debug.json")
    if case is None:
        case = max(data.values(),key=lambda r:(bool("1" in r["bits"]),r["ratio"]))["index"]
    if str(case) not in data:
        raise SystemExit("Case outside the panels for this checkpoint")
    row = data[str(case)]
    print(f"  Checkpoint {int(folder.name[4:])}    #{case} {row['family']} / {row['lifetime']}    "
          f"Savings V7 vs V5 {percent(row['ratio'])}")
    print(f"  Checksum {row['checksum']}   Steps {row['steps']:,}")
    print(RULE)
    print("   Site   Line     V5                             V7")
    for s in row["sites"]:
        print(f"  {'*' if s['changed'] else ' '} {s['index']:3}   {s['line']:4}     "
              f"{action(s['anchor']):30} {action(s['action'])}")
    if index is None:
        index = max(row["sites"],key=lambda s:(s["changed"],"test" in s,s["h"]>0))["index"]
    if index<0 or index>=len(row["sites"]):
        raise SystemExit("Site outside this case")
    s = row["sites"][index]
    x,h = s["x"],s["h"]
    print(RULE)
    print(f"  Site {index}  PC {s['pc']}  L{s['line']}    {s['source']}")
    if h:
        c,r,g = s["scores"]
        print(f"  Estimated visits left {h}    Extra compile cost {c/1000:+.2f} us")
        print(f"  Estimated runtime savings per visit {r/128:+.1f} ns")
        print(f"  Estimated gain from compiling now {(r*h/128-c)/1000:+.2f} us   "
              f"log margin {g/65536:+.4f}")
        print(f"  Overriding V5 requires an estimated gain above "
              f"{MIN_NS/1000:g} us and at least {MIN_GAIN/65536:.4f} log.")
        if "teacher" in s:
            teacher = override(s["teacher"],h,x[52])
            print("  EMA teacher on the same input   ", "change" if teacher else "keep")
        else:
            print("  Input differs from the teacher's input.")
    else:
        print("  Unknown or long span. Keeping V5 and skipping the extra network.")
    t = s.get("test")
    if t and not t.get("rejected"):
        print(f"  Changing only this site vs keeping it    {t['saving']:+.2%}   wins {t['wins']}/8")
        print("  Diagnostic without inference. Later decisions may change.")
    elif t:
        print("  Trial discarded after a change in site order.")
    if features:
        model = read(folder/"residual_models.json")["res"]
        print("  * marks a decision change when zeroing this input with horizon fixed.")
        for i,(k,v) in enumerate(zip(INPUTS,x,strict=True)):
            changed = False
            if h and v:
                alt = x.copy()
                alt[i] = 0
                changed = override(logits(model,alt),h,x[52])!=s["changed"]
            print(f"  {'*' if changed else ' '} x[{i:2}] {k:24} {v:3}")


if __name__=="__main__":
    try:
        main(display,explain)
    except KeyboardInterrupt:
        pass
