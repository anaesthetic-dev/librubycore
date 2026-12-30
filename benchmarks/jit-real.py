#!/usr/bin/env python3
"""Benchmark realistic dynamic Ruby workloads against Core plain/idle/direct and CRuby."""
import argparse
import math
import os
from pathlib import Path
from statistics import median
import subprocess

from benchmark_contract import BENCH, binary, digest, load_manifest, require, source_identity, write_json
from jit_common import core_sample, order, private_peak

CRUBY_MODES = {
    "interpreter": ("--disable-yjit", "--disable-zjit"),
    "yjit": ("--yjit", "--disable-zjit"),
    "zjit": ("--disable-yjit", "--zjit"),
}

# A Ruby built without JIT support can accept --zjit, warn, and exit 0.
# Check the actual VM in every timed process, outside the measured window.
CRUBY_CHECK = r"""
requested = ARGV.shift
active = [:YJIT, :ZJIT, :RJIT].select do |name|
  RubyVM.const_defined?(name, false) && RubyVM.const_get(name).enabled?
end
expected_jits = requested == "interpreter" ? [] : [requested.upcase.to_sym]
abort "requested #{requested}, active JITs #{active.inspect}" unless active == expected_jits
"""

CRUBY_STEADY = r"""
path, marker, checksum, iterations, warmups = ARGV
expected = Integer(checksum, 10)
count = Integer(iterations, 10)
lines = File.binread(path).lines
matches = lines.each_index.select { |i| lines[i].start_with?(marker) }
abort 'expected a unique body marker' unless matches.size == 1
split = matches.first
source = lines.take(split).join + "\nproc do\n" + lines.drop(split).join + "\nend\n"
body = RubyVM::InstructionSequence.compile(source, path, path, 1).eval
Integer(warmups, 10).times { r = body.call; abort "warmup mismatch #{r} != #{expected}" unless r == expected }
t_cpu0 = Process.clock_gettime(Process::CLOCK_THREAD_CPUTIME_ID)
t_wall0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
count.times { r = body.call; abort "checksum mismatch #{r} != #{expected}" unless r == expected }
cpu_ms = (Process.clock_gettime(Process::CLOCK_THREAD_CPUTIME_ID) - t_cpu0) * 1000.0
wall_ms = (Process.clock_gettime(Process::CLOCK_MONOTONIC) - t_wall0) * 1000.0
printf("checksum=%d iterations=%d cpu_ms=%.6f wall_ms=%.6f\n", expected, count, cpu_ms, wall_ms)
"""

REAL_WORKLOADS = [
    dict(name="ast_eval", source="real/ast_eval.rb", marker="# timed", count=3),
    dict(name="middleware_stack", source="real/middleware_stack.rb", marker="# timed", count=3),
    dict(name="model_hydrate", source="real/model_hydrate.rb", marker="# timed", count=3),
    dict(name="json_tree", source="real/json_tree.rb", marker="# timed", count=3),
    dict(name="event_fiber", source="real/event_fiber.rb", marker="# timed", count=3),
    dict(name="gc_churn", source="real/gc_churn.rb", marker="# timed", count=2),
]

EXTRA_WORKLOADS = {
    "model_hydrate_hard": dict(name="model_hydrate_hard", source="real/model_hydrate_hard.rb",
                               marker="# timed", count=2),
}

LONG_WORKLOADS = [
    dict(name="long_search", source="long/search.rb", checksum=412303),
    dict(name="long_sort", source="long/sort.rb", checksum=425495),
    dict(name="long_records", source="long/records.rb", checksum=72853),
    dict(name="long_pipeline", source="long/pipeline.rb", checksum=261690),
]


def parse_diagnostics_lenient(stderr, mode):
    """Parse RB_JIT_PROFILE=1 output without failing when dropped > 0."""
    lines = stderr.decode().splitlines()
    native_rows = [line.split()[1:] for line in lines if line.startswith("jit_native ")]
    profile_rows = [line.split()[1:] for line in lines if line.startswith("jit_profile ")]
    require(len(native_rows) == 1 and len(profile_rows) == 1, f"missing {mode} diagnostics: {stderr[:240]!r}")
    stats = dict(field.split("=") for field in native_rows[0])
    require(stats.pop("backend") == mode, "incorrect backend")
    counters = dict(field.split("=") for field in profile_rows[0])
    out = {k: int(v) for k, v in stats.items()}
    out.update(
        sites_used=int(counters["used"]),
        sites_hot=int(counters["hot"]),
        sites_capacity=int(counters["capacity"]),
        sites_dropped=int(counters["dropped"]),
        counters=int(counters["bytes"]),
        heap_peak=int(counters["heap_peak"]),
    )
    return out


