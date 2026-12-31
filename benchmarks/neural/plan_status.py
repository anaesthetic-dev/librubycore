"""Read-only, no torch and no JIT reruns. All times come from saved measurements."""
import argparse
import fcntl
import json
from pathlib import Path
import re
import sys
import time

from plan import BITS, DIGITS
from plan_live import FEATURES, V6_FEATURES, promising
from wide import LIVES

RULE = "-"*79
LABELS = {"wide-rule": "Manual rule", "wide-small": "V4 5720 B",
          "v5-all": "Enable all", "v5-model": "V5 6116 B",
          "v6-static": "V6 fixed", "v6-model": "V6 adaptive"}
NAMES = {1: "inline", 2: "types", 4: "escape", 8: "registers"}


def action(a):
    if a == 16:
        return "wait"
    return "+".join(NAMES[b] for b, _ in BITS if a & b) or "normal"


def read(path):
    return json.loads(path.read_text())


def trials(details):
    """Exploratory evidence only. Do not select a winning checkpoint from this."""
    result = []
    for row in details.values():
        for t in row["interventions"]:
            if "samples" not in t:
                continue
            check = t.get("confirmation")
            stable = bool(check and check["wins"] >= 10 and min(check["halves"]) > 1)
            gain = check["savings"] if stable else t["savings"]
            result.append((stable, gain, row["index"], t["site"], t["alternative"]))
    return sorted(result, reverse=True)


def display(root, folder, active, tail):
    done = int(folder.name[4:]) if folder else 0
    v6 = ((folder/"split_models.json").exists() if folder else
          (root/"manifest").is_file() and "split.py" in (root/"manifest").read_text())
    version = "V6" if v6 else "V5"
    print(f"  LIBRUBYCORE  /  LAB {version}  /", "RUNNING" if active else "STOPPED")
    goal = next((int(m[1]) for s in reversed(tail) if (m := re.search(r"goal=(\d+)", s))), 0)
    if goal > done:
        batches = sorted(root.glob("replay/batch-*.json"))
        total = read(batches[-1])[-1]["index"]+1 if batches else 0
        progress = max(0, min(1, (total-done)/(goal-done)))
        print(f"  Checkpoint {goal:,} [{'#'*int(progress*20):.<20}] {progress:4.0%}  Total {total:,}")
    if (not active and tail) or not folder or (tail and tail[-1].startswith(("training=", "epoch="))):
        print(" ", tail[-1][:76] if tail else "Preparing the compiler")
    if folder is None:
        return
    live, info = read(folder/"live.json"), read(folder/"report.json")
    print(f"  Completed {done:,}    GNN {info['params']:,} parameters    INT8 {info['bytes']:,} B")
    print(f"  Training {info['train']:,}   Validation {info['valid']:,}   "
          f"Sites {info['sites']:,}   Edges {info['edges']:,}")
    if v6:
        print(f"  Extra replay cases {info['retained']}   Confirmed training errors {info['confirmed']}")
    print(RULE)
    print("  CPU vs default JIT including inference. Positive = less CPU.")
    print(f"  {live['n']} fixed cases per checkpoint. Recent cases measured separately.")
    print("  Policy          Overall     Short    Medium      Long    Reused      Recent")
    for key in live["anchor"]:
        label = LABELS[key]
        v = live["anchor"][key]
        ratios = [v["cpu_ratio"]]+[v["by_lifetime"][k] for k in LIVES]
        recent = live["recent"].get(key)
        final = f"{(1-recent['cpu_ratio'])*100:+.2f}%" if recent else "-"
        print(f"  {label:13}"+"".join(f"{(1-r)*100:+9.2f}%" for r in ratios)+f"{final:>12}")
    print(RULE)
    d = live["diagnostics"]
    print(f"  {version} applied / requested across fixed and recent cases. Extra changes only.")
    print("  "+"    ".join(f"{NAMES[b]} {d.get('used_'+k,0)}/{d.get('asked_'+k,0)}" for b, k in BITS))
    ns = live["cpu_ns"]["auto"]
    if v6:
        print(f"  Both networks {ns:.0f} ns   Deferrals {d.get('deferred',0)}   "
              f"Reviews {d['reviews']}   Recompiles {d['revisions']}")
        print(f"  GNN disagreements on admission {d.get('gate_disagree',0)}/{d.get('gate_comparable',0)}"
              f"   on optimization {d.get('opt_disagree',0)}/{d.get('opt_comparable',0)}")
        print(f"  Requests matching default JIT code {d.get('identical',0)}")
    else:
        print(f"  Network {ns:.0f} ns    Deferrals {d.get('deferred',0)}    "
              f"GNN disagreements on identical inputs {d.get('disagree',0)}/{d.get('comparable',0)}")
    ranked = trials(read(folder/"debug.json"))
    if ranked and ranked[0][0]:
        _, gain, index, site, alt = ranked[0]
        print(f"  Repeated in 12 pairs  #{index} site {site}  {action(alt)}  {gain:+.2f}% CPU saved")
    else:
        print("  No site improvement passed both repeat checks.")
    print(f"  Details with --explain --cut {done}")
    print(RULE)


