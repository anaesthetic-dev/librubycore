#!/usr/bin/env python3
"""Compare Release builds or Ruby interpreters on the same checked Linux workloads."""

import argparse
import math
import os
from pathlib import Path
import runpy
from statistics import median
import subprocess
import sys

from benchmark_contract import (
    BENCH, digest, load_manifest, parse_steady, read_json, require, source_identity, write_json,
)
from verified_linux import LEGACY, PAIR_ORDER, verify_runner


def workloads(manifest, mode, selection):
    allowed = manifest["linux_cli"] if mode.startswith("cli") else [
        name for name, entry in manifest["workloads"].items() if entry["marker"]]
    names = {"all": allowed, "primary": manifest["primary"]}.get(selection, selection.split())
    require(names and len(names) == len(set(names)) and set(names) <= set(allowed),
            f"choose distinct {mode} workloads from {' '.join(allowed)}")
    return names


def quick(sample, mode, name, entry, binaries, cpu, out):
    source = source_identity(entry)

    def measure(arm, count):
        row, output = sample(binaries[arm], mode, name, count, cpu)
        if mode == "steady":
            row = parse_steady(output.encode("ascii"), entry["checksum"], count, 2, "linux-thread")
        require(row["cpu_ms"] > 0 and row["wall_ms"] > 0, f"{name} clock did not advance")
        return row

    pilots = {arm: measure(arm, 1) for arm in "AB"}
    iterations = 1
    if mode == "steady":
        iterations = min(1000, math.ceil(250 / min(row["cpu_ms"] for row in pilots.values())))
    pairs = [{"order": order, **{arm: measure(arm, iterations) for arm in order}} for order in PAIR_ORDER]
    write_json({"mode": mode, "workload": source, "child_cpu": cpu, "iterations": iterations,
                "sha256": {arm: digest(path) for arm, path in binaries.items()},
                "pilots": pilots, "pairs": pairs}, out / f"quick-{name}.json")

    def per_run(arm, key):
        return median(pair[arm][key] / iterations for pair in pairs)

    def timing(key):
        change = median(100 * (pair["B"][key] / pair["A"][key] - 1) for pair in pairs)
        return f'{per_run("A", key):.2f} | {per_run("B", key):.2f} | {change:+.2f}%'

    steps = " → ".join(f"{per_run(arm, 'vm_steps'):,.0f}" for arm in "AB") if mode == "steady" else "—"
    ratio = max(p[arm]["wall_ms"] / p[arm]["cpu_ms"] for p in pairs for arm in "AB")
    noise = " noisy" if ratio > 1.15 else ""
    return f"| {name} | {timing('cpu_ms')} | {timing('wall_ms')} | {steps} | {ratio:.2f}{noise} |"


def verified(mode, name, binaries, affinity, out):
    command = [sys.executable, "-B", BENCH / "verified_linux.py", mode,
               "--tools", binaries["A"].parent, "--workloads", name, *affinity]
    if mode == "cli":
        command.extend(["--cli", binaries["A"]])
    baseline = out / f"{name}-aa" / f"{mode}-summary.json"
    for window in ("aa", "ab", "repeat"):
        dest = out / f"{name}-{window}"
        subprocess.run([*command, "--out", dest], check=True)
        record = read_json(dest / f"{mode}-summary.json")[name]
        status = record["status"]
        metrics = []
        for key in ("cpu_ms", "wall_ms"):
            if record["valid_pairs"]:
                metrics.append(f"{record[key + '_A'][0]:.2f} | {record[key + '_B'][0]:.2f} | "
                               f"{record[key + '_paired']['median_pct']:+.2f}%")
            else:
                metrics.append("— | — | —")
        yield (f"| {name} | {window} | {record['valid_pairs']}/8 | {' | '.join(metrics)} | {status} |")
        if window == "aa":
            if status != "baseline":
                break
            command.extend(["--candidate", binaries["B"], "--baseline-summary", baseline])
        elif status != "meets_first_window":
            break


