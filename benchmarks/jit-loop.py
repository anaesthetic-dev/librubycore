#!/usr/bin/env python3
"""Measure native loops with checks outside of uninstrumented Linux timing runs."""
import argparse
import math
from pathlib import Path
import shutil
from statistics import median
import subprocess
from tempfile import TemporaryDirectory

from benchmark_contract import (BENCH, binary, digest, load_manifest,
                                require, source_identity, write_json)
from jit_common import core_sample, environment, lua_sample, order, startup


def diagnostics(stderr, mode):
    lines = stderr.decode().splitlines()
    require(all(line.startswith(("jit_site ", "jit_native ", "jit_profile ")) for line in lines),
            f"unexpected diagnostic: {stderr[:240]!r}")
    native = [line.split()[1:] for line in lines if line.startswith("jit_native ")]
    require(len(native) == 1 and lines[-1].startswith("jit_profile "), f"missing {mode} report")
    stats = dict(field.split("=") for field in native[0])
    require(stats.pop("backend") == mode, "incorrect backend")
    counters = dict(field.split("=") for field in lines[-1].split()[1:])
    require(counters["enabled"] == "1" and counters["dropped"] == "0", "incomplete site data")
    return dict(**{key: int(value) for key, value in stats.items()},
                counters=int(counters["bytes"]), heap_peak=int(counters["heap_peak"]))


def sample(program, mode, entry, count, *, cold=False, profile=False, memory=False):
    result, stderr, peak = core_sample(program, mode, entry, count,
                                       cold=cold, profile=profile, memory=memory)
    if profile:
        return diagnostics(stderr, mode)
    require(not stderr, f"unexpected output: {stderr[:240]!r}")
    return peak if memory else result


def compare(programs, entry, count, rounds, lua=None, cold=False):
    names = list(programs) + (["joff", "jon"] if lua else [])
    rows = []
    for i in range(rounds):
        row = {}
        for key in order(names, i):
            if key in programs:
                value = sample(programs[key]["ruby-steady"], key, entry, count, cold=cold)
            else:
                value = lua_sample(lua, key[1:], entry, count)
            require(all(math.isfinite(value[k]) and value[k] > 0 for k in ("cpu_ms", "wall_ms")),
                    "invalid timing")
            row[key] = value
        require(len({row[k]["vm_steps"] for k in programs}) == 1, "instruction count changed")
        rows.append(row)
    result = {"rounds": rows}
    for clock in ("cpu_ms", "wall_ms"):
        result[clock] = {key: median(row[key][clock] / count for row in rows) for key in names}
    return result


def first_call(programs, entry, rounds):
    # Use the exact same source body. Only the number of outer trips changes.
    src = (BENCH / entry["source"]).read_text()
    original = "bench_iterations = 25000"
    require(src.count(original) == 1, "numeric_while fixture changed")
    results = {}
    with TemporaryDirectory() as tmp:
        path = Path(tmp) / "numeric_while.rb"
        for n in (4, 8, 16, 32, 48, 64, 80, 96, 128, 256, 512, 25000):
            path.write_text(src.replace(original, f"bench_iterations = {n}"))
            proc = subprocess.run([programs["idle"]["ruby-core"], path], capture_output=True,
                                  check=True, timeout=20, env=environment("idle"))
            expected = int(proc.stdout)
            require(not proc.stderr and (n != 25000 or expected == entry["checksum"]), "fixture failed")
            case = dict(entry, source=str(path), checksum=expected)
            data = compare(programs, case, 1, rounds, cold=True)
            results[str(n)] = data
            print("first", n, *(f"{k}={v * 1000:.2f}us" for k, v in data["cpu_ms"].items()), flush=True)
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", type=Path, required=True, help="Release build with RB_ENABLE_JIT=ON")
    parser.add_argument("--reference", type=Path, help="matched Release build with RB_ENABLE_JIT=OFF")
    parser.add_argument("--direct-only", action="store_true", help="omit the optional template backend")
    parser.add_argument("--luajit", type=Path, default=shutil.which("luajit"))
    parser.add_argument("--rounds", type=int, default=12)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    require(args.luajit and args.rounds > 0 and not args.out.exists(), "check LuaJIT, rounds and output path")
    lua = binary(Path(args.luajit))
    modes = ["direct"] if args.direct_only else ["direct", "copy"]
    roots = {"idle": args.candidate, **dict.fromkeys(modes, args.candidate)}
    if args.reference:
        roots["reference"] = args.reference
    programs = {key: {name: binary(root / name) for name in ("ruby-core", "ruby-steady")}
                for key, root in roots.items()}
    manifest = load_manifest()
    report = {"sha256": {key: {name: digest(path) for name, path in group.items()}
                         for key, group in programs.items()}, "luajit_sha256": digest(lua),
              "lua_driver_sha256": digest(BENCH / "luajit-steady.lua"), "workloads": {}}
    if args.reference:
        report["startup"] = startup(programs)
    for name in manifest["primary"]:
        entry = manifest["workloads"][name]
        count = 4 if name in ("numeric_while", "calls") else 2
        data = compare(programs, entry, count, args.rounds, lua=lua)
        data["source"] = source_identity(entry)
        data["diagnostics"] = {key: [] for key in modes}
        data["sampled_private_kib"] = {key: [] for key in programs}
        for i in range(3):
            for key in order(list(programs), i):
                program = programs[key]["ruby-steady"]
                data["sampled_private_kib"][key].append(sample(program, key, entry, count, memory=True))
                if key in modes:
                    stats = sample(program, key, entry, count, profile=True)
                    if name == "numeric_while":
                        require(stats["iterations"] > 0 and stats["compile_ns"] > 0, "no native work")
                    data["diagnostics"][key].append(stats)
        report["workloads"][name] = data
        print(name, *(f"{k}={v:.3f}ms" for k, v in data["cpu_ms"].items()), flush=True)
    for mode in modes:
        ratios = [r["cpu_ms"][mode] / r["cpu_ms"]["jon"] for r in report["workloads"].values()]
        print(mode, "geomean vs -jon", math.exp(sum(map(math.log, ratios)) / len(ratios)), flush=True)
    report["first_call"] = first_call(programs, manifest["workloads"]["numeric_while"], args.rounds)
    write_json(report, args.out)


if __name__ == "__main__":
    main()
