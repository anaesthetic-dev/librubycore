#!/usr/bin/env python3
"""Measure the headless Optcarrot NES and its isolated CPU separately."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import tempfile
import time

REVISION = "c215378a27b2dce8d8e5d98a3ed75e0354c5a840"
HERE = Path(__file__).resolve().parent / "optcarrot"
STEADY = """
setup, body = File.read("cpu.rb").split("# timed", 2)
work = eval(setup + "\\nproc do\\n" + body + "\\nend")
expected = Integer(ARGV[0])
2.times { raise "warmup mismatch" unless work.call == expected }
start = Process.clock_gettime(Process::CLOCK_THREAD_CPUTIME_ID)
value = work.call
elapsed = Process.clock_gettime(Process::CLOCK_THREAD_CPUTIME_ID) - start
raise "CPU mismatch" unless value == expected
puts elapsed * 1000
"""


def run(command, *, mode="idle", profile=False, allow_error=False):
    env = dict(os.environ, RB_JIT=mode, RB_JIT_PROFILE=str(int(profile)))
    result = subprocess.run(command, env=env, text=True, capture_output=True, timeout=120)
    if result.returncode and not (allow_error and result.returncode == 1 and result.stderr.strip()):
        raise RuntimeError(f"{command[0]} exited {result.returncode}: {result.stderr[-2000:]}")
    return result


def fields(line):
    return dict(item.split("=", 1) for item in line.split() if "=" in item)


def probe(lib, build):
    errors = {}
    run([build / "rubyc", "compile", "full.rb", "-o", "full.rbc"])
    for path in sorted(lib.rglob("*.rb")):
        if "driver" in path.relative_to(lib).parts:  # No optional drivers in headless mode.
            continue
        result = run([build / "rubyc", "compile", path, "-o", "probe.rbc"], allow_error=True)
        if result.returncode:
            match = re.fullmatch(r"(\d+):(\d+): (.+)", result.stderr.strip().removeprefix(f"{path}:"))
            if not match:
                raise RuntimeError(result.stderr)
            line, column, message = match.groups()
            errors[str(path.relative_to(lib))] = dict(line=int(line), column=int(column), message=message)
    return errors


def cpu_run(build, expected, mode, profile=False):
    result = run([build / "ruby-steady", "cpu.rb", "# timed", str(expected), "1"],
                 mode=mode, profile=profile)
    stats = fields(result.stdout)
    if profile:
        native = fields(next(line for line in result.stderr.splitlines() if line.startswith("jit_native ")))
        steps = sum(int(native[k]) for k in ("steps", "call_steps", "iter_steps", "body_steps"))
        total = int(stats["vm_steps"]) * (1 + int(stats["warmups"]))
        return dict(native_pct=100 * steps / total, vm_steps=int(stats["vm_steps"]),
                    code_bytes=int(native["code_bytes"]), committed=int(native["committed"]))
    return float(stats["cpu_ms"]), int(stats["vm_steps"])


def benchmark(args, lib, build, ruby, data):
    engines = {"CRuby": [ruby, "--disable-gems", "--disable-yjit", "--disable-zjit"]}
    for name in ("YJIT", "ZJIT"):
        cmd = [ruby, "--disable-gems", "--" + name.lower()]
        check = f"exit(defined?(RubyVM::{name}) && RubyVM::{name}.enabled? ? 0 : 1)"
        if subprocess.run(cmd + ["-e", check], capture_output=True, timeout=10).returncode == 0:
            engines[name] = cmd
    ref = engines["CRuby"]
    data["ruby"] = run(ref + ["-v"]).stdout.strip()
    expected = int(run(ref + ["-I", lib, HERE / "prepare.rb", str(args.frames), str(args.slices)]).stdout)
    data["cpu_checksum"] = expected
    data["compile_errors"] = probe(lib, build)
    print("Headless source errors:", len(data["compile_errors"]), flush=True)

    # Always load the real, unmodified emulator. Do not give a failed load a time.
    commands = {name: cmd + ["-I", lib, "-e", 'puts eval(File.read("full.rb"))']
                for name, cmd in engines.items()}
    full = [build / "ruby-core", "-I", lib, "full.rb"]
    checksum = int(run(commands["CRuby"]).stdout)
    data["full_checksum"] = checksum
    core = run(full, allow_error=True)
    if core.returncode:
        if core.stderr.strip() not in {item["message"] for item in data["compile_errors"].values()}:
            raise RuntimeError("Core failed at runtime: " + core.stderr)
        data["full_blocker"] = core.stderr.strip()
        print("Full Core NES blocked:", core.stderr, flush=True)
    else:
        if int(core.stdout) != checksum:
            raise RuntimeError("Core NES checksum mismatch")
        commands.update(idle=full, direct=full)

    times = data["nes_wall_ms"] = {name: [] for name in commands}
    for i in range(args.rounds):
        for name in list(commands)[::(-1 if i % 2 else 1)]:
            start = time.perf_counter()
            result = run(commands[name], mode=name)
            elapsed = time.perf_counter() - start
            if int(result.stdout) != checksum:
                raise RuntimeError(f"NES checksum mismatch on {name}: {result.stdout}")
            times[name].append(elapsed * 1000)
    print("Full NES:", times, "checksum", checksum, flush=True)

    # Preflight in the CLI so a compile failure has a readable diagnostic.
    for mode in ("idle", "direct"):
        actual = int(run([build / "ruby-core", "cpu.rb"], mode=mode).stdout)
        if actual != expected:
            raise RuntimeError(f"CPU mismatch on {mode}: {actual} != {expected}")
    data["jit"] = cpu_run(build, expected, "direct", profile=True)
    times = data["cpu_ms"] = {name: [] for name in [*engines, "idle", "direct"]}
    for i in range(args.rounds):
        for name in list(times)[::(-1 if i % 2 else 1)]:
            if name in engines:
                ms = float(run(engines[name] + ["-e", STEADY, str(expected)]).stdout)
            else:
                ms, steps = cpu_run(build, expected, name)
                if steps != data["jit"]["vm_steps"]:
                    raise RuntimeError(f"CPU instruction count mismatch on {name}: {steps}")
            times[name].append(ms)
    if args.require_full and "full_blocker" in data:
        raise RuntimeError("Full Optcarrot on Core required")


def report(data):
    print(f"## Optcarrot {REVISION[:10]} · {data['rounds']} rounds")
    print(data["ruby"])
    print(f"\n### Full NES · {data['frames']} frames · headless · checksum {data['full_checksum']}")
    print("Median wall time includes startup, reset, rendering, checksum and shutdown.\n")
    print("|Engine|ms|frames/s incl. startup|\n|---|---:|---:|")
    for name, samples in data["nes_wall_ms"].items():
        ms = statistics.median(samples)
        print(f"|{name}|{ms:.2f}|{data['frames'] * 1000 / ms:.2f}|")
    if "full_blocker" in data:
        print(f"\nCore full NES blocked — `{data['full_blocker']}`")
    print(f"\n### Isolated CPU · {data['slices']} clock slices · checksum {data['cpu_checksum']}")
    print("Median thread CPU time after two warmups. No PPU, APU or input.\n")
    print("|Engine|ms|\n|---|---:|")
    for name, samples in data["cpu_ms"].items():
        print(f"|{name}|{statistics.median(samples):.2f}|")
    j = data["jit"]
    print(f"\nCore {j['vm_steps']} steps, direct {j['native_pct']:.2f}% native, "
          f"{j['code_bytes']} code bytes, {j['committed']} committed bytes")
    print("\n### Headless library compile errors\n")
    for path, error in data["compile_errors"].items():
        url = f"https://github.com/mame/optcarrot/blob/{REVISION}/lib/{path}#L{error['line']}"
        print(f"- [`{path}:{error['line']}:{error['column']}`]({url}) — {error['message']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--revision", action="version", version=REVISION)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--ruby", default="ruby")
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--frames", type=int, default=60)
    parser.add_argument("--slices", type=int, default=8)
    parser.add_argument("--require-full", action="store_true")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    if min(args.rounds, args.frames, args.slices) <= 0:
        parser.error("rounds, frames and slices must be positive")
    src, build, out = args.source.resolve(), args.build.resolve(), args.out.resolve()
    ruby = shutil.which(args.ruby)
    if not ruby:
        parser.error("CRuby executable not found")
    ruby = Path(ruby).absolute()
    git = ["git", "-C", src]
    if run(git + ["rev-parse", "HEAD"]).stdout.strip() != REVISION or run(
            git + ["status", "--porcelain", "--", "lib"]).stdout:
        parser.error(f"expected unmodified Optcarrot lib at {REVISION}")
    data = dict(revision=REVISION, rounds=args.rounds, frames=args.frames, slices=args.slices)
    cwd = Path.cwd()
    with tempfile.TemporaryDirectory() as temp:
        try:
            os.chdir(temp)
            benchmark(args, src / "lib", build, ruby, data)
        finally:
            os.chdir(cwd)
            out.write_text(json.dumps(data, indent=2) + "\n")
    report(data)


if __name__ == "__main__":
    main()
