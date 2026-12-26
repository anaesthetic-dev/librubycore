#!/usr/bin/env python3
"""Measure Linux interpreter costs with JIT hooks absent, idle and counting."""
import argparse
from pathlib import Path
from statistics import median

from jit_common import core_sample, order, startup
from benchmark_contract import (binary, digest, load_manifest,
                                require, source_identity, write_json)


def sample(program, mode, entry, count, memory=False):
    result, stderr, peak = core_sample(program, mode, entry, count, memory=memory)
    if mode == "counting":
        lines = stderr.decode().splitlines()
        require(lines and lines[-1].startswith("jit_profile "), "missing profile")
        stats = dict(field.split("=") for field in lines[-1].split()[1:])
        require(stats["enabled"] == "1" and stats["dropped"] == "0" and
                int(stats["hot"]) == len(lines) - 1 > 0, "incomplete profile")
        result["profile"] = {key: int(value) for key, value in stats.items()}
        result["sites"] = lines[:-1]
    else:
        require(not stderr, f"unexpected output: {stderr[:200]!r}")
    return result if not memory else peak


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, required=True, help="build directory, RB_ENABLE_JIT=OFF")
    parser.add_argument("--candidate", type=Path, required=True, help="build directory, RB_ENABLE_JIT=ON")
    parser.add_argument("--rounds", type=int, default=6)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    require(args.rounds > 0 and not args.out.exists(), "check rounds and output path")
    programs = {key: {name: binary(root / name) for name in ("ruby-core", "ruby-steady")}
                for key, root in (("reference", args.reference), ("idle", args.candidate),
                                  ("counting", args.candidate))}
    report = {"sha256": {key: {name: digest(path) for name, path in group.items()}
                         for key, group in programs.items()}, "startup": startup(programs), "workloads": {}}
    manifest = load_manifest()
    for name in manifest["primary"]:
        entry = manifest["workloads"][name]
        count = 4 if name in ("numeric_while", "calls") else 2
        rows = []
        for i in range(args.rounds):
            row = {key: sample(programs[key]["ruby-steady"], key, entry, count)
                   for key in order(list(programs), i)}
            require(row["idle"]["vm_steps"] == row["counting"]["vm_steps"], "instruction count changed")
            rows.append(row)
        peaks = {key: [] for key in programs}
        for i in range(3):
            for key in order(list(programs), i):
                peaks[key].append(sample(programs[key]["ruby-steady"], key, entry, count, True))
        times = {key: median(row[key]["cpu_ms"] / count for row in rows) for key in programs}
        report["workloads"][name] = dict(source=source_identity(entry), rounds=rows,
                                          sampled_private_kib=peaks, median_cpu_ms=times)
        print(name, times, peaks, flush=True)
    write_json(report, args.out)


if __name__ == "__main__":
    main()
