#!/usr/bin/env python3
"""Measure the headless Optcarrot NES and its isolated CPU separately."""
import argparse
from collections import Counter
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
# Fixed by the upstream reference on the default fixture. Custom lengths
# still use the upstream NES and the independent CPU oracle on every run.
NES_CHECKSUM = {60: 738376415}
CPU_CHECKSUM = {8: 47235604}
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


def syntax_probe(lib, build):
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


def runtime_probe(build, exe="ruby-core"):
    # Check APIs used after parsing, even when require stops in the first file.
    checks = {
        "File.binread": ('File.binread("probe.nes").bytesize', 16 + 0x4000 + 0x2000),
        "File.basename": ('File.basename("dir/probe.nes").bytesize', 9),
        "File.extname": ('File.extname("probe.nes").bytesize', 4),
        "Object#method + Method#[]": ("[42].method(:[])[0]", 42),
        "Integer#[]": ("0x100[8]", 1),
        "String#bytes": ('"NES".bytes[1]', 69),
        "Array#fill": ("[0, 0].fill(255)[1]", 255),
        "Array#*": ("([0xff] * 8).length", 8),
        "Array#slice!": ("[1, 2, 3].slice!(1, 2)[1]", 3),
    }
    results = {}
    for name, (expression, expected) in checks.items():
        result = run([build / exe, "-e", expression], allow_error=True)
        if not result.returncode and result.stdout.strip() != str(expected):
            raise RuntimeError(f"Incorrect result from {name}: {result.stdout}")
        results[name] = result.stderr.strip() if result.returncode else "ok"
    return results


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


def dispatch_probe(build, expected, ref, rounds):
    """Counterfactuals on private CPU copies. Never replace the official fixture."""
    original = Path("cpu.rb").read_text()
    site = "send(*DISPATCH[@opcode])"
    assert original.count(site) == 1
    # The generated cartridge executes these opcodes. Keep the same branch
    # sequence in every variant, including the splat control.
    opcodes = [0xe6, 0xa5, 0x49, 0x24, 0x2a, 0x95, 0xe8, 0x4c, 0xa9, 0x8d, 0xa2]
    variants = {}
    for kind in ("splat", "indexed", "literal", "direct", "inner"):
        branches = ["entry = DISPATCH[@opcode]", "case @opcode"]
        extra = []
        for op in opcodes:
            row = re.search(rf"DISPATCH\[{op}\] = \[([^\]]+)\]", original)[1].split(", ")
            name = row[0][1:]
            args = ", ".join(row[1:])
            indexed = ", ".join(f"entry[{i}]" for i in range(len(row)))
            call = {"splat": "send(*entry)", "indexed": f"send({indexed})",
                    "literal": f"send({', '.join(row)})"}.get(kind)
            if kind == "inner" and len(row) > 1:
                # Preserve the call boundary, parameters and method body.
                # Only replace send(formal, ...) by the known target.
                method = re.search(rf"def {name}\(([^)]*)\).*?\n    end", original, re.S)
                new = f"probe_{op}"
                body = method[0].replace(f"def {name}(", f"def {new}(")
                for formal, sym in zip(method[1].split(", "), row[1:]):
                    body = body.replace(f"send({formal})", f"{sym[1:]}()")
                    body = body.replace(f"send({formal}, ", f"{sym[1:]}(")
                assert "send(" not in body
                extra.append(body)
                name = new
            branches.append(f"when {op} then {call or f'{name}({args})'}")
        branches.extend(['else raise "unexpected opcode"', "end"])
        source = original.replace(site, "\n".join(branches))
        source = source.replace("def measure", "\n".join(extra + ["def measure"]))
        variants[kind] = source
    samples = {kind: {"CRuby": [], "idle": []} for kind in variants}
    try:
        for i in range(rounds):
            for kind in list(variants)[::(-1 if i % 2 else 1)]:
                Path("cpu.rb").write_text(variants[kind])
                samples[kind]["CRuby"].append(float(run(ref + ["-e", STEADY, str(expected)]).stdout))
                samples[kind]["idle"].append(cpu_run(build, expected, "idle")[0])
    finally:
        Path("cpu.rb").write_text(original)
    return samples


