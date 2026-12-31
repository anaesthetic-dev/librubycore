"""Single-worker replay collection. Only run the fixed templates in cases.py."""
import argparse
import collections
import fcntl
import hashlib
import json
import os
from pathlib import Path
import random
import signal
import statistics
import subprocess
import tempfile
import time

from cases import program

ACTIONS = ("base", "keep", "pause")
ADAPTIVE = os.environ.get("RB_LAB_ADAPT") == "1"
ADMISSION = ("base", "lean", "watch") if ADAPTIVE else ("base", "delay", "defer")
PREFIX = "adapt-" if ADAPTIVE else "admit-"
STOP = False


def stop(*_):
    global STOP
    STOP = True


def save(path, obj):
    tmp = path.with_suffix(".partial")
    with tmp.open("w") as f:
        json.dump(obj, f, separators=(",", ":"), allow_nan=False)
        f.flush()
        os.fsync(f.fileno())
    tmp.replace(path)


def run(cmd, mode="idle", policy="base", target=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith(("RB_JIT", "RB_NEURAL"))}
    env.update(RB_JIT=mode, RB_NEURAL=policy)
    if target is not None:
        if isinstance(target, tuple):
            target, key, other = target
            env["RB_NEURAL_PARTNER"] = f"{key}:{other}"
        env["RB_NEURAL_TARGET"] = str(target)
    out = subprocess.run(cmd, text=True, capture_output=True, timeout=5, env=env)
    if out.returncode:
        raise RuntimeError(f"{policy} status={out.returncode} {out.stderr[-500:]}")
    return out


def measure(build, path, expected, repeats, policy, target=None):
    out = run([build / "ruby-steady", path, "# measure", str(expected), str(repeats), "--cold"],
              "idle" if policy == "idle" else "direct", policy, target)
    metrics = dict(t.split("=", 1) for t in out.stdout.split() if "=" in t)
    if int(metrics["checksum"]) != expected:
        raise ValueError("checksum mismatch")
    return {k: float(v) if "." in v else int(v) for k, v in metrics.items()}, out.stderr


def graph(trace, width=12):
    nodes, edges = {}, []
    for line in trace.splitlines():
        fields = line.split()
        if not fields:
            continue
        if fields[0] == "nn_site":
            key, base, pc, *features = map(int, fields[1:])
            if len(features) != width:
                raise ValueError("incompatible feature schema")
            nodes.setdefault(key, dict(key=key, pc=pc, base=base, x=features))
        if fields[0] == "nn_call":
            edges.append(list(map(int, fields[1:])))
    return list(nodes.values()), sorted(set(map(tuple, edges)))


def duel(build, path, i, seed, rounds, family=None, model=False):
    split, family, source = program(i, seed, family)
    path.write_text(source)
    expected = int(run([build / "ruby-core", path]).stdout)
    warm, _ = measure(build, path, expected, 2, "idle")
    count = min(60, max(4, round(4 / max(warm["cpu_ms"], .01))))
    plain, _ = measure(build, path, expected, count, "idle")
    traced, text = measure(build, path, expected, count, "trace")
    nodes, edges = graph(text)
    record = dict(index=i, seed=seed, split=split, family=family, source=source,
                  checksum=expected, nodes=nodes, edges=edges, idle=plain, trace=traced)
    if traced["vm_steps"] != plain["vm_steps"]:
        raise ValueError("trace step mismatch")
    if not nodes:
        return dict(record, status="ineligible")
    rng = random.Random(seed + i * 17)
    target = rng.randrange(len(nodes))
    key = nodes[target]["key"]
    record["target"] = target
    rows = []
    for n in range(rounds):
        order = list(ACTIONS) + (["model"] if model else [])
        if n % 2 == 0:
            rng.shuffle(order)
            first = order[:]
        else:
            order = first[::-1]
        row = {}
        for action in order:
            sample, _ = measure(build, path, expected, count, action,
                                key if action in ("keep", "pause") else None)
            if sample["vm_steps"] != plain["vm_steps"]:
                raise ValueError(f"{action} step mismatch {sample['vm_steps']}/{plain['vm_steps']}")
            if action in ("keep", "pause") and not sample["nn_" + action]:
                return dict(record, status="unstable_site")
            row[action] = sample
        rows.append(row)
    ratios = {act: statistics.median(r[act]["cpu_ms"]/r["base"]["cpu_ms"] for r in rows)
              for act in rows[0]}
    best = min(ACTIONS, key=ratios.get)
    wins = sum(r[best]["cpu_ms"] < r["base"]["cpu_ms"] for r in rows)
    if ratios[best] >= .97 or wins < (rounds*3+3)//4:
        best = "base"
    return dict(record, status="ok", rounds=rows, ratios=ratios, winner=best,
                random_action=rng.choice(ACTIONS))


