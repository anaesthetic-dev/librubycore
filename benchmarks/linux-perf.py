#!/usr/bin/env python3
"""Run checksum-checked Ruby Core benchmarks on Linux, one process at a time."""

import argparse
from collections import Counter, defaultdict
import csv
from functools import lru_cache
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import statistics
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
WORKLOADS = {
    "numeric": ("lua_compare/numeric.rb", 245382, "checksum = 0"),
    "numeric_while": ("lua_compare/numeric_while.rb", 245382, "checksum = 0"),
    "calls": ("lua_compare/calls.rb", 269037, "checksum = 0"),
    "records": ("lua_compare/records.rb", 165370, "checksum = 0"),
    "ivars": ("ivars.rb", 450314970, "records = []"),
    "wide": ("bytecode/wide.rb", 935003, "wide_sum("),
    "leaves": ("leaves.rb", 9701606, "checksum = 0"),
    "pipeline": ("long/pipeline.rb", 261690, None),
    "sort": ("long/sort.rb", 425495, None),
}
CLI = ("numeric", "numeric_while", "calls", "records", "pipeline", "sort")
STEADY = tuple(name for name, (_, _, marker) in WORKLOADS.items() if marker)
METRICS = ("cpu_ms", "wall_ms", "user_ms", "sys_ms", "ru_nivcsw", "ru_minflt", "ru_majflt")
STEADY_FIELDS = ("compile_ms", "setup_ms", "vm_steps", "collections", "gc_units")
PAIR_ORDER = ("AB", "BA", "BA", "AB")
SIGPROF_INTERVALS = (10973, 17011)


def run_child(command, cpu, env=None):
    with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
        start = time.monotonic_ns()
        with subprocess.Popen(command, stdout=stdout, stderr=stderr, env=env,
                              preexec_fn=lambda: os.sched_setaffinity(0, {cpu})) as child:
            _, status, usage = os.wait4(child.pid, 0)
            wall_ms = (time.monotonic_ns() - start) / 1e6
            child.returncode = os.waitstatus_to_exitcode(status)
        stdout.seek(0)
        stderr.seek(0)
        output, error = stdout.read(), stderr.read()
    if child.returncode or error:
        raise RuntimeError(f"{command}: exit={child.returncode}, stderr={error!r}")
    return output.decode(), {
        "wall_ms": wall_ms,
        "cpu_ms": 1000 * (usage.ru_utime + usage.ru_stime),
        "user_ms": 1000 * usage.ru_utime,
        "sys_ms": 1000 * usage.ru_stime,
        **{key: getattr(usage, key) for key in METRICS if key.startswith("ru_")},
    }


def sample(binary, mode, name, iterations, cpu, env=None):
    source, checksum, marker = WORKLOADS[name]
    command = [binary, ROOT / "benchmarks" / source]
    if mode == "cli":
        output, timing = run_child(command, cpu, env)
        if output != f"{checksum}\n":
            raise RuntimeError(f"{name}: expected {checksum}, got {output!r}")
        return timing, output
    output, _ = run_child([*command, marker, str(checksum), str(iterations)], cpu, env)
    lines = output.splitlines()
    if mode == "steady" and len(lines) != 1:
        raise RuntimeError(f"{name}: expected one timing line")
    values = dict(field.split("=", 1) for field in
                  next(line for line in lines if line.startswith("checksum=")).split())
    if (int(values["checksum"]), int(values["iterations"]), int(values["warmups"])) != (
        checksum, iterations, 2
    ):
        raise RuntimeError(f"{name}: invalid timing record {values}")
    return {key: float(values[key]) for key in (*METRICS, *STEADY_FIELDS)}, output