def phase_probe(commands, checksum, rounds):
    # Instrument a second driver only. Keep the end-to-end runs unchanged.
    stamp = "Process.clock_gettime(Process::CLOCK_MONOTONIC)"
    lines = [f"t0 = {stamp}"]
    for line in Path("full.rb").read_text().splitlines():
        lines.append(line)
        if line == 'require "optcarrot"':
            lines.append(f"t1 = {stamp}")
        elif line == "nes.reset":
            lines.append(f"t2 = {stamp}")
        elif line.endswith(".times { nes.step }"):
            lines.append(f"t3 = {stamp}")
    lines += [f"t4 = {stamp}", '"#{checksum} #{t1-t0} #{t2-t1} #{t3-t2} #{t4-t3}"']
    Path("phases.rb").write_text("\n".join(lines) + "\n")
    samples = {name: [] for name in commands}
    for i in range(rounds):
        for name in list(commands)[::(-1 if i % 2 else 1)]:
            cmd = commands[name]
            if cmd[-1] == "full.rb":
                cmd = cmd[:-1] + ["phases.rb"]
            else:
                cmd = cmd[:-1] + ['puts eval(File.read("phases.rb"))']
            result = run(cmd, mode=name.removeprefix("previous "))
            values = result.stdout.split()
            if len(values) != 5 or int(values[0]) != checksum:
                raise RuntimeError(f"NES phase probe mismatch on {name}: {result.stdout}")
            samples[name].append([1000 * float(v) for v in values[1:]])
    return samples


def sample_nes(exe, lib, checksum):
    result = run([exe, "-I", lib, "full.rb"], mode="idle")
    if int(result.stdout.splitlines()[0]) != checksum:
        raise RuntimeError("NES sample checksum mismatch")
    lines = result.stdout.splitlines()
    mappings = [line.split(None, 5) for line in lines[lines.index("maps_begin")+1:lines.index("maps_end")]]
    base = int(next(m[0].split("-")[0] for m in mappings if m[-1] == str(exe) and int(m[2], 16) == 0), 16)
    pcs = [int(line[4:], 16) - base for line in lines if line.startswith("rip=")]
    if not pcs:
        raise RuntimeError("Empty SIGPROF report")
    symbols = subprocess.run(["addr2line", "-f", "-e", exe], timeout=30, text=True, check=True,
                             input="".join(f"{max(pc, 0):x}\n" for pc in pcs), capture_output=True)
    counts = Counter(symbols.stdout.splitlines()[::2])
    return {"samples": len(pcs), "symbols": dict(counts.most_common())}


