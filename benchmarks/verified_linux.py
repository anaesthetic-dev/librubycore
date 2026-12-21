#!/usr/bin/env python3
"""Qualify Linux A/A and A/B with the existing linux-perf timing runner."""

import argparse
import ast
import hashlib
import math
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys

from benchmark_contract import (
    BENCH, MANIFEST, SCHEMA, binary, checked_child, digest, load_manifest, parse_cli, parse_steady,
    read_json, require, source_identity, write_json,
)

LEGACY = BENCH / "linux-perf.py"
PAIR_ORDER = ("AB", "BA", "BA", "AB")
PAIRS = 8


def verify_runner(manifest, runner=LEGACY):
    """Keep the existing untracked runner untouched, but fail closed if it drifts."""
    require(runner.is_file(), f"missing local timing runner: {runner.name}")
    declarations = {}
    for node in ast.parse(runner.read_text(encoding="utf-8"), str(runner)).body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            name = node.targets[0].id
            if name in ("WORKLOADS", "CLI", "PAIR_ORDER"):
                require(name not in declarations, f"{runner.name}: multiple definitions of {name}")
                declarations[name] = ast.literal_eval(node.value)
    workloads = {name: (entry["source"], entry["checksum"], entry["marker"])
                 for name, entry in manifest["workloads"].items()}
    require(isinstance(declarations.get("WORKLOADS"), dict)
            and list(declarations["WORKLOADS"].items()) == list(workloads.items())
            and declarations.get("CLI") == tuple(manifest["linux_cli"])
            and declarations.get("PAIR_ORDER") == PAIR_ORDER,
            "local timing runner and workload manifest disagree; update the contract before timing")


def read_optional(path):
    file = Path(path)
    return file.read_text(encoding="ascii").strip() if file.is_file() else None


def linux_host(runner_cpu, child_cpu):
    require(platform.system() == "Linux", "native Linux is required for affinity and wait4 timing")
    allowed = sorted(os.sched_getaffinity(0))
    require(runner_cpu != child_cpu and {runner_cpu, child_cpu} <= set(allowed),
            f"runner and child require distinct permitted CPUs ({allowed})")
    boot_id = read_optional("/proc/sys/kernel/random/boot_id")
    aslr = read_optional("/proc/sys/kernel/randomize_va_space")
    require(bool(boot_id) and aslr is not None, "could not fingerprint this Linux boot/ASLR setting")
    cgroup = read_optional("/proc/self/cgroup")
    group_v2 = next((line[3:] for line in (cgroup or "").splitlines() if line.startswith("0::")),
                    None)
    quota = read_optional(Path("/sys/fs/cgroup") / group_v2.lstrip("/") / "cpu.max") if group_v2 else None
    return {"system": "Linux", "kernel": platform.release(), "machine": platform.machine(), "boot_id": boot_id,
            "python": platform.python_version(), "aslr": aslr, "affinity": allowed,
            "cgroup_sha256": hashlib.sha256(cgroup.encode("ascii")).hexdigest() if cgroup else None,
            "cpu_max": quota,
            "runner_cpu": runner_cpu, "child_cpu": child_cpu, "governor": read_optional(
                f"/sys/devices/system/cpu/cpu{child_cpu}/cpufreq/scaling_governor")}


def identify(mode, names, baseline, manifest, runner_cpu, child_cpu):
    return {"schema": SCHEMA, "mode": mode, "host": linux_host(runner_cpu, child_cpu),
            "bench_contract_sha256": digest(BENCH / "benchmark_contract.py"),
            "guard_sha256": digest(Path(__file__)), "runner_sha256": digest(LEGACY),
            "manifest_sha256": digest(MANIFEST), "baseline_sha256": digest(baseline),
            "warmups": manifest["warmups"] if mode == "steady" else 0,
            "workload_order": names, "workloads": {name: source_identity(manifest["workloads"][name])
                                                    for name in names}}


def finite(value):
    return type(value) in (int, float) and abs(value) <= sys.float_info.max and math.isfinite(value)


def require_accepted_aa(summary, names):
    require(isinstance(summary, dict) and set(summary) == set(names), "baseline is for a different workload set")
    for name in names:
        record = summary[name]
        require(isinstance(record, dict) and record.get("status") == "baseline"
                and type(record.get("valid_pairs")) is int and record["valid_pairs"] == PAIRS
                and type(record.get("iterations")) is int and record["iterations"] > 0,
                f"{name}: A/A not accepted (need eight valid pairs and an eligible window)")
        paired = record["cpu_ms_paired"]
        deltas = paired["deltas_pct"]
        require(isinstance(deltas, list) and len(deltas) == PAIRS
                and all(finite(d) and d > -100 for d in deltas), f"{name}: invalid A/A deltas")
        median = statistics.median(deltas)
        mad = statistics.median(abs(delta - median) for delta in deltas)
        require(abs(median) <= 1 and finite(paired["median_pct"]) and finite(paired["mad_pct"])
                and math.isclose(median, paired["median_pct"], rel_tol=1e-12, abs_tol=1e-12)
                and math.isclose(mad, paired["mad_pct"], rel_tol=1e-12, abs_tol=1e-12),
                f"{name}: A/A median/MAD does not justify the stated baseline")


