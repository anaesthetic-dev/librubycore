#!/usr/bin/env python3
"""Check Ruby Core workload and result contracts without using timing as a test."""

import argparse
import hashlib
import json
import math
from pathlib import Path, PurePosixPath
import platform
import re
import subprocess
import sys

BENCH = Path(__file__).resolve().parent
MANIFEST = BENCH / "workloads.json"
SCHEMA = 1
DECIMAL = re.compile(r"[0-9]+(?:\.[0-9]+)?")
INTEGER = re.compile(r"-?(?:0|[1-9][0-9]*)")
WALL = ("compile_ms", "setup_ms", "wall_ms")
COMMON = ("cpu_ms", "vm_steps", "collections", "gc_units")
LINUX = ("user_ms", "sys_ms", "ru_nivcsw", "ru_minflt", "ru_majflt")
COUNT = {"vm_steps", "collections", "gc_units", "thread_cycles", "ru_nivcsw", "ru_minflt", "ru_majflt"}


class ContractError(ValueError):
    """A workload, sample or baseline does not match the measurement contract."""


def require(condition, reason):
    if not condition:
        raise ContractError(reason)


def digest(path):
    with Path(path).open("rb") as stream:
        result = hashlib.sha256()
        for block in iter(lambda: stream.read(65536), b""):
            result.update(block)
    return result.hexdigest()


def read_json(path):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            require(key not in result, f"{path.name}: duplicate key {key!r}")
            result[key] = value
        return result

    def reject(token):
        raise ContractError(f"{path.name}: non-finite token {token!r}")

    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique, parse_constant=reject)


def write_json(data, path=None):
    payload = json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False) + "\n"
    if path is None:
        sys.stdout.write(payload)
    else:
        with path.open("x", encoding="utf-8", newline="\n") as stream:
            stream.write(payload)


def load_manifest(path=MANIFEST):
    manifest = read_json(path)
    require(isinstance(manifest, dict) and manifest.get("schema") == SCHEMA
            and type(manifest.get("schema")) is int, "unsupported workload manifest schema")
    require(type(manifest.get("warmups")) is int and manifest["warmups"] == 2,
            "existing drivers require exactly two warmups")
    entries = manifest["workloads"]
    require(isinstance(entries, dict) and entries, "empty or invalid workload inventory")
    for name, entry in entries.items():
        require(re.fullmatch(r"[a-z_][a-z_0-9]*", name) is not None, f"invalid workload id {name!r}")
        require(isinstance(entry, dict) and set(entry) in (
            {"source", "checksum", "marker"}, {"source", "checksum", "marker", "lua_source", "lua_marker"}
        ), f"{name}: invalid workload fields")
        require(type(entry["checksum"]) is int and -(1 << 63) <= entry["checksum"] < 1 << 63,
                f"{name}: checksum must fit int64")
        for source_key, marker_key, extension in (
            ("source", "marker", ".rb"), ("lua_source", "lua_marker", ".lua")
        ):
            if source_key not in entry:
                continue
            value, marker = entry[source_key], entry[marker_key]
            require(isinstance(value, str) and re.fullmatch(r"[A-Za-z0-9_./-]+", value) is not None,
                    f"{name}: invalid {source_key}")
            rel = PurePosixPath(value)
            require(not rel.is_absolute() and ".." not in rel.parts and rel.suffix == extension
                    and rel.as_posix() == value, f"{name}: {source_key} must be a relative {extension} file")
            valid_marker = isinstance(marker, str) and bool(marker) and marker.isascii() and marker.isprintable()
            require(valid_marker or (marker is None and marker_key == "marker"), f"{name}: invalid body marker")
    for names, needs_marker in ((manifest["primary"], True), (manifest["linux_cli"], False),
                                (manifest["windows_default"]["cli"], False),
                                (manifest["windows_default"]["steady"], True)):
        require(isinstance(names, list) and bool(names) and all(isinstance(name, str) and name in entries
                for name in names) and len(set(names)) == len(names), "invalid or repeated workload order")
        require(not needs_marker or all(entries[name]["marker"] for name in names), "steady needs a body marker")
    require(all("lua_source" in entries[name] for name in manifest["primary"]), "primary needs both languages")
    return manifest


def source_identity(entry, base=BENCH):
    """Fingerprint authored inputs. Validate the C and reference body-split invariant."""
    result = dict(entry)
    for source_key, marker_key in (("source", "marker"), ("lua_source", "lua_marker")):
        if source_key not in entry:
            continue
        file = base / entry[source_key]
        marker = entry[marker_key]
        data = file.read_bytes()
        require(bool(data) and b"\0" not in data, f"{entry[source_key]}: empty source or NUL")
        if marker is not None:
            matches = sum(line.startswith(marker.encode("ascii")) for line in data.splitlines())
            require(matches == 1, f"{entry[source_key]}: expected one line starting with {marker!r}, found {matches}")
        result[f"{source_key}_sha256"] = hashlib.sha256(data).hexdigest()
    return result