def code_stats(site):
    if site["status"] != "published":
        return site["status"]
    return (f"{site['size']} B, {site['guards']} guards, "
            f"{site['forwarded']} register reads, {site['arrays']} virtual arrays")


def explain(folder, case, index, features):
    data = read(folder/"debug.json")
    ranked = trials(data)
    if case is None and ranked:
        _, _, case, default_site, _ = ranked[0]
        if index is None:
            index = default_site
    if case is None:
        case = int(min(data, key=lambda k: data[k]["saving"]))
    if str(case) not in data:
        raise SystemExit("Available cases  "+" ".join(data))
    row = data[str(case)]
    print(f"  CHECKPOINT {int(folder.name[4:]):,}   #{case} {row['family']} / {row['lifetime']}   "
          f"Savings vs default JIT {row['saving']:+.2f}%")
    print(f"  Checksum {row['checksum']}   Steps {row['steps']:,}   Plan {row['plan']}")
    print(RULE)
    print("  Site   Line   PC    Network action                   Emitter change")
    for s in row["sites"]:
        effect = ", ".join(NAMES[b] for b in s.get("applied", []))
        why = "same bytes" if s.get("unchanged") else s["status"]
        print(f"  {s['index']:5} {s['line']:6} {s['pc']:4}    {action(s['action']):32} {effect or why}")
    if row.get("skip"):
        print("  Site order changed. Skipping the individual comparison.")
        return
    tested = [r for r in ranked if r[2] == case]
    if index is None:
        index = tested[0][3] if tested else 0
    if not 0 <= index < len(row["sites"]):
        raise SystemExit("Site missing from this case")
    s = row["sites"][index]
    print(RULE)
    print(f"  #{case} site {index}   L{s['line']} PC {s['pc']}    {s['source']}")
    for op in s["ops"]:
        print(f"  {op['kind']:14} L{op['line']} PC {op['pc']}    {op['source']}")
    print("  Default JIT   ", code_stats(s["original"]))
    v6 = "gate" in s
    print("  JIT with V6   " if v6 else "  JIT with V5   ", code_stats(s))
    if v6:
        print(f"  INT32 admission    compile {s['gate'][0]}    wait {s['gate'][1]}")
        if s["action"]==16:
            print("  Deferred for up to 256 visits. Optimizer skipped.")
        else:
            print("  Extra options allowed by the compiler   ",
                  action(sum(b for b,_ in BITS if b in s["legal"])))
        for review in row["reviews"]:
            if review["key"]==s["key"]:
                cause = "guard failures" if review["reason"]==1 else "side exits"
                print(f"  Review after {review['exits']} {cause} without completing an iteration.")
    print(f"  Guards removed by alias analysis {s.get('removed',0)}   "
          f"Register assignments {s.get('assigned',0)}")
    width = 48 if s["action"]==16 else len(s["x"])
    same = s["reference_x"][:width] == s["x"][:width]
    if s["status"] == "published" and s["action"] and s["unchanged"]:
        print("  No visible local effect. Code matches the default JIT fingerprint.")
    elif s["status"] in ("unsupported", "unpublished", "retry"):
        print("  The compiler rejected this plan. Check eligibility and guards.")
    elif not same:
        print("  Runtime inputs changed. Isolate this change before assessing distillation.")
    elif s["teacher"] != s["action"]:
        print("  The local policy disagrees with the teacher. Only the teacher sees the graph.")
    else:
        print("  Both models agree on the action. Check the cost estimate.")
    print("  GNN teacher on the reference graph   ", action(s["teacher"]),
          "(same local input)" if same else "(local context changed)")
    if v6:
        print("  INT32 margin over the best eligible plan. A tie favors compilation.")
    else:
        print("  INT32 scores. Highest eligible score wins. These are not probabilities.")
    for a in sorted(s["legal"], key=lambda a: -s["scores"][a])[:4]:
        choice = "*" if s["action"] == a else " "
        print(f"   {choice} {DIGITS[a]} {action(a):36} {s['scores'][a]:8}")
    print("  Ineligible actions  ", "".join(c for a, c in enumerate(DIGITS) if a not in s["legal"]) or "-")
    if features:
        for i, (label, v, ref) in enumerate(zip(V6_FEATURES if v6 else FEATURES, s["x"][:width], s["reference_x"])):
            print(f"  x[{i:2}] {label:24} {v:3}   reference {ref:3}")
    changes = [t for t in row["interventions"] if t["site"] == index]
    if not changes:
        print("  No fresh pairs here. Probing the two slowest cases per group.")
        return
    print(RULE)
    print("  Only this site changes. Fixed plans exclude inference and tracing.")
    for t in changes:
        name = action(t["alternative"])
        if t.get("identical"):
            print(f"  {name}    same code fingerprint, no gain attributed")
            continue
        a, b = t["halves"]
        wins = t["wins"]
        mark = "hint" if promising(t) else "exploratory"
        print(f"  {name}   savings {t['savings']:+.2f}%   "
              f"{wins}/8   halves {a:+.2f}% {b:+.2f}%  {mark}")
        if "confirmation" in t:
            c = t["confirmation"]
            repeated = c["wins"] >= 10 and min(c["halves"]) > 1
            if repeated and same:
                if s["teacher"] == t["alternative"]:
                    print("     The teacher chose this improvement and the student missed it.")
                elif s["teacher"] == s["action"]:
                    print("     Both missed the alternative in this context.")
            print(f"     Another 12 pairs   {c['savings']:+.2f}%   {c['wins']}/12    "
                  + ("repeated" if repeated else "unconfirmed"))
        print("    ", code_stats(t["alt_site"]))
        print("     "+"   ".join(f"{k} {row['counters'][k]} -> {t['counters'][k]}"
                                for k in ("helpers", "exits", "code_bytes")))
        if t["sensitivity"]:
            print("     Margin contribution against this option when x[i] is set to zero")
            print("     "+"   ".join(f"{e['feature']}({e['value']}) {e['effect']:+d}"
                                    for e in t["sensitivity"][:3]))
    print("  Sensitivity uses a fixed mask. These changes do not prove causality.")
    print("  Candidates come from multiple trials. Verify on other workloads.")


