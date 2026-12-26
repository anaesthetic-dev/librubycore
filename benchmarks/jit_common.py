"""Shared helpers for the Linux JIT comparisons."""
import os
from pathlib import Path
import resource
import subprocess
import time

from benchmark_contract import BENCH, checked_child, parse_steady, require


def order(keys, index):
    offset = index // 2 % len(keys)
    rotated = keys[offset:] + keys[:offset]
    return rotated[::-1] if index % 2 else rotated


def environment(mode):
    env = os.environ.copy()
    for key in ("RB_JIT", "RB_JIT_CODE_LIMIT", "RB_JIT_PROFILE"):
        env.pop(key, None)
    if mode in ("direct", "copy"):
        env["RB_JIT"] = mode
    if mode == "counting":
        env["RB_JIT_PROFILE"] = "1"
    return env


def startup(programs):
    rows = []
    for i in range(32):
        row = {}
        for key in order(("reference", "idle"), i):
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


def core_sample(program, mode, entry, count, *, cold=False, profile=False, memory=False, limit=None):
    args = [program, BENCH / entry["source"], entry["marker"], str(entry["checksum"]), str(count)]
    if cold:
        args.append("--cold")
    env = environment(mode)
    if limit is not None:
        env["RB_JIT_CODE_LIMIT"] = str(limit)
    if profile:
        env["RB_JIT_PROFILE"] = "1"
    with subprocess.Popen(args, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            peak = private_peak(child, program) if memory else None
            stdout, stderr = child.communicate(timeout=120)
        except BaseException:
            child.kill()
            raise
    require(child.returncode == 0, f"{mode} failed: {stderr[:240]!r}")
    result = parse_steady(stdout, entry["checksum"], count, 0 if cold else 2, "linux-thread")
    require(result["cpu_ms"] > 0, "invalid CPU window")
    return result, stderr, peak


def lua_sample(program, mode, entry, count):
    expected = entry["checksum"]
    raw = checked_child([program, "-j" + mode, BENCH / "luajit-steady.lua",
                         BENCH / entry["lua_source"], entry["lua_marker"], str(expected),
                         str(count), mode, str(time.CLOCK_THREAD_CPUTIME_ID),
                         str(time.CLOCK_MONOTONIC)], 120)
    checksum, iterations, cpu, wall = raw.split()
    require((int(checksum), int(iterations)) == (expected, count), "invalid LuaJIT result")
    return dict(checksum=expected, iterations=count, warmups=2, cpu_ms=float(cpu), wall_ms=float(wall))