def references(mode, names, candidate, affinity, out):
    path = out / f"{mode}.json"
    triple = mode == "interpreters"
    extra = ["--cruby", "ruby", "--target-ms", "500"] if triple else ["--target-ms", "250"]
    subprocess.run([sys.executable, "-B", BENCH / "compare-mruby.py", "--steady", candidate,
                    *extra, "--workloads", *names, *affinity, "--out", path], check=True)
    report = read_json(path)
    if triple:
        require(report["cruby_version"].startswith("ruby 3.4.1 "), "expected CRuby 3.4.1")
        yield f"Six balanced rounds with {report['mruby_version']} and {report['cruby_version']} (JIT off).\n"
    else:
        yield f"Four balanced pairs with {report['mruby_version']}.\n"
    yield "Median elapsed ms per warm invocation. Ratios below 1 favor Ruby Core.\n"
    engines = ["core", "mruby", "cruby"] if triple else ["core", "mruby"]
    columns = ["Workload", "Core ms", "mruby ms"]
    if triple:
        columns.append("CRuby ms")
    columns.extend(["Core/mruby", "Core/CRuby"] if triple else ["Core/mruby"])
    columns.append("Max wall/CPU")
    yield "| " + " | ".join(columns) + " |"
    yield "|---|" + "---:|" * (len(columns) - 1)
    for name, row in report["workloads"].items():
        cells = [name] + [f"{row[e + '_wall_ms'][0]:.2f}" for e in engines]
        cells.extend(f"{row['core_over_' + e + '_wall']:.3f}×" for e in engines[1:])
        noise = " noisy" if row["max_wall_over_cpu"] > 1.15 else ""
        cells.append(f"{row['max_wall_over_cpu']:.2f}{noise}")
        yield "| " + " | ".join(cells) + " |"


def compare(mode, names, manifest, root, out):
    cpus = sorted(os.sched_getaffinity(0))
    require(len(cpus) >= 2, "need two available CPUs")
    affinity = ["--runner-cpu", str(cpus[0]), "--child-cpu", str(cpus[1])]
    kind = "cli" if mode.startswith("cli") else "steady"
    yield f"## Ruby Core · {mode}\n"
    binaries = {}
    peers = mode in ("mruby", "interpreters")
    for arm in ("B" if peers else "AB"):
        build = root / f"build-{arm}"
        binaries[arm] = build / ("ruby-core" if kind == "cli" else "ruby-steady")
        sha = (out / f"{arm}.sha").read_text().strip()
        yield f"- {arm} `{sha}` ({(build / 'stripped').stat().st_size:,} B stripped CLI)"
    yield ""
    if peers:
        yield from references(mode, names, binaries["B"], affinity, out)
        return
    if digest(binaries["A"]) == digest(binaries["B"]):
        yield "**Control run.** Both measured binaries are identical.\n"
    yield "Medians per run. Negative paired changes favor B. Timing is informational.\n"
    metrics = "CPU A ms | CPU B ms | Δ CPU | Wall A ms | Wall B ms | Δ wall"
    if mode.endswith("-verified"):
        yield "A/A uses the baseline twice. Only accepted controls advance to A/B. Gains need two passing windows.\n"
        yield f"| Workload | Window | Valid | {metrics} | Status |"
        yield "|---|---|---:|---:|---:|---:|---:|---:|---:|---|"
        for name in names:
            yield from verified(kind, name, binaries, affinity, out)
    else:
        os.sched_setaffinity(0, {cpus[0]})
        sample = runpy.run_path(str(LEGACY))["sample"]
        yield "Four pairs (AB, BA, BA, AB). Max wall/CPU above 1.15 flags possible contention.\n"
        yield f"| Workload | {metrics} | VM steps A → B | Max wall/CPU |"
        yield "|---|---:|---:|---:|---:|---:|---:|---:|---:|"
        for name in names:
            yield quick(sample, kind, name, manifest["workloads"][name], binaries, cpus[1], out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("steady", "cli", "steady-verified", "cli-verified", "mruby", "interpreters"),
                        default="steady")
    parser.add_argument("--workloads", default="all")
    parser.add_argument("--build-root", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    manifest = load_manifest()
    verify_runner(manifest)
    names = workloads(manifest, args.mode, args.workloads)
    with (args.out / "summary.md").open("x", encoding="utf-8") as summary:
        for line in compare(args.mode, names, manifest, args.build_root.resolve(), args.out.resolve()):
            print(line, flush=True)
            print(line, file=summary, flush=True)


if __name__ == "__main__":
    main()