def main(show=display, inspect=explain):
    cli = argparse.ArgumentParser()
    cli.add_argument("root", type=Path)
    cli.add_argument("--watch", action="store_true")
    cli.add_argument("--cut", type=int)
    cli.add_argument("--explain", action="store_true")
    cli.add_argument("--case", type=int)
    cli.add_argument("--site", type=int)
    cli.add_argument("--features", action="store_true")
    args = cli.parse_args()
    root = args.root
    while True:
        if args.watch and sys.stdout.isatty():
            print("\033[H\033[2J", end="")
        reports = sorted(root.glob("gen-*/live.json"))
        folder = reports[-1].parent if reports else None
        if args.cut is not None:
            folder = root/f"gen-{args.cut:06}"
            if not (folder/"live.json").exists():
                raise SystemExit("Incomplete checkpoint")
        if folder and (args.explain or args.case is not None or args.site is not None or args.features):
            inspect(folder, args.case, args.site, args.features)
        else:
            active, tail = False, []
            if (root/"session.log").is_file():
                with (root/"session.log").open("rb") as f:
                    f.seek(max(0, (root/"session.log").stat().st_size-32768))
                    tail = f.read().decode(errors="replace").splitlines()
            if (root/"session.lock").is_file():
                with (root/"session.lock").open() as lock:
                    try:
                        fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
                    except BlockingIOError:
                        active = True
            show(root, folder, active, tail)
        if not args.watch:
            break
        time.sleep(5)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
