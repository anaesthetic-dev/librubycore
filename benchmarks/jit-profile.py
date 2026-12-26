#!/usr/bin/env python3
"""Measure Linux interpreter costs with JIT hooks absent, idle and counting."""
import argparse
import os
from pathlib import Path
import resource
from statistics import median
import subprocess
import time

from benchmark_contract import (BENCH, binary, digest, load_manifest, parse_steady,
                                require, source_identity, write_json)


def order(keys, index):
    offset = index // 2 % len(keys)
    rotated = keys[offset:] + keys[:offset]
    return rotated[::-1] if index % 2 else rotated


def environment(mode):
    env = os.environ.copy()
    env.pop("RB_JIT_PROFILE", None)
    if mode == "counting":
        env["RB_JIT_PROFILE"] = "1"
    return env


def startup(programs):
    rows = []
    for i in range(32):
        row = {}
        for key in order(["reference", "idle"], i):
            command = [programs[key]["ruby-core"], "--stats"]
            env = environment(key)
            before = resource.getrusage(resource.RUSAGE_CHILDREN)
            start = time.monotonic_ns()
            proc = subprocess.run(command, capture_output=True, env=env, check=True, timeout=10)
            wall = time.monotonic_ns() - start
            after = resource.getrusage(resource.RUSAGE_CHILDREN)
            cpu = after.ru_utime - before.ru_utime + after.ru_stime - before.ru_stime
            name, value = proc.stdout.strip().split(b"=")
            require(not proc.stderr and name == b"boot_requested_bytes", "invalid startup output")
            row[key] = dict(wall_us=wall / 1000, cpu_us=cpu * 1e6, boot_bytes=int(value))
        rows.append(row)
    return rows


def private_peak(child, program):
    # Sample in a separate process run. Reading smaps can perturb a timing window.
    proc = Path(f"/proc/{child.pid}")
    deadline = time.monotonic() + 120
    peak = 0
    while child.poll() is None:
        require(time.monotonic() < deadline, "private memory run timed out")
        try:
            if not (proc / "exe").samefile(program):
                time.sleep(0.005)
                continue
            lines = (proc / "smaps_rollup").read_text().splitlines()
        except (FileNotFoundError, ProcessLookupError):
            break
        if not lines:
            break
        kib = sum(int(line.split()[1]) for line in lines
                  if line.startswith(("Private_Clean:", "Private_Dirty:")))
        peak = max(peak, kib)
        time.sleep(0.005)
    require(peak > 0, "missing private resident sample")
    return peak


def sample(program, mode, entry, count, memory=False):
    args = [program, BENCH / entry["source"], entry["marker"], str(entry["checksum"]), str(count)]
    with subprocess.Popen(args, env=environment(mode), stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            peak = private_peak(child, program) if memory else None
            stdout, stderr = child.communicate(timeout=120)
        except BaseException:
            child.kill()
            raise
    require(child.returncode == 0, f"{mode} failed: {stderr[:200]!r}")
    result = parse_steady(stdout, entry["checksum"], count, 2, "linux-thread")
    require(result["cpu_ms"] > 0, "invalid CPU window")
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
