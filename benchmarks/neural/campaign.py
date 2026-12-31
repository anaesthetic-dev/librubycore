"""Parallel factorial screening followed by isolated paired measurements."""
import argparse
from concurrent.futures import ProcessPoolExecutor
import itertools
import multiprocessing
import os
from pathlib import Path
import random
import statistics
import tempfile
import time

import lab
from lab import ACTIONS, graph, measure, program, run


class UnstableSite(Exception):
    pass


def sample(build, path, record, plan):
    active = [(node["key"], action) for node, action in zip(record["nodes"], plan)
              if action != "base"]
    target, mode = active[0] if active else (None, "base")
    if len(active) == 2:
        target = (target, *active[1])
    metrics, _ = measure(build, path, record["checksum"], record["count"], mode, target)
    if metrics["vm_steps"] != record["idle"]["vm_steps"]:
        raise ValueError(f"step mismatch for {plan}")
    if metrics["nn_matched"] != (1 << len(active))-1:
        raise UnstableSite(plan)
    return metrics


def pin(queue):
    os.sched_setaffinity(0, {queue.get()})


def screen(job):
    build, seed, i, family = job
    cpu = min(os.sched_getaffinity(0))
    split, family, source = program(i, seed, family)
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        path = Path(tmp)/"sample.rb"
        path.write_text(source)
        checksum = int(run([build/"ruby-core", path]).stdout)
        warm, _ = measure(build, path, checksum, 2, "idle")
        count = min(60, max(4, round(4/max(warm["cpu_ms"], .01))))
        plain, _ = measure(build, path, checksum, count, "idle")
        traced, text = measure(build, path, checksum, count, "trace")
        if traced["vm_steps"] != plain["vm_steps"]:
            raise ValueError("trace step mismatch")
        nodes, edges = graph(text)
        record = dict(index=i, seed=seed, split=split, family=family, source=source,
                      checksum=checksum, count=count, nodes=nodes, edges=edges,
                      idle=plain, trace=traced, cpu=cpu)
        if not 1 <= len(nodes) <= 2:
            return dict(record, status="ineligible")
        candidates = list(itertools.product(ACTIONS, repeat=len(nodes)))
        random.Random(seed+i).shuffle(candidates)
        try:
            times = {",".join(p): sample(build, path, record, p)["cpu_ms"] for p in candidates}
        except UnstableSite:
            return dict(record, status="unstable_site")
        return dict(record, screen=times)


def prepare(args, history, start, end, root):
    cpus = sorted(os.sched_getaffinity(0))[:args.workers]
    before = time.monotonic()
    jobs = [(args.build, args.seed, i, lab.next_family(history,args.seed,i))
            for i in range(start, end)]
    ctx = multiprocessing.get_context("fork")
    queue = ctx.SimpleQueue()
    for cpu in cpus:
        queue.put(cpu)
    with ProcessPoolExecutor(len(cpus), mp_context=ctx, initializer=pin, initargs=(queue,)) as pool:
        rows = []
        for job, future in zip(jobs, [pool.submit(screen, j) for j in jobs]):
            try:
                rows.append(future.result())
            except Exception as exc:
                _, seed, i, family = job
                lab.save(root/"failure.json", dict(index=i, phase="screen", reason=str(exc),
                                                   source=program(i,seed,family)[2]))
                raise
    queue.close()
    # All discovery workers have exited before the first qualifying measurement.
    elapsed = time.monotonic()-before
    print(f"screen={len(rows)} workers={len(cpus)} seconds={elapsed:.3f}", flush=True)
    return rows


def qualify(build, path, record, rounds):
    if "screen" not in record:
        return record
    path.write_text(record["source"])
    rng = random.Random(record["seed"] + record["index"]*17)
    n = len(record["nodes"])
    target = rng.randrange(n)
    base = ("base",)*n
    def single(k, action):
        return tuple(action if j == k else "base" for j in range(n))
    plans = [single(target, act) for act in ACTIONS]
    if n == 2:
        if record["split"] == "train":
            # Retest the best two-site proposal against both isolated changes.
            pairs = [p for p in itertools.product(ACTIONS[1:], repeat=2)]
            pair = min(pairs, key=lambda p: record["screen"][",".join(p)])
            plans.extend(tuple(action if j == target else pair[j] for j in range(2))
                         for action in ACTIONS)
        else:
            plans = list(itertools.product(ACTIONS, repeat=2))
    samples = []
    for k in range(rounds):
        if k % 2 == 0:
            rng.shuffle(plans)
        else:
            plans.reverse()
        try:
            samples.append({p:sample(build,path,record,p) for p in plans})
        except UnstableSite:
            return dict(record, status="unstable_site")
    ratios = {p:statistics.median(row[p]["cpu_ms"]/row[base]["cpu_ms"] for row in samples)
              for p in plans}
    def winner(options):
        best = min(options,key=ratios.get)
        wins = sum(row[best]["cpu_ms"] < row[base]["cpu_ms"] for row in samples)
        return best if ratios[best] < .97 and wins*4 >= rounds*3 else base
    isolated = [single(target,a) for a in ACTIONS]
    # Teach the marginal cost with the partner held fixed only if the pair
    # reproducibly improves on both single interventions and the baseline.
    best = winner(plans)
    if n == 2 and record["split"] == "train" and "base" not in best:
        singles = [single(k,best[k]) for k in range(2)]
        if all(ratios[best] < .97*ratios[s] and
               4*sum(row[best]["cpu_ms"] < row[s]["cpu_ms"] for row in samples) >= 3*rounds
               for s in singles):
            fixed = [tuple(a if j == target else best[j] for j in range(2)) for a in ACTIONS]
            record["conditional"] = {p[target]:ratios[p]/ratios[fixed[0]] for p in fixed}
    return dict(record, status="ok", target=target, winner=winner(isolated)[target],
                ratios={p[target]:ratios[p] for p in isolated}, random_action=rng.choice(ACTIONS),
                joint_winner=best, joint_ratios={",".join(p):r for p,r in ratios.items()},
                rounds=[{",".join(p):m for p,m in row.items()} for row in samples])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--state", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--goal", type=int, default=1000)
    parser.add_argument("--workers", type=int, choices=range(1,5), default=4)
    parser.add_argument("--seed", type=int, default=4701)
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--seconds", type=int, default=12000)
    parser.set_defaults(model=False)
    args = parser.parse_args()
    if not (0 < args.seconds <= 12600 and args.goal > 0 and args.rounds >= 2):
        parser.error("invalid limits")
    lab.collect(args, prepare, qualify)