def matched_baseline(path, identity):
    mode = identity["mode"]
    require(path.name == f"{mode}-summary.json", f"baseline must be the guarded {mode}-summary.json")
    proof_path = path.with_name(f"{mode}-identity.json")
    require(proof_path.is_file(), "baseline has no identity receipt; run a new guarded A/A first")
    proof = read_json(proof_path)
    require(proof["kind"] == "aa" and proof["schema"] == SCHEMA, "not a guarded A/A receipt")
    require(proof["summary_sha256"] == digest(path), "baseline summary changed after measuring")
    for key, value in identity.items():
        require(proof["identity"].get(key) == value,
                f"baseline mismatch in {key}; repeat A/A with the current host, executable and inputs")
    require_accepted_aa(read_json(path), identity["workload_order"])
    return proof["summary_sha256"]


def verify_driver(path, identity):
    # Verify the intended protocol before any timing. The Linux runner also checks
    # each measured checksum and steady warmup/iteration count.
    for entry in identity["workloads"].values():
        src, want = BENCH / entry["source"], entry["checksum"]
        if identity["mode"] == "cli":
            parse_cli(checked_child([path, src], 60), want)
        else:
            record = checked_child([path, src, entry["marker"], str(want), "1"], 60)
            parse_steady(record, want, 1, identity["warmups"], "linux-thread")


def run(args):
    manifest = load_manifest()
    verify_runner(manifest)
    tools = args.tools.resolve()
    control = binary(args.cli if args.mode == "cli" else tools / "ruby-steady")
    aa = args.candidate is None
    treatment = binary(args.candidate) if not aa else control
    names = args.workloads
    identity = identify(args.mode, names, control, manifest, args.runner_cpu, args.child_cpu)
    treatment_hash = digest(treatment)
    baseline_path = args.baseline_summary.resolve(strict=True) if not aa else None
    baseline_hash = matched_baseline(baseline_path, identity) if not aa else None
    # Do not replace an existing result or write anything for rejected inputs.
    output = args.out.resolve()
    require(not output.exists(), f"choose a new output directory: {output}")
    verify_driver(control, identity)
    if not aa and treatment != control:
        verify_driver(treatment, identity)
    command = [sys.executable, "-B", str(LEGACY), args.mode, "--out", str(output), "--tools", str(tools),
               "--runner-cpu", str(args.runner_cpu), "--child-cpu", str(args.child_cpu),
               "--workloads", *names]
    if args.mode == "cli":
        command.extend(("--cli", str(control)))
    if not aa:
        command.extend(("--candidate", str(treatment), "--baseline-summary", str(baseline_path)))
    output.mkdir(parents=True, exist_ok=False)
    subprocess.run(command, check=True)
    fresh = identify(args.mode, names, control, load_manifest(), args.runner_cpu, args.child_cpu)
    require(fresh == identity and treatment_hash == digest(treatment), "a measurement input changed during timing")
    if not aa:
        require(baseline_hash == matched_baseline(baseline_path, identity), "baseline changed during timing")
    metadata = read_json(output / f"{args.mode}-metadata.json")
    captured = {str(control): identity["baseline_sha256"], str(treatment): treatment_hash}
    captured.update({str(BENCH / entry["source"]): entry["source_sha256"]
                     for entry in identity["workloads"].values()})
    require(metadata["sha256"] == captured and all(metadata[key] == identity["host"][key]
            for key in ("kernel", "aslr", "governor", "runner_cpu", "child_cpu")),
            "timing runner metadata does not match the checked inputs")
    summary = output / f"{args.mode}-summary.json"
    record = read_json(summary)
    require(isinstance(record, dict) and set(record) == set(names), "missing measurement results")
    if aa:
        for name in names:
            if record[name]["status"] == "baseline":
                require_accepted_aa({name: record[name]}, [name])
    write_json({"schema": SCHEMA, "kind": "aa" if aa else "ab",
                "identity": identity, "candidate_sha256": treatment_hash,
                "baseline_summary_sha256": baseline_hash, "summary_sha256": digest(summary)},
               output / f"{args.mode}-identity.json")


def main():
    try:
        manifest = load_manifest()
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("mode", choices=("cli", "steady"))
        parser.add_argument("--tools", type=Path, required=True, help="directory containing ruby-steady")
        parser.add_argument("--cli", type=Path, help="CLI executable for full-process timing")
        parser.add_argument("--out", type=Path, required=True, help="new output directory")
        parser.add_argument("--candidate", type=Path, help="candidate executable; omit for A/A")
        parser.add_argument("--baseline-summary", type=Path, help="summary from an accepted guarded A/A")
        parser.add_argument("--workloads", nargs="+", choices=manifest["workloads"])
        parser.add_argument("--runner-cpu", type=int, default=0)
        parser.add_argument("--child-cpu", type=int, default=1)
        args = parser.parse_args()
        allowed = manifest["linux_cli"] if args.mode == "cli" else [
            name for name, entry in manifest["workloads"].items() if entry["marker"]]
        args.workloads = args.workloads or allowed
        require(len(args.workloads) == len(set(args.workloads)) and set(args.workloads) <= set(allowed),
                "choose distinct workloads supported by the timing mode")
        require(bool(args.cli) == (args.mode == "cli"), "pass --cli only for full-process timing")
        require(bool(args.candidate) == bool(args.baseline_summary), "pass both A/B options or neither for A/A")
        run(args)
    except (OSError, ValueError, TypeError, KeyError, subprocess.SubprocessError) as error:
        raise SystemExit(f"verified linux: {error}") from error


if __name__ == "__main__":
    main()