def records(root):
    for name in sorted(root.glob("batch-*.json")):
        yield from json.loads(name.read_text())


def next_family(history, seed, i):
    # Keep half the expanded corpus balanced. Focus the rest on missed gains.
    if i < 1000 or random.Random(seed+i).random() < .5:
        return None
    losses = collections.defaultdict(list)
    for r in history[-1000:]:
        if r["split"] == "train" and r["status"] == "ok":
            losses[r["family"]].append(1-r["ratios"][r["winner"]])
    if not losses:
        return None
    return random.Random(seed+i).choices(sorted(losses),
        weights=[.02+statistics.mean(losses[k]) for k in sorted(losses)])[0]


def collect(args, prepare=None, qualify=None):
    root = args.state.resolve()
    root.mkdir(parents=True, exist_ok=True)
    lock = (root / "lab.lock").open("a")
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    start = time.monotonic()
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    manifest = dict(seed=args.seed, rounds=args.rounds, schema=1, model=args.model,
                    binaries={p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                              for p in [args.build/"ruby-core", args.build/"ruby-steady",
                                        Path(__file__), Path(__file__).with_name("cases.py")]})
    if prepare:
        manifest.update(schema=3, workers=args.workers, actions=list(ADMISSION))
        for name in ("campaign.py", "train.py"):
            manifest["binaries"][name] = hashlib.sha256(Path(__file__).with_name(name).read_bytes()).hexdigest()
    meta = root / "manifest.json"
    if meta.exists() and json.loads(meta.read_text()) != manifest:
        raise SystemExit("incompatible binaries, data generator or seed: choose a new state directory")
    if not meta.exists():
        save(meta, manifest)
    history = []
    for name in reversed(sorted(root.glob("batch-*.json"))):
        batch = json.loads(name.read_text())
        if history and batch[-1]["index"]+1 != history[0]["index"]:
            raise ValueError("non-contiguous replay")
        history = batch + history
        if len(history)>=1000:
            break
    i = history[-1]["index"]+1 if history else 0
    # A stop file lets the owner pause after an atomic batch without
    # tearing down the launcher's temporary build under a running worker.
    stop_file = root/"STOP"
    print(f"resume={i} goal={args.goal}", flush=True)
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        while i < args.goal and not STOP and not stop_file.exists() and time.monotonic()-start < args.seconds:
            before = time.monotonic()
            batch = []
            if prepare:
                pending = prepare(args, history, i, min(i+20,args.goal), root)
                affinity = os.sched_getaffinity(0)
                os.sched_setaffinity(0, {min(affinity)})
            while len(batch) < 20 and i < args.goal and not STOP:
                if time.monotonic()-before >= 180 or time.monotonic()-start >= args.seconds:
                    break
                family = next_family(history, args.seed, i)
                try:
                    if qualify:
                        row = qualify(args.build, Path(tmp)/"sample.rb", pending[len(batch)], args.rounds)
                    else:
                        row = duel(args.build, Path(tmp)/"sample.rb", i, args.seed, args.rounds,
                                   family, args.model)
                except (subprocess.TimeoutExpired, RuntimeError, ValueError, KeyError) as exc:
                    if STOP:
                        break
                    save(root/"failure.json", dict(index=i, reason=str(exc), family=family,
                                                 source=program(i,args.seed,family,admission=bool(prepare))[2]))
                    if batch:
                        save(root/f"batch-{i-len(batch):07}.json",batch)
                    raise
                batch.append(row)
                i += 1
            if prepare:
                os.sched_setaffinity(0, affinity)
            if batch:
                save(root/f"batch-{i-len(batch):07}.json", batch)
                history = (history+batch)[-1000:]
                counts = collections.Counter(r.get("winner",r["status"]) for r in history)
                print(f"checkpoint={i} elapsed={time.monotonic()-start:.1f} last1000={dict(counts)}",
                      flush=True)
    return i


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--state", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--goal", type=int, default=1000)
    parser.add_argument("--seed", type=int, default=4701)
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--seconds", type=int, default=12000)
    parser.add_argument("--model", action="store_true")
    args = parser.parse_args()
    if not (0 < args.seconds <= 12600 and args.goal > 0 and args.rounds >= 2):
        parser.error("invalid limits")
    collect(args)
