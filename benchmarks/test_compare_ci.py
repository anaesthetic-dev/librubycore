from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch

from benchmark_contract import BENCH, ContractError, load_manifest, read_json, write_json
from compare_ci import quick, verified, workloads


class ComparisonTests(unittest.TestCase):
    def test_select_only_supported_workloads(self):
        manifest = load_manifest()
        self.assertEqual(workloads(manifest, "cli", "all"), manifest["linux_cli"])
        self.assertEqual(workloads(manifest, "steady-verified", "primary"), manifest["primary"])
        self.assertEqual(workloads(manifest, "mruby", "wide calls"), ["wide", "calls"])
        self.assertEqual(workloads(manifest, "interpreters", "all"), workloads(manifest, "steady", "all"))
        for mode, names in (("cli-verified", "wide"), ("mruby", "sort"), ("steady", "wide wide"),
                            ("cli", " "), ("steady", "../x")):
            with self.subTest(mode=mode, names=names), self.assertRaises(ContractError):
                workloads(manifest, mode, names)

    def test_three_engines_rotate_and_normalize_different_batch_sizes(self):
        driver = runpy.run_path(str(BENCH / "compare-mruby.py"))
        compare = driver["compare_workload"]
        engines = {"core": ["A"], "mruby": ["B"], "cruby": ["C"]}
        seen = []

        def sample(command, want, count, warmups, clock, cpu):
            arm = command[0]
            seen.append(arm)
            self.assertEqual(command[-2:], [str(want), str(count)])
            self.assertEqual(clock, "linux-thread" if arm == "A" else "reference-wall")
            duration = {"A": 10, "B": 20, "C": 2}[arm] * count
            return {"wall_ms": duration, "cpu_ms": duration, "proc_wall_ms": duration,
                    "proc_cpu_ms": duration / (1.3 if arm == "C" else 1)}

        with patch.dict(compare.__globals__, sample_steady=sample):
            row = compare(load_manifest()["workloads"]["wide"], engines, driver["TRIPLE_ORDER"],
                          6, 100, 2, 1, "linux-thread")
        orders = [r["order"] for r in row["rounds"]]
        self.assertEqual(set(orders), {"ABC", "ACB", "BAC", "BCA", "CAB", "CBA"})
        self.assertEqual("".join(seen), "ABC" + "".join(orders))
        self.assertEqual([row[key + "_iterations"] for key in engines], [10, 5, 50])
        self.assertEqual(row["core_over_mruby_wall"], 0.5)
        self.assertEqual(row["core_over_cruby_wall"], 5)
        self.assertAlmostEqual(row["max_wall_over_cpu"], 1.3)

    def test_quick_excludes_calibration_and_marks_contention(self):
        binaries = {"A": BENCH / "linux-perf.py", "B": BENCH / "compare_ci.py"}
        order = []

        def sample(path, mode, name, iterations, cpu):
            order.append("A" if path == binaries["A"] else "B")
            ms = 500 if len(order) <= 2 else (100 if order[-1] == "A" else 75)
            return {"cpu_ms": ms, "wall_ms": ms * 1.2}, ""

        with tempfile.TemporaryDirectory() as temp:
            entry = load_manifest()["workloads"]["calls"]
            row = quick(sample, "cli", "calls", entry, binaries, 1, Path(temp))
            self.assertEqual("".join(order), "AB" + "AB" + "BA" + "BA" + "AB")
            self.assertIn("100.00 | 75.00 | -25.00%", row)
            self.assertIn("noisy", row)
            data = read_json(Path(temp) / "quick-calls.json")
            self.assertEqual([pair["order"] for pair in data["pairs"]], ["AB", "BA", "BA", "AB"])

    def test_verified_advances_only_from_eligible_windows(self):
        binaries = {"A": Path("build-A/ruby-core"), "B": Path("build-B/ruby-core")}
        for statuses in (["inconclusive"], ["repeat_baseline"], ["baseline", "no_confirmed_gain"],
                         ["baseline", "meets_first_window", "meets_first_window"]):
            with self.subTest(statuses=statuses), tempfile.TemporaryDirectory() as temp:
                out = Path(temp)
                pending = iter(statuses)

                def run(cmd, check):
                    self.assertTrue(check)
                    self.assertEqual(cmd[cmd.index("--cli") + 1], binaries["A"])
                    dest = cmd[cmd.index("--out") + 1]
                    if dest.name == "calls-aa":
                        self.assertNotIn("--candidate", cmd)
                    else:
                        self.assertEqual(cmd[cmd.index("--candidate") + 1], binaries["B"])
                        self.assertEqual(cmd[cmd.index("--baseline-summary") + 1],
                                         out / "calls-aa/cli-summary.json")
                    dest.mkdir()
                    status = next(pending)
                    record = {"status": status, "valid_pairs": 0 if status == "inconclusive" else 8}
                    for key in ("wall_ms", "cpu_ms"):
                        record.update({key + "_A": [10], key + "_B": [9], key + "_paired": {"median_pct": -10}})
                    write_json({"calls": record}, dest / "cli-summary.json")

                with patch("compare_ci.subprocess.run", side_effect=run):
                    rows = list(verified("cli", "calls", binaries, [], out))
                self.assertEqual(len(rows), len(statuses))
                self.assertIn(statuses[-1], rows[-1])


if __name__ == "__main__":
    unittest.main()
