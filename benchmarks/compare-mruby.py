#!/usr/bin/env python3
"""Compare Ruby Core steady-state execution against an installed mruby binary."""

import argparse
import json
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


def calibrate(build_cmd, want, warmups, clock, cpu, target_ms):
    pilot = sample_steady(build_cmd(1), want, 1, warmups, clock, cpu)
    per_iter = max(pilot["wall_ms"], 1e-3)
    return max(1, math.ceil(target_ms / per_iter)), pilot


def summarize(values):
    return [statistics.median(values), min(values), max(values)]


def main():
    manifest = load_manifest()
    steady_names = [name for name, entry in manifest["workloads"].items() if entry["marker"]]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--steady", type=Path, required=True, help="path to uninstrumented ruby-steady")
    parser.add_argument("--mruby", default="mruby", help="mruby executable name or path")
    parser.add_argument("--workloads", nargs="+", choices=steady_names, default=steady_names)
    parser.add_argument("--pairs", type=int, default=4, help="balanced pairs per workload (multiple of 4)")
    parser.add_argument("--target-ms", type=float, default=1500.0, help="target steady batch wall time per arm")
    parser.add_argument("--runner-cpu", type=int, default=0)
    parser.add_argument("--child-cpu", type=int, default=1)
    parser.add_argument("--out", type=Path, help="optional JSON output file")
    args = parser.parse_args()

    require(args.pairs >= 4 and args.pairs % 4 == 0, "--pairs must be a positive multiple of 4")
    require(len(args.workloads) == len(set(args.workloads)), "duplicate workload")
    steady_bin = binary(args.steady)
    mruby_resolved = shutil.which(args.mruby) or args.mruby
    mruby_bin = binary(Path(mruby_resolved))
    mruby_version = subprocess.check_output([mruby_bin, "--version"], text=True).strip()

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
        "kind": "mruby_comparison",
        "system": system,
        "machine": platform.machine(),
        "kernel": platform.release(),
        "pairs": args.pairs,
        "target_ms": args.target_ms,
        "ruby_core_steady_sha256": digest(steady_bin),
        "mruby_path": str(mruby_bin),
        "mruby_version": mruby_version,
        "driver_sha256": digest(MRUBY_DRIVER),
        "manifest_sha256": digest(BENCH / "workloads.json"),
        "workloads": {},
    }

    print(f"Ruby Core vs {mruby_version} ({args.pairs} balanced pairs, target {args.target_ms:.0f} ms/batch)")
    print(f"{'Workload':14s} {'Core wall ms [min-max]':>26s} {'mruby wall ms [min-max]':>26s} {'Core/mruby':>10s} {'Core CPU ms':>12s} {'Max w/c':>8s}")

    for name in args.workloads:
        entry = manifest["workloads"][name]
        identity = source_identity(entry)
        source = BENCH / identity["source"]
        marker, want, warmups = identity["marker"], identity["checksum"], manifest["warmups"]

        def core_cmd(n):
            return [steady_bin, source, marker, str(want), str(n)]

        def mruby_cmd(n):
            return [mruby_bin, MRUBY_DRIVER, source, marker, str(want), str(n)]

        core_n, _ = calibrate(core_cmd, want, warmups, core_clock, child_cpu, args.target_ms)
        mruby_n, _ = calibrate(mruby_cmd, want, warmups, "reference-wall", child_cpu, args.target_ms)

        core_wall, core_cpu, mruby_wall = [], [], []
        max_wc = 0.0
        raw_pairs = []
        for idx in range(args.pairs):
            order = PAIR_ORDER[idx % len(PAIR_ORDER)]
            pair = {}
            for arm in order:
                if arm == "A":
                    rec = sample_steady(core_cmd(core_n), want, core_n, warmups, core_clock, child_cpu)
                    pair["core"] = rec
                else:
                    rec = sample_steady(mruby_cmd(mruby_n), want, mruby_n, warmups, "reference-wall", child_cpu)
                    pair["mruby"] = rec
            cw = pair["core"]["wall_ms"] / core_n
            cc = pair["core"]["cpu_ms"] / core_n
            mw = pair["mruby"]["wall_ms"] / mruby_n
            wc_core = pair["core"]["wall_ms"] / pair["core"]["cpu_ms"] if pair["core"]["cpu_ms"] > 0 else 0.0
            wc_mruby = (pair["mruby"]["proc_wall_ms"] / pair["mruby"]["proc_cpu_ms"]
                        if pair["mruby"].get("proc_cpu_ms") else 0.0)
            max_wc = max(max_wc, wc_core, wc_mruby)
            core_wall.append(cw)
            core_cpu.append(cc)
            mruby_wall.append(mw)
            raw_pairs.append({"order": order, "core": pair["core"], "mruby": pair["mruby"]})

        cw_s = summarize(core_wall)
        cc_s = summarize(core_cpu)
        mw_s = summarize(mruby_wall)
        ratio = cw_s[0] / mw_s[0]
        report["workloads"][name] = {
            "input": identity,
            "core_iterations": core_n,
            "mruby_iterations": mruby_n,
            "core_wall_ms": cw_s,
            "core_cpu_ms": cc_s,
            "mruby_wall_ms": mw_s,
            "core_over_mruby_wall": ratio,
            "max_wall_over_cpu": max_wc,
            "pairs": raw_pairs,
        }
        print(f"{name:14s} {cw_s[0]:7.2f} [{cw_s[1]:6.2f}-{cw_s[2]:6.2f}] "
              f"{mw_s[0]:7.2f} [{mw_s[1]:6.2f}-{mw_s[2]:6.2f}] "
              f"{ratio:9.2f}x {cc_s[0]:12.2f} {max_wc:8.2f}", flush=True)

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        write_json(report, args.out)


if __name__ == "__main__":
    main()