def benchmark(args, lib, build, std_build, ruby, data):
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
    if expected != CPU_CHECKSUM.get(args.slices, expected):
        raise RuntimeError(f"Upstream CPU checksum changed: {expected}")
    data["compile_errors"] = syntax_probe(lib, build)
    data["runtime"] = runtime_probe(build)
    if std_build:
        data["runtime_std"] = runtime_probe(std_build, exe="ruby-std")
    print("Headless source errors:", len(data["compile_errors"]), flush=True)

    # Always load the real, unmodified emulator. Do not give a failed load a time.
    commands = {name: cmd + ["-I", lib, "-e", 'puts eval(File.read("full.rb"))']
                for name, cmd in engines.items()}
    exe = std_build / "ruby-std" if std_build else build / "ruby-core"
    data["full_profile"] = "Standard" if std_build else "Core"
    full = [exe, "-I", lib, "full.rb"]
    checksum = int(run(commands["CRuby"]).stdout)
    data["full_checksum"] = checksum
    if checksum != NES_CHECKSUM.get(args.frames, checksum):
        raise RuntimeError(f"Upstream NES checksum changed: {checksum}")
    if std_build and (data["compile_errors"] or any(v != "ok" for v in data["runtime_std"].values())):
        raise RuntimeError(f"Standard preflight failed: {data['compile_errors']} {data['runtime_std']}")
    for mode in ("idle", "direct"):
        profile = args.phase_probe and mode == "direct"
        result = run(full, mode=mode, profile=profile, allow_error=True)
        if result.returncode:
            data["full_blocker"] = result.stderr.strip()
            if std_build or args.require_full:
                raise RuntimeError(f"NES failed on {exe.name} {mode}: {result.stderr}")
            break
        if int(result.stdout) != checksum:
            raise RuntimeError(f"NES checksum mismatch on {exe.name} {mode}: {result.stdout}")
        if profile:
            stats = result.stderr.splitlines()
            jit = fields(next(line for line in stats if line.startswith("jit_native ")))
            vm = fields(next(line for line in stats if line.startswith("jit_execution ")))
            steps = sum(int(jit[k]) for k in ("steps", "call_steps", "iter_steps", "body_steps"))
            data["nes_jit"] = dict(jit, vm_steps=int(vm["vm_steps"]), native_pct=100 * steps / int(vm["vm_steps"]))
        if args.baseline:
            commands["previous " + mode] = [args.baseline_std / "ruby-std", "-I", lib, "full.rb"]
        commands[mode] = full

    times = data["nes_wall_ms"] = {name: [] for name in commands}
    for i in range(args.rounds):
        for name in list(commands)[::(-1 if i % 2 else 1)]:
            start = time.perf_counter()
            result = run(commands[name], mode=name.removeprefix("previous "))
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
    if args.baseline:
        data["previous_jit"] = cpu_run(args.baseline, expected, "direct", profile=True)
    times = data["cpu_ms"] = {name: [] for name in engines}
    for mode in ("idle", "direct"):
        if args.baseline:
            times["previous " + mode] = []
        times[mode] = []
    for i in range(args.rounds):
        for name in list(times)[::(-1 if i % 2 else 1)]:
            if name in engines:
                ms = float(run(engines[name] + ["-e", STEADY, str(expected)]).stdout)
            else:
                prev = name.startswith("previous ")
                ms, steps = cpu_run(args.baseline if prev else build, expected, name.removeprefix("previous "))
                if steps != data["previous_jit" if prev else "jit"]["vm_steps"]:
                    raise RuntimeError(f"CPU instruction count mismatch on {name}: {steps}")
            times[name].append(ms)
    if args.dispatch_probe:
        data["dispatch_probe"] = dispatch_probe(build, expected, ref, args.rounds)
    if args.phase_probe:
        data["nes_phases_ms"] = phase_probe(commands, checksum, min(args.rounds, 3))
    if std_build and os.environ.get("RB_STEADY_SAMPLE_US"):
        data["nes_profile"] = sample_nes(std_build / "ruby-std-sample", lib, checksum)


