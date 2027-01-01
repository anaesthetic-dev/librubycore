"""Small ASCII display for the remote admission laboratory. Standard library only."""
import argparse
import fcntl
import json
from pathlib import Path
import re
import sys
import time

RULE = "-"*73
NAMES = (("dense","Dense"),("graph","GNN"),("diffusion","Diffusion"))
STUDENTS = (("direct","No teacher"),*NAMES)


def gain(value):
    return f"{100*(1-value):+.2f}%"


def table(folder, live_path=None):
    data = json.loads((folder/"report.json").read_text())
    scores = data["scores"]
    lines = [f"  CHECKPOINT {data['generation']:,}    Training {data['train']:,}    "
             f"Validation {data['valid']:,}    {data['seconds']:.1f} s",
             "  CPU savings vs current JIT           + faster        - slower",
             RULE, "  REPLAY              Global     Short    Medium      Long      Reused"]
    def row(label, score):
        values = [score["cpu_ratio"]]+[score["by_lifetime"].get(k)
                   for k in ("short","medium","long","reused")]
        lines.append(f"  {label:16}"+''.join(f"{gain(v) if v is not None else '-':>10}" for v in values))
    if "fixed_rule" in scores:
        row("Fixed delay",scores["fixed_rule"])
        row("Detect reuse",scores["span_rule"])
        row("Lean only",scores["lean"])
    else:
        row("Manual rule",scores["span_rule"])
    row("INT8 original",scores["int8"])
    lines.append("  Teachers ~500k")
    for key,label in NAMES:
        row("  "+label,scores["large_"+key])
    if "forecast_ratio" in scores["large_dense"]:
        lines.append("  Overall forecast    " + "   ".join(
            f"{name} {gain(scores['large_'+k]['forecast_ratio'])}" for k,name in NAMES))
    lines.append("  316 B INT8 students")
    for key,label in STUDENTS:
        row("  "+label,scores["int8_"+key])
    live_path = live_path or folder/"live.json"
    if live_path.exists():
        live = json.loads(live_path.read_text())["scores"]
        live_n = int(live_path.parent.name.split("-")[1])
        lines.append(f"  LIVE JIT {live_n:>7,}    Global     Short    Medium      Long      Reused")
        for key,label in STUDENTS:
            row("  "+label,live[key])
    else:
        lines.append("  Replay estimates decisions. Inference inside the JIT is still unmeasured.")
    lines.append(RULE)
    return "\n".join(lines)


def bar(n, goal):
    part = max(0,min(1000,n-goal+1000))
    done = part//50
    return f"  Checkpoint {goal:,} [{'#'*done}{'.'*(20-done)}] {part//10:3}%  Total {n:,}"


def stream(root):
    goal = 0
    for raw in sys.stdin:
        line = raw.rstrip()
        if match:=re.match(r"resume=(\d+) goal=(\d+)",line):
            n,goal = map(int,match.groups())
            print(bar(n,goal))
        elif match:=re.match(r"checkpoint=(\d+) elapsed=([.\d]+)",line):
            print(bar(int(match[1]),goal)+f"   {match[2]} s")
        elif match:=re.match(r"large validation=(\d+)", line):
            print(table(root/"large"/f"gen-{int(match[1]):06}"))
        elif line.startswith("large generation="):
            print("  Training teachers and students...")
        elif line.startswith("large checkpoint="):
            print("  "+line.replace("large checkpoint=","Checkpoint ").replace("epoch=","epoch "))
        elif line.startswith('{"generation":'):
            print("  Baselines ready. Full report in report.json")
        elif not line.startswith(("screen=","validation_cpu_ratio=")):
            print(line)


def display(root):
    log = root/"session.log"
    if not log.is_file() or not (root/"session.lock").is_file():
        print("  Waiting for session files in",root)
        return
    with log.open("rb") as f:
        f.seek(max(0,log.stat().st_size-16384))
        tail = f.read().decode(errors="replace").splitlines()
    with (root/"session.lock").open() as lock:
        try:
            fcntl.flock(lock,fcntl.LOCK_SH|fcntl.LOCK_NB)
            state = "STOPPED"
        except BlockingIOError:
            state = "RUNNING"
    progress = next((s for s in reversed(tail) if s.startswith(("  [","  Checkpoint ")) and "[" in s), "")
    reports = sorted((root/"large").glob("gen-*/report.json"))
    print(f"  LIBRUBYCORE   /   Neural laboratory   /   {state}")
    print(progress)
    if reports:
        actual = sorted((root/"large").glob("gen-*/live.json"))
        print(table(reports[-1].parent,actual[-1] if actual else None))
    if state=="STOPPED":
        print("  Last line",tail[-1][:80] if tail else "-")
    elif tail and "epoch " in tail[-1]:
        print(tail[-1])


if __name__=="__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("root",type=Path)
    mode = cli.add_mutually_exclusive_group()
    mode.add_argument("--stream",action="store_true")
    mode.add_argument("--watch",action="store_true")
    args = cli.parse_args()
    if args.stream:
        stream(args.root)
    else:
        try:
            while True:
                if args.watch and sys.stdout.isatty():
                    print("\033[H\033[2J",end="")
                display(args.root)
                if not args.watch:
                    break
                time.sleep(5)
        except KeyboardInterrupt:
            pass