def parse_cli(stdout, want):
    expected = str(want).encode("ascii")
    require(stdout in (expected + b"\n", expected + b"\r\n"), f"CLI checksum: expected {want}, got {stdout[:160]!r}")
    return {"checksum": want}


def parse_steady(stdout, want, iterations, warmups, clock):
    clocks = {"linux-thread": (*COMMON, *LINUX), "windows-thread": (*COMMON, "thread_cycles"),
              "reference-wall": ()}
    require(clock in clocks, f"unknown clock scope {clock!r}")
    line = re.fullmatch(rb"([ -~]+)\r?\n", stdout)
    require(line is not None, "steady output must be one ASCII timing line")
    fields = {}
    for field in line[1].decode("ascii").split(" "):
        key, eq, value = field.partition("=")
        require(bool(eq) and key not in fields and bool(value), f"invalid or duplicate timing field {field!r}")
        fields[key] = value
    expected = {"checksum": want, "iterations": iterations, "warmups": warmups}
    measurements = (*WALL, *clocks[clock])
    require(set(fields) == set(expected) | set(measurements),
            f"{clock}: missing or unexpected fields ({', '.join(sorted(fields))})")
    for key, wanted in expected.items():
        require(INTEGER.fullmatch(fields[key]) and int(fields[key]) == wanted, f"{key}: expected {wanted}")
    result = dict(expected)
    for key in measurements:
        raw = fields[key]
        if key in COUNT:
            require(raw.isascii() and raw.isdecimal() and len(raw) <= 20 and int(raw) < 1 << 64,
                    f"{key}: invalid counter")
            result[key] = int(raw)
        else:
            require(DECIMAL.fullmatch(raw) and len(raw) <= 32, f"{key}: invalid ms")
            result[key] = float(raw)
            require(math.isfinite(result[key]), f"{key}: non-finite ms")
    # Low resolution thread clocks can report zero CPU in a smoke test.
    # Timing comparisons have a separate minimum-CPU gate.
    require(result["wall_ms"] > 0, "wall clock did not advance")
    return result


def checked_child(argv, timeout):
    process = subprocess.run(argv, capture_output=True, timeout=timeout, check=False)
    require(process.returncode == 0 and not process.stderr,
            f"{Path(argv[0]).name}: exit={process.returncode}, stderr={process.stderr[:240]!r}")
    return process.stdout


def binary(path):
    path = path.resolve(strict=True)
    require(path.is_file(), f"not an executable file: {path}")
    return path


def smoke(args):
    manifest = load_manifest()
    names = args.workloads or manifest["primary"]
    require(len(names) == len(set(names)), "duplicate workload")
    cli, steady = binary(args.cli), binary(args.steady)
    system = platform.system()
    clocks = {"Linux": "linux-thread", "Windows": "windows-thread"}
    require(system in clocks, "ruby-steady smoke is supported on Linux and Windows")
    clock = clocks[system]
    binaries = {"cli": digest(cli), "steady": digest(steady)}
    result = {"schema": SCHEMA, "kind": "smoke", "system": system, "machine": platform.machine(),
              "cli_scope": "full-process-checksum-only", "steady_clock": clock,
              "binaries_sha256": binaries, "manifest_sha256": digest(MANIFEST), "workloads": {}}
    for name in names:
        entry = manifest["workloads"][name]
        identity = source_identity(entry)
        require(identity["marker"] is not None, f"{name} does not support steady")
        source, want = BENCH / identity["source"], identity["checksum"]
        cold = parse_cli(checked_child([cli, source], 60), want)
        line = checked_child([steady, source, identity["marker"], str(want), "1"], 60)
        hot = parse_steady(line, want, 1, manifest["warmups"], clock)
        require(identity == source_identity(entry), f"{name}: source changed during the check")
        result["workloads"][name] = {"input": identity, "cli": cold, "steady": hot}
    require(binaries == {"cli": digest(cli), "steady": digest(steady)} and
            result["manifest_sha256"] == digest(MANIFEST), "input changed during the check")
    write_json(result, args.out)


def main():
    try:
        manifest = load_manifest()
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--cli", type=Path, required=True, help="path to ruby-core[.exe]")
        parser.add_argument("--steady", type=Path, required=True, help="path to uninstrumented ruby-steady[.exe]")
        parser.add_argument("--workloads", nargs="+", choices=tuple(
            name for name, entry in manifest["workloads"].items() if entry["marker"]))
        parser.add_argument("--out", type=Path, help="write a new JSON file instead of stdout")
        smoke(parser.parse_args())
    except (OSError, ValueError, TypeError, KeyError, subprocess.TimeoutExpired) as error:
        raise SystemExit(f"benchmark contract: {error}") from error


if __name__ == "__main__":
    main()