def report(data):
    print(f"## Optcarrot {REVISION[:10]} · {data['rounds']} rounds")
    print(data["ruby"])
    print(f"\n### Full NES · {data['frames']} frames · headless · checksum {data['full_checksum']}")
    print("Median wall time includes startup, reset, rendering, checksum and shutdown.\n")
    print("|Engine|ms|frames/s incl. startup|\n|---|---:|---:|")
    for name, samples in data["nes_wall_ms"].items():
        ms = statistics.median(samples)
        label = f"{data['full_profile']} {name}" if name in ("idle", "direct") else name
        print(f"|{label}|{ms:.2f}|{data['frames'] * 1000 / ms:.2f}|")
    if "full_blocker" in data:
        print(f"\nCore full NES blocked — `{data['full_blocker']}`")
    if "nes_phases_ms" in data:
        p = data["nes_jit"]
        print(f"\nStandard direct preflight {p['native_pct']:.2f}% of {p['vm_steps']} VM steps native, "
              f"{p['side_exits']} loop exits, {p['safepoint_calls']} helpers, {p['committed']} committed bytes")
        print("\n### Full NES · separate phase probes · median ms inside Ruby")
        print("|Engine|Require|Construct/reset|Frames|Checksum/dispose|\n|---|---:|---:|---:|---:|")
        for name, rows in data["nes_phases_ms"].items():
            print(f"|{name}|" + "".join(f"{statistics.median(col):.2f}|" for col in zip(*rows)))
    print(f"\n### Isolated CPU · {data['slices']} clock slices · checksum {data['cpu_checksum']}")
    print("Median thread CPU time after two warmups. No PPU, APU or input.\n")
    print("|Engine|ms|\n|---|---:|")
    for name, samples in data["cpu_ms"].items():
        print(f"|{name}|{statistics.median(samples):.2f}|")
    if "previous_jit" in data:
        print("\n### Paired times against previous build")
        print("|Workload|Mode|Median change|Wins|\n|---|---|---:|---:|")
        for label, key in (("NES", "nes_wall_ms"), ("CPU", "cpu_ms")):
            for mode in ("idle", "direct"):
                ratios = [x / y for x, y in zip(data[key][mode], data[key]["previous " + mode])]
                delta = statistics.median(ratios) - 1
                print(f"|{label}|{mode}|{delta:+.2%}|{sum(x < 1 for x in ratios)}/{len(ratios)}|")
    if "dispatch_probe" in data:
        print("\n### Diagnostic CPU copies · shared opcode case · thread ms")
        print("|Call variant|CRuby|Core idle|")
        print("|---|---:|---:|")
        for kind, sample in data["dispatch_probe"].items():
            print(f"|{kind}|{statistics.median(sample['CRuby']):.2f}|{statistics.median(sample['idle']):.2f}|")
    j = data["jit"]
    print(f"\nCore {j['vm_steps']} steps, direct {j['native_pct']:.2f}% native, "
          f"{j['code_bytes']} code bytes, {j['committed']} committed bytes")
    if "nes_profile" in data:
        p = data["nes_profile"]
        print(f"\n### Full NES · Standard idle · {p['samples']} SIGPROF samples\n")
        for sym, count in list(p["symbols"].items())[:20]:
            print(f"- `{sym}` {count / p['samples']:.1%}")
    print("\n### Headless library compile errors\n")
    for path, error in data["compile_errors"].items():
        url = f"https://github.com/mame/optcarrot/blob/{REVISION}/lib/{path}#L{error['line']}"
        print(f"- [`{path}:{error['line']}:{error['column']}`]({url}) — {error['message']}")
    print("\n### Independent Core API checks\n")
    for name, status in data["runtime"].items():
        print(f"- `{name}` — {status}")
    if "runtime_std" in data:
        ok_cnt = sum(1 for v in data["runtime_std"].values() if v == "ok")
        print(f"\n### Standard profile API checks (`ruby-std`: {ok_cnt}/{len(data['runtime_std'])} ok)\n")
        for name, status in data["runtime_std"].items():
            print(f"- `{name}` — {status}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--revision", action="version", version=REVISION)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--std-build", type=Path, default=None)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--baseline-std", type=Path)
    parser.add_argument("--ruby", default="ruby")
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--frames", type=int, default=60)
    parser.add_argument("--slices", type=int, default=8)
    parser.add_argument("--dispatch-probe", action="store_true")
    parser.add_argument("--phase-probe", action="store_true")
    parser.add_argument("--require-full", action="store_true")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    if args.phase_probe and not args.std_build:
        parser.error("--phase-probe needs --std-build with JIT enabled")
    if args.baseline or args.baseline_std:
        if not (args.baseline and args.baseline_std and args.std_build):
            parser.error("paired runs need --baseline, --baseline-std and --std-build")
        args.baseline = args.baseline.resolve()
        args.baseline_std = args.baseline_std.resolve()
    if min(args.rounds, args.frames, args.slices) <= 0:
        parser.error("rounds, frames and slices must be positive")
    src, build, out = args.source.resolve(), args.build.resolve(), args.out.resolve()
    std_build = args.std_build.resolve() if args.std_build else None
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
            benchmark(args, src / "lib", build, std_build, ruby, data)
        finally:
            os.chdir(cwd)
            out.write_text(json.dumps(data, indent=2) + "\n")
    report(data)
    if args.require_full and "full_blocker" in data:
        raise SystemExit("Full Optcarrot on Core required")


if __name__ == "__main__":
    main()
