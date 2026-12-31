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
from cases import lifetime
from lab import ADMISSION as ACTIONS, graph, measure, program, run


class UnstableSite(Exception):
    pass


def sample(build, path, record, plan, prefix=lab.PREFIX):
    active = [(node["key"], action) for node, action in zip(record["nodes"], plan)
              if action != "base"]
    target, mode = active[0] if active else (None, "base")
    if len(active) == 2:
        target = (target, *active[1])
    metrics, _ = measure(build, path, record["checksum"], record["count"], prefix+mode, target)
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
    split, family, source = program(i, seed, family, admission=True)
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        path = Path(tmp)/"sample.rb"
        path.write_text(source)
        checksum = int(run([build/"ruby-core", path]).stdout)
        count = 8 if lifetime(i) == "reused" else 1
        plain, _ = measure(build, path, checksum, count, "idle")
        traced, text = measure(build, path, checksum, count, lab.PREFIX+"trace")
        if traced["vm_steps"] != plain["vm_steps"]:
            raise ValueError("trace step mismatch")
        nodes, edges = graph(text)
        record = dict(index=i, seed=seed, split=split, family=family, source=source,
                      checksum=checksum, count=count, nodes=nodes, edges=edges,
                      idle=plain, trace=traced, cpu=cpu, lifetime=lifetime(i))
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
                                                   source=program(i,seed,family,admission=True)[2]))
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
    plans = list(itertools.product(ACTIONS, repeat=n))
    # Paired ablation: apply the same span rule without wake-on-reuse.
    fixed = tuple("defer" if 0<node["x"][8]<=80 else "base" for node in record["nodes"])
    compare = lab.ADAPTIVE and fixed != base
    fixed_samples = []
    samples = []
    for k in range(rounds):
        if k % 2 == 0:
            rng.shuffle(plans)
        else:
            plans.reverse()
        try:
            if compare and k%2==0:
                fixed_samples.append(sample(build,path,record,fixed,"admit-"))
            samples.append({p:sample(build,path,record,p) for p in plans})
            if compare and k%2==1:
                fixed_samples.append(sample(build,path,record,fixed,"admit-"))
        except UnstableSite:
            return dict(record, status="unstable_site")
    # Freeze the proposal on the first half. Never search for a substitute
    # if the independent confirmation half rejects it.
    first, second = samples[:rounds//2], samples[rounds//2:]
    def costs(block):
        return {p:statistics.median(row[p]["cpu_ms"]/row[base]["cpu_ms"] for row in block)
                for p in plans}
    discovery, confirmation = costs(first), costs(second)
    if lab.ADAPTIVE:
        fixed_cost = [a["cpu_ms"]/b[base]["cpu_ms"] for a,b in zip(fixed_samples,samples)]
        record["fixed_rule"] = [statistics.median(block) if block else 1.0
                                for block in (fixed_cost[:rounds//2], fixed_cost[rounds//2:])]
        record["fixed_samples"] = fixed_samples
    def propose(options):
        return min(options,key=lambda p:(discovery[p],p.count(ACTIONS[2]),p.count(ACTIONS[1])))
    def confirmed(best):
        for block, ratios in ((first,discovery),(second,confirmation)):
            wins = sum(row[best]["cpu_ms"] < row[base]["cpu_ms"] for row in block)
            if ratios[best] >= .97 or wins*4 < len(block)*3:
                return base
        return best
    isolated = [single(target,a) for a in ACTIONS]
    proposal = propose(plans)
    return dict(record, status="ok", target=target, winner=confirmed(propose(isolated))[target],
                ratios={p[target]:confirmation[p] for p in isolated}, random_action=rng.choice(ACTIONS),
                proposal=proposal, joint_winner=confirmed(proposal),
                discovery={",".join(p):r for p,r in discovery.items()},
                joint_ratios={",".join(p):r for p,r in confirmation.items()},
                rounds=[{",".join(p):m for p,m in row.items()} for row in samples])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--state", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--goal", type=int, default=1000)
    parser.add_argument("--workers", type=int, choices=range(1,5), default=4)
    parser.add_argument("--seed", type=int, default=4701)
    parser.add_argument("--rounds", type=int, default=8)
    parser.add_argument("--seconds", type=int, default=12000)
    parser.set_defaults(model=False)
    args = parser.parse_args()
    if not (0 < args.seconds <= 12600 and args.goal > 0 and args.rounds >= 8 and args.rounds % 4 == 0):
        parser.error("invalid limits")
    lab.collect(args, prepare, qualify)
