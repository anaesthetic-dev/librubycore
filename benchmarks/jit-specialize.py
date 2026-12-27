#!/usr/bin/env python3
"""Measure loop specialization, side exits and competition for one executable page."""
import argparse
from pathlib import Path
from statistics import median

from benchmark_contract import binary, digest, load_manifest, require, source_identity, write_json
from jit_common import core_sample, diagnostics, order


PAGE = 4096
CASES = {
    "cold_arm": ("i = 0", 31249665004),
    "phase_change": ("i = 0", -22224970000),
    "divisors": ("checksum = sum_remainders", 12794898),
    "one_page": ("i = 0", 31249875090),
}


def verify(name, key, stats):
    require(stats["limit"] == PAGE and stats["committed"] == stats["peak"] == PAGE,
            f"{name}: incorrect code budget")
    require(stats["iterations"] > 0 and stats["compile_ns"] > 0, f"{name}: missing native work")
    if name == "cold_arm":
        require(stats["skipped"] and stats["side_exits"] and not stats["recompiled"],
                "rare branch did not exit cleanly")
    elif name == "phase_change":
        require(stats["side_exits"] and stats["recompiled"] == 1, "missing path expansion")
    elif name == "divisors":
        require(stats["mismatches"] == stats["recompiled"] == 1, "missing generic remainder")
    elif name == "one_page":
        # Packed W^X arena fits both loops inside one 4 KiB page; legacy one-region-per-page evicts once.
        require(((stats["compiled"] >= 2 and not stats["evicted"]) or
                 (stats["evicted"] == 1 and stats["ranked"])) and not stats["recompiled"],
                "unexpected one-page replacement")
    elif name == "numeric_while":
        require(bool(stats["combined"]) == (key != "no_merge"), "unexpected guard configuration")
        require(bool(stats["forwarded"]) == (key not in ("copy", "no_reuse")),
                "unexpected register forwarding configuration")


def measure(programs, entry, name, count, rounds, *, cold=False):
    data = {"source": source_identity(entry), "rounds": [], "diagnostics": {}}
    for i in range(rounds):
        row = {}
        for key in order(list(programs), i):
            exe, mode = programs[key]
            result, stderr, _ = core_sample(exe, mode, entry, count, cold=cold, limit=PAGE)
            require(not stderr, f"{key}: unexpected output {stderr[:240]!r}")
            row[key] = result
        require(len({v["vm_steps"] for v in row.values()}) == 1, f"{name}: step counts differ")
        data["rounds"].append(row)
    for clock in ("cpu_ms", "wall_ms"):
        data[clock] = {k: median(row[k][clock] / count for row in data["rounds"]) for k in programs}
    for key, (exe, mode) in programs.items():
        if mode == "idle":
            continue
        samples = []
        for _ in range(3):
            _, stderr, _ = core_sample(exe, mode, entry, count, cold=cold, profile=True, limit=PAGE)
            stats = diagnostics(stderr, mode)
            if key != "previous":
                verify(name, key, stats)
            samples.append(stats)
        data["diagnostics"][key] = samples
    require(data["source"] == source_identity(entry), "workload changed during measurement")
    print(name, "first" if cold else "warm",
          *(f"{k}={ms:.3f}ms" for k, ms in data["cpu_ms"].items()), flush=True)
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", type=Path, required=True, help="Release build with RB_ENABLE_JIT=ON")
    parser.add_argument("--previous", type=Path, help="Phase 4.4 build for a paired direct comparison")
    parser.add_argument("--direct-only", action="store_true", help="omit the optional template emitter")
    parser.add_argument("--no-merge", type=Path, help="build with -DRB_JIT_MERGE_GUARDS=0")
    parser.add_argument("--no-reuse", type=Path, help="build with -DRB_JIT_REUSE_REGS=0")
    parser.add_argument("--rounds", type=int, default=12)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    require(args.rounds > 0 and not args.out.exists(), "check rounds and output path")
    exe = binary(args.candidate / "ruby-steady")
    programs = {"idle": (exe, "idle"), "direct": (exe, "direct")}
    if not args.direct_only:
        programs["copy"] = (exe, "copy")
    if args.previous:
        programs["previous"] = (binary(args.previous / "ruby-steady"), "direct")
    for name, root in (("no_merge", args.no_merge), ("no_reuse", args.no_reuse)):
        if root:
            programs[name] = (binary(root / "ruby-steady"), "direct")
    paths = {k: x[0] for k, x in programs.items()}
    hashes = {k: digest(path) for k, path in paths.items()}
    workloads, first_call = {}, {}
    for name, (marker, checksum) in CASES.items():
        entry = dict(source=f"jit/{name}.rb", marker=marker, checksum=checksum)
        workloads[name] = measure(programs, entry, name, 5, args.rounds)
        first_call[name] = measure(programs, entry, name, 1, args.rounds, cold=True)
    entry = load_manifest()["workloads"]["numeric_while"]
    workloads["numeric_while"] = measure(programs, entry, "numeric_while", 5, args.rounds)
    require(hashes == {k: digest(path) for k, path in paths.items()}, "binary changed during measurement")
    write_json(dict(sha256=hashes, limit=PAGE, workloads=workloads, first_call=first_call), args.out)


if __name__ == "__main__":
    main()
