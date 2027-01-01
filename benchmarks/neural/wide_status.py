"""Dashboard for the wide CPU experiment. Never mix live timings and replay."""
import argparse
import fcntl
import json
from pathlib import Path
import re
import sys
import time

from wide import LIVES

NAMES={"wide-rule":"Manual rule","adapt-model":"V3   316 B","wide-small":"QAT  5720 B","wide-big":"QAT 15512 B"}
LINE="-"*80


def display(root):
    log=root/"session.log"
    if not log.is_file() or not (root/"session.lock").is_file():
        print("  Waiting for session files in",root)
        return
    with log.open("rb") as f:
        f.seek(max(0,log.stat().st_size-32768))
        tail=f.read().decode(errors="replace").splitlines()
    with (root/"session.lock").open() as lock:
        try:
            fcntl.flock(lock,fcntl.LOCK_SH|fcntl.LOCK_NB)
            active=False
        except BlockingIOError:
            active=True
    print("  LIBRUBYCORE  /  LAB V4  / ", "RUNNING" if active else "STOPPED")
    reports=sorted(root.glob("gen-*/live.json"))
    done=int(reports[-1].parent.name[4:]) if reports else 0
    match=next((re.match(r"resume=(\d+) goal=(\d+)",s) for s in reversed(tail) if s.startswith("resume=")),None)
    if match and int(match[2])>done:
        goal=int(match[2])
        batches=sorted((root/"replay").glob("batch-*.json"))
        total=json.loads(batches[-1].read_text())[-1]["index"]+1 if batches else 0
        f=min(1,max(0,(total-done)/(goal-done)))
        bar=int(f*20)
        print(f"  Checkpoint {goal:,} [{'#'*bar}{'.'*(20-bar)}] {f:4.0%}  Total {total:,}")
        if total==goal:
            msg=tail[-1][:72] if tail[-1].startswith(("epoch=","training=")) else "Training and testing in the JIT"
            print(" ",msg)
    elif not reports:
        print("  Preparing the baseline JIT...")
    if reports:
        live=json.loads(reports[-1].read_text())
        info=json.loads((reports[-1].parent/"report.json").read_text())
        print(f"  CHECKPOINT {done:,}   GNN teacher {info['params']:,} parameters   Training {info['train']:,}")
        print(f"  Validation {info['valid']:,} programs   {info['sites']:,} sites   "
              f"{info['unique']:,} distinct inputs   {info['edges']:,} edges")
        print(LINE)
        print(f"  LIVE JIT   CPU savings vs default JIT on {live['n']} fixed cases including inference")
        print("  + less CPU / - more CPU       Recent = separate sample")
        print("  Model           Overall     Short    Medium      Long    Reused      Recent")
        for k,label in NAMES.items():
            ref=live["anchor"][k]
            ratios=[ref["cpu_ratio"]]+[ref["by_lifetime"][life] for life in LIVES]
            recent=live["recent"].get(k)
            final=f"{(1-recent['cpu_ratio'])*100:+.2f}%" if recent else "-"
            print(f"  {label:13}"+''.join(f"{(1-v)*100:+9.2f}%" for v in ratios)+f"{final:>12}")
        print(LINE)
        print("  Decisions     Default     Lean    Defer    Facts     Call     Soon    ns/net")
        for k,label in NAMES.items():
            speed=live["cpu_ns"].get(k[5:])
            print(f"  {label:13}"+''.join(f"{v:9}" for v in live["anchor"][k]["actions"])+
                  (f"{speed:10.0f}" if speed else "         -"))
        if "scalar_small" in live["cpu_ns"]:
            ns=live["cpu_ns"]
            print(f"  CPU per network (ns)     5720 B  {ns['scalar_small']:.0f} -> {ns['small']:.0f}"
                  f"    15512 B  {ns['scalar_big']:.0f} -> {ns['big']:.0f}   (scalar -> auto)")
        print("  QAT vs float (different decisions)   "+"   ".join(
            f"{m['bytes']} B  {m['different_fp']}/{info['sites']}" for m in info["students"].values()))
        print(LINE)
    if not active and tail:
        print("  Last line",tail[-1][:90])


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("root",type=Path)
    cli.add_argument("--watch",action="store_true")
    args=cli.parse_args()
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