def run_cruby(exe, mode, code, *args, memory=False):
    env = os.environ.copy()
    for key in ("RUBYOPT", "RUBY_YJIT_ENABLE", "RUBY_ZJIT_ENABLE"):
        env.pop(key, None)
    cmd = [exe, "--disable-gems", *CRUBY_MODES[mode], "-e", CRUBY_CHECK + code, "--", mode, *args]
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env) as child:
        try:
            peak = private_peak(child, exe) if memory else None
            stdout, stderr = child.communicate(timeout=180)
        except BaseException:
            child.kill()
            raise
    require(child.returncode == 0, f"CRuby {mode} failed: {stderr[:500]!r}")
    return stdout.strip(), peak


def cruby_identity(exe, modes):
    # The Ruby executable may be a small dynamic loader. Include the shared
    # runtime in the fingerprint on Linux, including paths containing spaces.
    code = r"""
puts RUBY_DESCRIPTION
if File.file?('/proc/self/maps')
  libs = File.readlines('/proc/self/maps').map { |line| line.split(' ', 6).last.strip }
  puts libs.uniq.select { |name| File.basename(name).start_with?('libruby.so') }
end
"""
    identity = {}
    for mode in modes:
        output, _ = run_cruby(exe, mode, code)
        desc, *libs = output.splitlines()
        identity[mode] = dict(description=desc, libraries={Path(lib).name: digest(lib) for lib in libs})
    return identity


def cruby_sample(cruby_exe, mode, entry, count, warmups, memory=False):
    output, peak = run_cruby(cruby_exe, mode, CRUBY_STEADY, BENCH / entry["source"], entry["marker"],
                             str(entry["checksum"]), str(count), str(warmups), memory=memory)
    fields = dict(tok.split("=") for tok in output.split())
    require(int(fields["checksum"]) == entry["checksum"] and int(fields["iterations"]) == count,
            f"invalid CRuby output: {output!r}")
    return dict(checksum=entry["checksum"], iterations=count, warmups=warmups,
                cpu_ms=float(fields["cpu_ms"]), wall_ms=float(fields["wall_ms"])), peak


def discover_checksum(core_cli, cruby_exe, entry):
    path = str(BENCH / entry["source"])
    p_core = subprocess.run([str(core_cli), path], capture_output=True, text=True, timeout=120)
    require(p_core.returncode == 0, f"Core CLI failed on {entry['name']}: {p_core.stderr[:240]!r}")
    c_val = int(p_core.stdout.strip())
    if cruby_exe:
        output, _ = run_cruby(cruby_exe, "interpreter", "puts(eval(File.binread(ARGV[0]), nil, ARGV[0]))", path)
        m_val = int(output)
        require(c_val == m_val, f"{entry['name']}: Core ({c_val}) != CRuby ({m_val})")
    return c_val