def paired_run(out, mode, workloads, binaries, cpu, threshold_file):
    with (out / f"{mode}-samples.csv").open("x") as raw, (
        out / f"{mode}-batches.csv"
    ).open("x") as batches:
        fields = ["workload", "round", "attempt", "order", "arm", "iterations"]
        timings = [*METRICS, *STEADY_FIELDS, "wall_over_cpu"]
        raw_writer = csv.DictWriter(raw, [*fields, "invocation", *timings])
        batch_writer = csv.DictWriter(batches, [*fields, "status", *timings])
        raw_writer.writeheader()
        batch_writer.writeheader()
        results = {}
        for name in workloads:
            def measure(arm, iterations, attempt, order, round_number):
                meta = dict(workload=name, round=round_number, attempt=attempt, order=order,
                            arm=arm, iterations=iterations)
                measurements = []
                for invocation in range(1, (iterations if mode == "cli" else 1) + 1):
                    row, _ = sample(binaries[arm], mode, name, iterations, cpu)
                    raw_writer.writerow({**meta, "invocation": invocation, **row,
                                         "wall_over_cpu": row["wall_ms"] / row["cpu_ms"]})
                    measurements.append(row)
                raw.flush()
                totals = {key: sum(item[key] for item in measurements) for key in measurements[0]}
                return {**meta, **totals, "wall_over_cpu": totals["wall_ms"] / totals["cpu_ms"]}

            # Run the actual workload on both arms to warm the core and calibrate.
            one = {arm: measure(arm, 1, 0, "calibration", 0) for arm in "AB"}
            for row in one.values():
                batch_writer.writerow({**row, "status": "calibration"})
            iterations = max(1, math.ceil(2000 / min(row["cpu_ms"] for row in one.values())))
            pairs = []
            round_number = 1
            print(f"{mode} {name}: pilot CPU {one['A']['cpu_ms']:.0f} ms, batch {iterations}", flush=True)
            for attempt in range(1, 17):
                order = PAIR_ORDER[len(pairs) % len(PAIR_ORDER)]
                rows = {arm: measure(arm, iterations, attempt, order, round_number) for arm in order}
                fastest = min(row["cpu_ms"] for row in rows.values())
                status = "valid"
                if fastest < 1500:
                    status = "recalibrate"
                elif any(row["wall_over_cpu"] > 1.15 for row in rows.values()):
                    status = "contended"
                for row in rows.values():
                    batch_writer.writerow({**row, "status": status})
                batches.flush()
                if status == "recalibrate":
                    iterations = math.ceil(iterations * 2000 / fastest)
                    round_number += 1
                    pairs.clear()
                elif status == "valid":
                    pairs.append(rows)
                if len(pairs) == 8:
                    break

            result = {"valid_pairs": len(pairs), "attempts": attempt, "iterations": iterations,
                      "status": "inconclusive"}
            if pairs:
                for metric in ("cpu_ms", "wall_ms"):
                    arm_values = {arm: [pair[arm][metric] / iterations for pair in pairs] for arm in "AB"}
                    for arm, values in arm_values.items():
                        result[f"{metric}_{arm}"] = [statistics.median(values), min(values), max(values)]
                    shifts = [100 * (b / a - 1) for a, b in zip(arm_values["A"], arm_values["B"])]
                    median = statistics.median(shifts)
                    mad = statistics.median(abs(shift - median) for shift in shifts)
                    result[f"{metric}_paired"] = {"median_pct": median, "mad_pct": mad, "deltas_pct": shifts,
                                                  "pairs_favoring_B": sum(shift < 0 for shift in shifts)}
                if len(pairs) == 8:
                    cpu_result = result["cpu_ms_paired"]
                    if threshold_file:
                        baseline = threshold_file[name]
                        if baseline["status"] == "baseline":
                            threshold = max(1, 2 * baseline["cpu_ms_paired"]["mad_pct"] / math.sqrt(8))
                            result["threshold_pct"] = threshold
                            result["status"] = "meets_first_window" if (
                                cpu_result["median_pct"] < -threshold and cpu_result["pairs_favoring_B"] >= 7
                            ) else "no_confirmed_gain"
                    elif abs(cpu_result["median_pct"]) <= 1:
                        result["status"] = "baseline"
                    else:
                        result["status"] = "repeat_baseline"
            results[name] = result
            (out / f"{mode}-summary.json").write_text(json.dumps(results, indent=2) + "\n")
            print(f"{mode} {name}: {result['status']} ({len(pairs)}/8 valid after {attempt} attempts)", flush=True)


@lru_cache(maxsize=None)
def load_segments(readelf, module):
    headers = subprocess.check_output([readelf, "-lW", module], text=True)
    return [tuple(int(value, 16) for value in (fields[1], fields[2], fields[4]))
            for line in headers.splitlines() if (fields := line.split()) and fields[0] == "LOAD"]


def symbolize(output, readelf, addr2line):
    mappings = []
    pcs = [int(line[4:], 16) for line in output.splitlines() if line.startswith("rip=")]
    page = os.sysconf("SC_PAGE_SIZE")
    for line in output.split("maps_begin\n", 1)[1].split("maps_end\n", 1)[0].splitlines():
        fields = line.split(maxsplit=5)
        if "x" in fields[1]:
            start, end = (int(value, 16) for value in fields[0].split("-"))
            mappings.append((start, end, int(fields[2], 16), fields[5] if len(fields) == 6 else "[unknown]"))

    grouped = defaultdict(Counter)
    for pc in pcs:
        for start, end, offset, module in mappings:
            if start <= pc < end:
                if module.startswith("/") and Path(module).is_file():
                    file_offset = offset + pc - start
                    for segment_offset, vaddr, size in load_segments(readelf, module):
                        if segment_offset <= file_offset < segment_offset + size:
                            grouped[module][vaddr + file_offset - segment_offset] += 1
                            break
                    else:
                        grouped["[unmapped]"][pc] += 1
                else:
                    grouped[module][pc] += 1
                break
        else:
            grouped["[unmapped]"][pc] += 1

    locations = Counter()
    for module, address_counts in grouped.items():
        if not module.startswith("/"):
            locations[(module, "??", "??:0")] += address_counts.total()
            continue
        symbols = subprocess.check_output([addr2line, "-a", "-f", "-i", "-e", module], text=True,
                                          input="".join(f"{address:x}\n" for address in address_counts))
        for record in symbols.split("\n0x"):
            address, *stack = record.splitlines()
            locations[(Path(module).name, stack[0], " | ".join(
                f"{line} ({function})" for function, line in zip(stack[::2], stack[1::2])
            ))] += address_counts[int(address, 16)]
    return pcs, locations


