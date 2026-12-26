import copy
import json
from pathlib import Path
import tempfile
import unittest

from benchmark_contract import (
    BENCH, ContractError, digest, load_manifest, parse_cli, parse_steady, read_json, source_identity, write_json,
)
from verified_linux import matched_baseline, require_accepted_aa, verify_runner

BASIC = ("checksum=245382 iterations=1 warmups=2 compile_ms=0.002 setup_ms=0.001 "
         "wall_ms=1.250")
COUNTERS = " cpu_ms=1.000 vm_steps=9007199254741009 collections=2 gc_units=3"
LINUX = " user_ms=1.000 sys_ms=0.000 ru_nivcsw=0 ru_minflt=1 ru_majflt=0"
WINDOWS = " thread_cycles=220325"
NAME = "numeric_while"


class SampleTests(unittest.TestCase):
    def steady(self, line, clock="linux-thread", end="\n"):
        return parse_steady((line + end).encode("ascii"), 245382, 1, 2, clock)

    def test_cli_exact_checksum_and_lf_or_crlf(self):
        for newline in (b"\n", b"\r\n"):
            self.assertEqual(parse_cli(b"245382" + newline, 245382), {"checksum": 245382})
        for bad in (b"245382", b"+245382\n", b"245382\n\n", b"245382 \n", b"269037\n"):
            with self.subTest(bad=bad), self.assertRaises(ContractError):
                parse_cli(bad, 245382)

    def test_native_and_reference_records(self):
        record = self.steady(BASIC + COUNTERS + LINUX)
        self.assertEqual(record["vm_steps"], 9007199254741009)
        self.assertNotIn("thread_cycles", record)
        record = self.steady(BASIC + COUNTERS.replace("1.000", "0.000") + WINDOWS, "windows-thread", "\r\n")
        self.assertEqual(record["cpu_ms"], 0.0)
        self.assertEqual(record["thread_cycles"], 220325)
        self.assertNotIn("ru_nivcsw", record)
        record = self.steady(BASIC, "reference-wall")
        self.assertNotIn("cpu_ms", record)

    def test_first_call_is_separate_from_warmed_runs(self):
        line = (BASIC.replace("warmups=2", "warmups=0") + COUNTERS + LINUX + "\n").encode()
        self.assertEqual(parse_steady(line, 245382, 1, 0, "linux-thread")["warmups"], 0)
        with self.assertRaises(ContractError):
            parse_steady(line, 245382, 1, 2, "linux-thread")

    def test_malformed_record_is_not_a_valid_measurement(self):
        good = BASIC + COUNTERS + LINUX
        for bad in ("instrumented=1\n" + good, good + "\n" + good, good + " checksum=245382",
                    good + " extra=1", good.replace("warmups=2", "warmups=1"),
                    good.replace("iterations=1", "iterations=2"), good.replace("245382", "245383"),
                    good.replace("wall_ms=1.250", "wall_ms=0.000"), good.replace("compile_ms=0.002", "compile_ms=inf"),
                    good.replace("cpu_ms=1.000", "cpu_ms=NaN"), good.replace("cpu_ms=1.000", "cpu_ms=-1.0"),
                    good.replace("gc_units=3", "gc_units=3.1"),
                    good.replace("ru_minflt=1", "ru_minflt=18446744073709551616"),
                    good.removesuffix(" ru_majflt=0"), BASIC + COUNTERS + WINDOWS):
            with self.subTest(bad=bad), self.assertRaises(ContractError):
                self.steady(bad)


class ManifestTests(unittest.TestCase):
    def test_all_sources_markers_and_workload_order(self):
        manifest = load_manifest()
        self.assertEqual(manifest["primary"], [NAME, "numeric", "calls", "records"])
        for name, entry in manifest["workloads"].items():
            with self.subTest(name=name):
                identity = source_identity(entry)
                self.assertEqual(identity["source_sha256"], digest(BENCH / entry["source"]))
                if "lua_source" in entry:
                    self.assertEqual(identity["lua_source_sha256"], digest(BENCH / entry["lua_source"]))
        if (BENCH / "linux-perf.py").is_file():
            verify_runner(manifest)

    def test_drift_and_bad_input(self):
        manifest = load_manifest()
        with tempfile.TemporaryDirectory() as temp:
            dest = Path(temp)
            fake_runner = dest / "runner.py"
            fake_runner.write_text("WORKLOADS = {'numeric': ('bad.rb', 0, 'wrong')}\n", encoding="utf-8")
            with self.assertRaisesRegex(ContractError, "disagree"):
                verify_runner(manifest, fake_runner)
            source = dest / "fake.rb"
            source.write_text("checksum = 0\nchecksum = 0\n", encoding="ascii")
            with self.assertRaisesRegex(ContractError, "found 2"):
                source_identity({"source": source.name, "marker": "checksum = 0", "checksum": 0}, dest)
            bad = copy.deepcopy(manifest)
            bad["workloads"][NAME]["source"] = "../outside.rb"
            path = dest / "manifest.json"
            write_json(bad, path)
            with self.assertRaisesRegex(ContractError, "relative"):
                load_manifest(path)
            path.write_text('{"schema":1, "schema":2}', encoding="utf-8")
            with self.assertRaisesRegex(ContractError, "duplicate key"):
                read_json(path)


def aa():
    return {NAME: {"status": "baseline", "valid_pairs": 8, "iterations": 18,
                   "cpu_ms_paired": {"deltas_pct": [-0.3, -0.2, -0.1, 0, 0, 0.1, 0.2, 0.3],
                                     "median_pct": 0, "mad_pct": 0.15}}}


class BaselineTests(unittest.TestCase):
    def test_noise_and_insufficient_pairs(self):
        require_accepted_aa(aa(), [NAME])
        for key, value in (("status", "repeat_baseline"), ("valid_pairs", 7), ("iterations", 0),
                           ("cpu_ms_paired", {"deltas_pct": [3.0] * 8, "median_pct": 3.0, "mad_pct": 0}),
                           ("cpu_ms_paired", {"deltas_pct": [1e999] * 8, "median_pct": 0, "mad_pct": 0})):
            summary = aa()
            summary[NAME][key] = value
            with self.subTest(key=key, value=value), self.assertRaises(ContractError):
                require_accepted_aa(summary, [NAME])

    def test_requires_a_bound_same_input_summary(self):
        identity = {"schema": 1, "mode": "steady", "workload_order": [NAME],
                    "workloads": {NAME: {"checksum": 245382, "source_sha256": "a" * 64}},
                    "baseline_sha256": "b" * 64, "host": {"boot_id": "boot-a", "child_cpu": 1}}
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            summary = out / "steady-summary.json"
            write_json(aa(), summary)
            with self.assertRaisesRegex(ContractError, "no identity receipt"):
                matched_baseline(summary, identity)
            proof = out / "steady-identity.json"
            write_json({"schema": 1, "kind": "aa", "identity": identity, "summary_sha256": digest(summary)}, proof)
            self.assertEqual(matched_baseline(summary, identity), digest(summary))
            for key, value in (("host", {"boot_id": "boot-b"}), ("baseline_sha256", "c" * 64),
                               ("workloads", {NAME: {"checksum": 245382, "source_sha256": "c" * 64}})):
                changed = dict(identity, **{key: value})
                with self.subTest(key=key), self.assertRaisesRegex(ContractError, f"mismatch in {key}"):
                    matched_baseline(summary, changed)
            summary.write_text(json.dumps(aa()), encoding="utf-8")
            with self.assertRaisesRegex(ContractError, "summary changed"):
                matched_baseline(summary, identity)


if __name__ == "__main__":
    unittest.main()