def measure_real(entry, programs, rounds, cold, memory=False):
    name = entry["name"]
    count, warmups = (1, 0) if cold else (entry["count"], 2)
    samples = []
    for i in range(rounds):
        row = {}
        for key in order(list(programs), i):
            exe, mode = programs[key]
            if mode in CRUBY_MODES:
                row[key], _ = cruby_sample(exe, mode, entry, count, warmups)
            else:
                res, stderr, _ = core_sample(exe, mode, entry, count, cold=cold)
                require(not stderr, f"{name} {key}: unexpected stderr {stderr[:240]!r}")
                row[key] = res
        # VM step counts must match exactly; scalar replacement may reduce
        # collection counts and GC work, never increase them.
        require(row["idle"]["vm_steps"] == row["direct"]["vm_steps"],
                f"{name} round {i+1}: vm_steps idle={row['idle']['vm_steps']} direct={row['direct']['vm_steps']}")
        for field in ("collections", "gc_units"):
            idle, direct = row["idle"][field], row["direct"][field]
            require(direct <= idle, f"{name} round {i+1}: {field} idle={idle} direct={direct}")
        samples.append(row)
    exe, mode = programs["direct"]
    res, stderr, rss = core_sample(exe, mode, entry, count, profile=True, memory=True, cold=cold)
    steps = res["vm_steps"]
    require(all(row["direct"]["vm_steps"] == steps for row in samples),
            f"{name}: inconsistent VM step count across runs")
    diag = parse_diagnostics_lenient(stderr, mode)
    total_native_steps = (diag.get("steps", 0) + diag.get("call_steps", 0) +
                          diag.get("iter_steps", 0) + diag.get("body_steps", 0))
    # The profile counts warmups, whereas the timed VM counter excludes them.
    total_vm_steps = steps * (count + warmups) / count
    native_pct = 100.0 * total_native_steps / total_vm_steps if total_vm_steps > 0 else 0.0
    cpu = {k: median(row[k]["cpu_ms"] / count for row in samples) for k in programs}
    wall = {k: median(row[k]["wall_ms"] / count for row in samples) for k in programs}
    ratios = {k: cpu["direct"] / cpu[k] for k in programs if k != "direct"}
    gc_med = median(row["direct"]["collections"] for row in samples)
    gc_units_med = median(row["direct"]["gc_units"] for row in samples)
    print(f"{name:17s} " + " ".join(f"{k}={ms:.3f}ms" for k, ms in cpu.items()) +
          f" | native={native_pct:.1f}% code={diag['code_bytes']}B sites={diag['sites_hot']}/{diag['sites_capacity']}"
          f"(drop={diag['sites_dropped']}) gc={int(gc_med)} rss={rss}KiB", flush=True)
    result = dict(
        source=source_identity(entry),
        checksum=entry["checksum"],
        count=count,
        vm_steps=steps,
        cpu_ms=cpu,
        wall_ms=wall,
        ratios=ratios,
        collections=gc_med,
        gc_units=gc_units_med,
        native_pct=native_pct,
        rss_kib=rss,
        diagnostics=diag,
        rounds=samples,
    )
    if memory:
        # Match process-level samples without enabling Core profiling or
        # including smaps reads in any of the timed rounds.
        peaks = {}
        for key, (exe, mode) in programs.items():
            if mode in CRUBY_MODES:
                _, peaks[key] = cruby_sample(exe, mode, entry, count, warmups, memory=True)
            else:
                _, stderr, peaks[key] = core_sample(exe, mode, entry, count, memory=True, cold=cold)
                require(not stderr, f"{name} {key}: unexpected stderr {stderr[:240]!r}")
        result["private_peak_kib"] = peaks
    if "previous" in programs:
        exe, mode = programs["previous"]
        _, stderr, _ = core_sample(exe, mode, entry, count, profile=True, cold=cold)
        result["previous_diagnostics"] = parse_diagnostics_lenient(stderr, mode)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", type=Path, required=True, help="Release build with RB_ENABLE_JIT=ON")
    parser.add_argument("--reference", type=Path, help="Matched Release build with RB_ENABLE_JIT=OFF")
    parser.add_argument("--previous", type=Path, help="Previous build with a direct backend")
    parser.add_argument("--cold", action="store_true", help="Measure the first invocation without warmups")
    parser.add_argument("--cruby", type=Path, help="CRuby executable for the selected modes")
    parser.add_argument("--cruby-modes", nargs="+", choices=CRUBY_MODES,
                        help="Check and time each requested mode separately (default: interpreter)")
    parser.add_argument("--private-memory", action="store_true",
                        help="Sample private resident memory for each mode in a separate Linux process")
    parser.add_argument("--rounds", type=int, default=8)
    parser.add_argument("--workloads", nargs="+", help="Select real workloads or the shared records benchmark")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    require(args.rounds > 0 and not args.out.exists(), "check rounds and unused output path")
    exe_steady = binary(args.candidate / "ruby-steady")
    exe_cli = binary(args.candidate / "ruby-core")
    default_ruby = Path.home() / ".rbenv/versions/4.0.10/bin/ruby"
    cruby_exe = binary(args.cruby or default_ruby) if args.cruby or args.cruby_modes or default_ruby.exists() else None
    modes = args.cruby_modes or ["interpreter"]
    require(len(set(modes)) == len(modes), "duplicate CRuby mode")
    programs = {"idle": (exe_steady, "idle"), "direct": (exe_steady, "direct")}
    if args.reference:
        programs["reference"] = (binary(args.reference / "ruby-steady"), "idle")
    if args.previous:
        programs["previous"] = (binary(args.previous / "ruby-steady"), "direct")
    identity = {}
    if cruby_exe:
        identity = cruby_identity(cruby_exe, modes)
        for mode in modes:
            programs["cruby" if mode == "interpreter" else mode] = (cruby_exe, mode)
            print(identity[mode]["description"], flush=True)

    selected = [dict(w) for w in REAL_WORKLOADS if not args.workloads or w["name"] in args.workloads]
    if args.workloads and "records" in args.workloads:
        selected.append(dict(name="records", count=2, **load_manifest()["workloads"]["records"]))
    if args.workloads:
        for name in args.workloads:
            if name in EXTRA_WORKLOADS:
                selected.append(dict(EXTRA_WORKLOADS[name]))
    if args.workloads:
        require(len(selected) == len(args.workloads), "unknown or duplicate workload")
    for entry in selected:
        checksum = discover_checksum(exe_cli, cruby_exe, entry)
        require(entry.get("checksum", checksum) == checksum, f"{entry['name']}: manifest checksum mismatch")
        entry["checksum"] = checksum

    hashes = {key: digest(exe) for key, (exe, _) in programs.items()}
    results = {entry["name"]: measure_real(entry, programs, args.rounds, args.cold, args.private_memory)
               for entry in selected}
    require(all(digest(exe) == hashes[key] for key, (exe, _) in programs.items()), "benchmark binary changed")
    means = {k: math.exp(sum(math.log(r["ratios"][k]) for r in results.values()) / len(results))
             for k in programs if k != "direct"}
    print("real geometric means", *(f"direct/{k}={r:.3f}x" for k, r in means.items()), flush=True)
    if cruby_exe:
        require(cruby_identity(cruby_exe, modes) == identity, "CRuby runtime changed during measurement")
    write_json(dict(suite="real", cold=args.cold, sha256=hashes, cruby=identity,
                    workloads=results, geometric_means=means), args.out)


if __name__ == "__main__":
    main()