def profile_run(args, workloads):
    for name in workloads:
        _, counts = sample(args.tools / "ruby-steady-profile", "counts", name, 1, args.child_cpu)
        (args.out / f"{name}-counters.txt").write_text(counts)
        for interval in SIGPROF_INTERVALS:
            env = dict(os.environ, RB_STEADY_SAMPLE_US=str(interval))
            binary = args.tools / "ruby-steady-sample"
            calibration = 1
            while True:
                trial, output = sample(binary, "profile", name, calibration, args.child_cpu, env)
                hits = sum(line.startswith("rip=") for line in output.splitlines())
                if trial["cpu_ms"] >= 500:
                    break
                calibration *= 2
            if not hits:
                raise RuntimeError(f"{name}: SIGPROF did not deliver samples at {interval} us")
            stem = args.out / f"{name}-{interval}"
            stem.with_suffix(".calibration.txt").write_text(output)
            iterations = max(1, min(math.ceil(1200 * calibration / hits),
                                    math.floor(60000 * calibration / trial["cpu_ms"])))
            stats, output = sample(binary, "profile", name, iterations, args.child_cpu, env)
            stem.with_suffix(".raw.txt").write_text(output)
            pcs, locations = symbolize(output, args.readelf, args.addr2line)
            if not pcs or locations.total() != len(pcs):
                raise RuntimeError(f"{name}: all samples must be accounted for")
            with stem.with_suffix(".symbols.csv").open("x") as file:
                writer = csv.writer(file)
                writer.writerow(["module", "leaf", "inline_stack", "samples", "percent"])
                for location, count in locations.most_common():
                    writer.writerow([*location, count, 100 * count / len(pcs)])
            print(f"profile {name} {interval} us: {len(pcs)} samples, {stats['cpu_ms']:.0f} ms CPU"
                  f"{' (below target)' if len(pcs) < 1000 else ''}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("cli", "steady", "profile"))
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--tools", required=True, type=Path)
    parser.add_argument("--cli", type=Path)
    parser.add_argument("--candidate", type=Path, help="candidate executable for the selected timing mode")
    parser.add_argument("--baseline-summary", type=Path, help="accepted A/A JSON for the selected timing mode")
    parser.add_argument("--workloads", nargs="+", choices=WORKLOADS)
    parser.add_argument("--runner-cpu", type=int, default=0)
    parser.add_argument("--child-cpu", type=int, default=1)
    parser.add_argument("--readelf", default="readelf")
    parser.add_argument("--addr2line", default="addr2line")
    args = parser.parse_args()
    allowed = CLI if args.mode == "cli" else STEADY
    workloads = args.workloads or allowed
    if any(name not in allowed for name in workloads) or (args.mode == "cli" and args.cli is None):
        parser.error("choose workloads supported by the mode, and pass --cli for CLI timing")
    if args.mode != "profile" and bool(args.candidate) != bool(args.baseline_summary):
        parser.error("pass --candidate and --baseline-summary together for A/B")
    if args.runner_cpu == args.child_cpu or not {args.runner_cpu, args.child_cpu} <= os.sched_getaffinity(0):
        parser.error("runner and child require different CPUs within the permitted affinity")
    os.sched_setaffinity(0, {args.runner_cpu})
    args.out.mkdir(parents=True, exist_ok=True)
    governor = Path(f"/sys/devices/system/cpu/cpu{args.child_cpu}/cpufreq/scaling_governor")
    baseline = args.cli if args.mode == "cli" else args.tools / "ruby-steady"
    executables = ([args.tools / f"ruby-steady-{kind}" for kind in ("profile", "sample")]
                   if args.mode == "profile" else [baseline] + ([args.candidate] if args.candidate else []))
    inputs = [*executables, *(ROOT / "benchmarks" / WORKLOADS[name][0] for name in workloads)]
    (args.out / f"{args.mode}-metadata.json").write_text(json.dumps({
        "kernel": platform.release(), "runner_cpu": args.runner_cpu, "child_cpu": args.child_cpu,
        "governor": governor.read_text().strip() if governor.is_file() else None,
        "aslr": Path("/proc/sys/kernel/randomize_va_space").read_text().strip(),
        "sha256": {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in inputs},
    }, indent=2) + "\n")
    if args.mode == "profile":
        profile_run(args, workloads)
    else:
        threshold = json.loads(args.baseline_summary.read_text()) if args.baseline_summary else None
        paired_run(args.out, args.mode, workloads, {"A": baseline, "B": args.candidate or baseline},
                   args.child_cpu, threshold)


if __name__ == "__main__":
    main()
