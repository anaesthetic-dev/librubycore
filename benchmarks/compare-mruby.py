#!/usr/bin/env python3
"""Compare Ruby Core steady-state execution against mruby and optionally CRuby."""

import argparse
import math
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

from benchmark_contract import (
    BENCH, SCHEMA, binary, digest, load_manifest, parse_steady, require, source_identity, write_json,
)

MRUBY_DRIVER = BENCH / "steady-reference-mruby.rb"
CRUBY_DRIVER = BENCH / "steady-reference.rb"
TRIPLE_ORDER = ("ABC", "CBA", "BCA", "ACB", "CAB", "BAC")
PAIR_ORDER = ("AB", "BA", "BA", "AB")


def run_child(command, cpu):
    with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
        start = time.monotonic_ns()
        preexec = (lambda: os.sched_setaffinity(0, {cpu})) if cpu is not None else None
        with subprocess.Popen(command, stdout=stdout, stderr=stderr, preexec_fn=preexec) as child:
            if hasattr(os, "wait4"):
                _, status, usage = os.wait4(child.pid, 0)
                child.returncode = os.waitstatus_to_exitcode(status)
                proc_cpu_ms = 1000.0 * (usage.ru_utime + usage.ru_stime)
            else:
                child.wait()
                proc_cpu_ms = None
            proc_wall_ms = (time.monotonic_ns() - start) / 1e6
        stdout.seek(0)
        stderr.seek(0)
        out, err = stdout.read(), stderr.read()
    require(child.returncode == 0 and not err,
            f"{Path(command[0]).name}: exit={child.returncode}, stderr={err[:240]!r}")
    return out, proc_wall_ms, proc_cpu_ms


def sample_steady(command, want, iterations, warmups, clock, cpu):
    stdout, proc_wall_ms, proc_cpu_ms = run_child(command, cpu)
    rec = parse_steady(stdout, want, iterations, warmups, clock)
    rec["proc_wall_ms"] = proc_wall_ms
    if proc_cpu_ms is not None:
        rec["proc_cpu_ms"] = proc_cpu_ms
    return rec


def summarize(values):
    return [statistics.median(values), min(values), max(values)]


def compare_workload(identity, engines, orders, rounds, target_ms, warmups, cpu, core_clock):
    source = BENCH / identity["source"]
    marker, want = identity["marker"], identity["checksum"]
    arms = dict(zip("ABC", engines))

    def measure(engine, count):
        command = [*engines[engine], source, marker, str(want), str(count)]
        clock = core_clock if engine == "core" else "reference-wall"
        return sample_steady(command, want, count, warmups, clock, cpu)

    pilots = {engine: measure(engine, 1) for engine in engines}
    counts = {engine: max(1, math.ceil(target_ms / max(row["wall_ms"], 1e-3)))
              for engine, row in pilots.items()}
    samples = []
    max_wc = 0.0
    for index in range(rounds):
        order = orders[index % len(orders)]
        sample = {"order": order}
        for arm in order:
            engine = arms[arm]
            row = measure(engine, counts[engine])
            sample[engine] = row
            if engine == "core":
                require(row["cpu_ms"] > 0, "Core CPU clock did not advance")
                max_wc = max(max_wc, row["wall_ms"] / row["cpu_ms"])
            elif row.get("proc_cpu_ms"):
                max_wc = max(max_wc, row["proc_wall_ms"] / row["proc_cpu_ms"])
        samples.append(sample)

    result = {"input": identity, "max_wall_over_cpu": max_wc, "pilots": pilots,
              "pairs" if len(engines) == 2 else "rounds": samples}
    for engine, count in counts.items():
        result[engine + "_iterations"] = count
        result[engine + "_wall_ms"] = summarize([r[engine]["wall_ms"] / count for r in samples])
        if engine != "core":
            result[f"core_over_{engine}_wall"] = result["core_wall_ms"][0] / result[engine + "_wall_ms"][0]
    result["core_cpu_ms"] = summarize([r["core"]["cpu_ms"] / counts["core"] for r in samples])
    return result


