"""Replay missed decisions and fresh counterfactuals without running any Ruby."""
import argparse
from collections import Counter
from math import log
from pathlib import Path
from statistics import median

from group import predict, STRATEGIES
from plan_status import read, RULE


def evidence(row,before,after):
    original = row["times"]
    observed = row["extra"]
    trials = [i for i in (0,2,3,4,1) if original[i]]
    def differences(data,i):
        return [log(a/b) for a,b in zip(data[before],data[i],strict=True)]
    alt = max(trials,key=lambda i:median(differences(original,i)))
    confirm = differences(observed,alt)
    wins = sum(x>0 for x in confirm)
    verified = len(confirm)==6 and wins>=5 and median(confirm)>.02
    if verified!=("confirmed" in row) or (verified and
            row["confirmed"]!=dict(before=before,after=alt)):
        raise ValueError(f"replay mismatch at case {row['index']}")
    saving = median(100*(1-b/a) for a,b in zip(observed[before],observed[alt],strict=True))
    return dict(row=row,before=before,after=after,alt=alt,wins=wins,
                saving=saving,verified=verified)


def inspect_cut(root,folder,previous):
    prev = int(previous.name[4:])
    now = int(folder.name[4:])
    old = read(previous/"group_models.json")["group"]
    new = read(folder/"group_models.json")["group"]
    rows = []
    for start in range(prev,now,20):
        for row in read(root/f"replay/batch-{start:07}.json"):
            if "extra" in row:
                if row["split"]!="train":
                    raise ValueError("unexpected intervention outside training")
                rows.append(evidence(row,predict(old,row["x"])[0],predict(new,row["x"])[0]))
    return rows


def main():
    cli = argparse.ArgumentParser()
    cli.add_argument("root",type=Path)
    cli.add_argument("--misses",action="store_true")
    cli.add_argument("--cut",type=int)
    cli.add_argument("--case",type=int)
    args = cli.parse_args()
    cuts = sorted(p.parent for p in args.root.glob("gen-*/live.json"))
    if args.cut is not None or args.case is not None:
        found = [i for i,p in enumerate(cuts) if (int(p.name[4:])==args.cut
                 if args.cut is not None else int(p.name[4:])>args.case)]
        if not found:
            raise SystemExit("No completed checkpoint for this request")
        cuts = cuts[:found[0]+1]
    if len(cuts)<2:
        print("  Needs two completed checkpoints for a before/after comparison.")
        return
    folder,previous = cuts[-1],cuts[-2]
    items = inspect_cut(args.root,folder,previous)
    misses = [r for r in items if r["verified"]]
    switched = sum(r["after"]==r["alt"] for r in misses)
    held = sum(r["after"]==r["before"] for r in misses)
    print(f"  V9   Training interventions   {int(previous.name[4:]):,} -> {int(folder.name[4:]):,}")
    print(f"  Rechecked {len(items)}    Confirmed {len(misses)}    Unconfirmed {len(items)-len(misses)}")
    print(f"  After training   Picked winner {switched}    Unchanged {held}    Other {len(misses)-switched-held}")
    print("  Decisions replayed on the same inputs. CPU savings refer to repeat trials.")
    print(RULE)
    print("  Case       Family       Lifetime    Old     Winner   New       CPU    Wins")
    selected = sorted(misses,key=lambda e:-e["saving"])[:10]
    if args.case is not None:
        selected = [r for r in items if r["row"]["index"]==args.case]
        if not selected:
            raise SystemExit("Case had no repeated trial in this interval")
    for e in selected:
        r = e["row"]
        before,alt,after = (STRATEGIES[e[k]] for k in ("before","alt","after"))
        print(f"  {r['index']:7}    {r['family']:13}{r['lifetime']:10}  {before:7} {alt:8} "
              f"{after:6} {e['saving']:+7.2f}%   {e['wins']}/6")
        if args.case is not None:
            print("  Confirmed" if e["verified"] else "  Alternative was not confirmed.")
            for i in (e["before"],e["alt"]):
                print(f"  {STRATEGIES[i]:7} CPU us   "+" ".join(f"{t/1000:.2f}" for t in r["extra"][i]))
            print(r["source"])
    print(RULE)
    counts = Counter((e["before"],e["alt"]) for e in misses)
    print("  Most frequent misses   "+"   ".join(
          f"{STRATEGIES[a]} -> {STRATEGIES[b]} ({n})" for (a,b),n in counts.most_common(3)))
    print("  Selected training cases only. Use the separate live panels to judge speed.")


if __name__=="__main__":
    main()
