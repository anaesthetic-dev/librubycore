#!/usr/bin/env python3
"""Compare checked Linux steady windows, keeping LuaJIT modes separate."""
import argparse
import math
from pathlib import Path
import shutil
from statistics import median
import time

from benchmark_contract import (BENCH, binary, checked_child, digest, load_manifest,
                                parse_steady, require, source_identity, write_json)


def sample(program, mode, entry, count):
    expected = entry["checksum"]
    if mode is None:
        raw = checked_child([program, BENCH / entry["source"], entry["marker"],
                             str(expected), str(count)], 120)
        return parse_steady(raw, expected, count, 2, "linux-thread")
    raw = checked_child([program, "-j" + mode, BENCH / "luajit-steady.lua",
                         BENCH / entry["lua_source"], entry["lua_marker"], str(expected),
                         str(count), mode, str(time.CLOCK_THREAD_CPUTIME_ID),
                         str(time.CLOCK_MONOTONIC)], 120)
    checksum, iterations, cpu, wall = raw.split()
    require((int(checksum), int(iterations)) == (expected, count), "invalid LuaJIT result")
    return dict(checksum=expected, iterations=count, warmups=2, cpu_ms=float(cpu), wall_ms=float(wall))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--core", type=Path, required=True, help="Release ruby-steady")
    parser.add_argument("--baseline", type=Path, help="optional earlier ruby-steady")
    parser.add_argument("--luajit", type=Path, default=shutil.which("luajit"))
    parser.add_argument("--rounds", type=int, default=8)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    require(args.luajit and args.rounds > 0 and not args.out.exists(), "check LuaJIT, rounds and output path")
    lua = binary(Path(args.luajit))
    programs = {"core": (binary(args.core), None), "joff": (lua, "off"), "jon": (lua, "on")}
    if args.baseline:
        programs["baseline"] = (binary(args.baseline), None)
    manifest = load_manifest()
    names = list(programs)
    results = {}
    report = {"executables": {key: {"path": str(prog), "sha256": digest(prog)}
                              for key, (prog, _) in programs.items()},
              "lua_driver_sha256": digest(BENCH / "luajit-steady.lua"), "workloads": results}
    for name in manifest["primary"]:
        entry = manifest["workloads"][name]
        count = 4 if name in ("numeric_while", "calls") else 2
        rows = []
        results[name] = {"source": source_identity(entry), "rounds": rows}
        for i in range(args.rounds):
            # Reverse each pair, rotating the starting engine between pairs.
            offset = (i // 2) % len(names)
            order = names[offset:] + names[:offset]
            if i % 2:
                order.reverse()
            row = {}
            for key in order:
                data = sample(*programs[key], entry, count)
                require(all(math.isfinite(data[k]) and data[k] > 0 for k in ("cpu_ms", "wall_ms")),
                        "invalid timing window")
                row[key] = data
            rows.append(row)
        for clock in ("cpu_ms", "wall_ms"):
            times = {k: median(row[k][clock] / count for row in rows) for k in names}
            results[name][clock] = times
            print(name, clock, *(f"{k}={v:.3f}" for k, v in times.items()), flush=True)
    for clock in ("cpu_ms", "wall_ms"):
        for key in names[1:]:
            ratios = [case[clock]["core"] / case[clock][key] for case in results.values()]
            ratio = math.exp(sum(map(math.log, ratios)) / len(ratios))
            print(clock, f"core/{key}", *(f"{r:.3f}" for r in ratios), f"geomean={ratio:.3f}")
    write_json(report, args.out)


if __name__ == "__main__":
    main()