def main():
    manifest = load_manifest()
    steady_names = [name for name, entry in manifest["workloads"].items() if entry["marker"]]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--steady", type=Path, required=True, help="path to uninstrumented ruby-steady")
    parser.add_argument("--mruby", default="mruby", help="mruby executable name or path")
    parser.add_argument("--cruby", help="also include this CRuby executable with JIT disabled")
    parser.add_argument("--workloads", nargs="+", choices=steady_names, default=steady_names)
    parser.add_argument("--pairs", "--rounds", dest="rounds", type=int,
                        help="multiple of four pairs or six three-engine rounds")
    parser.add_argument("--target-ms", type=float, default=1500.0, help="target steady batch wall time per arm")
    parser.add_argument("--runner-cpu", type=int, default=0)
    parser.add_argument("--child-cpu", type=int, default=1)
    parser.add_argument("--out", type=Path, help="optional JSON output file")
    args = parser.parse_args()

    orders = TRIPLE_ORDER if args.cruby else PAIR_ORDER
    rounds = len(orders) if args.rounds is None else args.rounds
    require(rounds > 0 and rounds % len(orders) == 0, f"use a positive multiple of {len(orders)} rounds")
    require(math.isfinite(args.target_ms) and args.target_ms > 0, "choose a positive batch duration")
    require(len(args.workloads) == len(set(args.workloads)), "duplicate workload")
    steady_bin = binary(args.steady)
    mruby_resolved = shutil.which(args.mruby) or args.mruby
    mruby_bin = binary(Path(mruby_resolved))
    mruby_version = subprocess.check_output([mruby_bin, "--version"], text=True).strip()

    engines = {"core": [steady_bin], "mruby": [mruby_bin, MRUBY_DRIVER]}
    if args.cruby:
        cruby_bin = binary(Path(shutil.which(args.cruby) or args.cruby))
        flags = ["--disable-yjit", "--disable-gems"]
        cruby_version = subprocess.check_output(
            [cruby_bin, *flags, "-e", 'abort unless RUBY_ENGINE == "ruby"; puts RUBY_DESCRIPTION'],
            text=True).strip()
        engines["cruby"] = [cruby_bin, *flags, CRUBY_DRIVER]

    system = platform.system()
    core_clock = "linux-thread" if system == "Linux" else "windows-thread"
    child_cpu = None
    if system == "Linux":
        allowed = sorted(os.sched_getaffinity(0))
        require(args.runner_cpu != args.child_cpu and {args.runner_cpu, args.child_cpu} <= set(allowed),
                f"runner and child require distinct permitted CPUs ({allowed})")
        os.sched_setaffinity(0, {args.runner_cpu})
        child_cpu = args.child_cpu

    report = {
        "schema": SCHEMA,
        "kind": "interpreter_comparison" if args.cruby else "mruby_comparison",
        "system": system,
        "machine": platform.machine(),
        "kernel": platform.release(),
        "rounds" if args.cruby else "pairs": rounds,
        "arms": dict(zip("ABC", engines)),
        "runner_cpu": args.runner_cpu if child_cpu is not None else None,
        "child_cpu": child_cpu,
        "target_ms": args.target_ms,
        "ruby_core_steady_sha256": digest(steady_bin),
        "mruby_path": str(mruby_bin),
        "mruby_version": mruby_version,
        "mruby_sha256": digest(mruby_bin),
        "driver_sha256": digest(MRUBY_DRIVER),
        "manifest_sha256": digest(BENCH / "workloads.json"),
        "workloads": {},
    }

    if args.cruby:
        report.update(cruby_path=str(cruby_bin), cruby_version=cruby_version, cruby_flags=flags,
                      cruby_sha256=digest(cruby_bin), cruby_driver_sha256=digest(CRUBY_DRIVER))

    print(f"Ruby Core vs {mruby_version}" + (f" vs {cruby_version}" if args.cruby else ""))
    print(f"{rounds} balanced rounds, target {args.target_ms:.0f} ms per batch. Wall ms per invocation [min-max].")
    for name in args.workloads:
        identity = source_identity(manifest["workloads"][name])
        row = compare_workload(identity, engines, orders, rounds, args.target_ms, manifest["warmups"],
                               child_cpu, core_clock)
        report["workloads"][name] = row
        cells = []
        for engine in engines:
            mid, low, high = row[engine + "_wall_ms"]
            cells.append(f"{engine} {mid:.2f} [{low:.2f}-{high:.2f}]")
            if engine != "core":
                cells.append(f"Core/{engine} {row[f'core_over_{engine}_wall']:.3f}x")
        print(f"{name:14s} {'  '.join(cells)}  Core CPU {row['core_cpu_ms'][0]:.2f} ms  "
              f"Max wall/CPU {row['max_wall_over_cpu']:.2f}", flush=True)

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        write_json(report, args.out)


if __name__ == "__main__":
    main()
