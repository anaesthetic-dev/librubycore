"""V10 live evaluation: head-to-head shootout of GBDT vs QAT INT8 MLP vs V9/V8/Rule/JIT.

Evaluates on disjoint validation families, holdout test families, AND all 8 unseen
real Ruby workloads in BOTH cold (count=1, warmup=0) and warm/steady (warmup=2) regimes.
"""
import argparse
import json
import os
from pathlib import Path
from statistics import geometric_mean, median
import subprocess
import tempfile
import time

from group import batch as v9_batch, ordered
from lab import measure, run, save
from v10 import (
    ADMIT_ACTIONS, COUNTERS, FB_ACTIONS, parse_trace,
    predict_gbdt_admit, predict_gbdt_fb, predict_mlp_admit, predict_mlp_fb,
    records, verify_v10,
)
from v10_cases import program

POLICIES = ("base", "v8-model", "v9-model", "v9-reuse", "v10-rule", "v10-shadow", "v10-gbdt", "v10-mlp")
REAL_SPECS = (
    ("ast_eval", "real/ast_eval.rb", "# timed", 216457, 3),
    ("event_fiber", "real/event_fiber.rb", "# timed", 743347, 3),
    ("gc_churn", "real/gc_churn.rb", "# timed", 922181, 2),
    ("json_tree", "real/json_tree.rb", "# timed", 198929, 3),
    ("middleware_stack", "real/middleware_stack.rb", "# timed", 794150, 3),
    ("model_hydrate", "real/model_hydrate.rb", "# timed", 436785, 3),
    ("model_hydrate_hard", "real/model_hydrate_hard.rb", "# timed", 514050, 2),
    ("records", "lua_compare/records.rb", "checksum = 0", 165370, 2),
)


def summarize_paired(rows, candidate, refs=("base", "v8-model", "v9-model", "v9-reuse", "v10-rule", "v10-shadow")):
    out = {}
    for ref in refs:
        if ref == candidate:
            continue
        ratios = [
            median(c / b for c, b in zip(r["times"][candidate], r["times"][ref], strict=True))
            for r in rows
        ]
        out[ref] = dict(
            ratio=geometric_mean(ratios),
            saved_pct=100.0 * (1.0 - geometric_mean(ratios)),
            n=len(rows),
            wins=sum(x < 1.0 for x in ratios),
        )
    return out


def timed_cold_batch(build, path, row, policies=POLICIES, rounds=8, real_case=False):
    seq = list(ordered(policies, rounds, 10501 + row["index"]))
    times = {p: [] for p in policies}
    counters = {}
    block = 2 * len(policies) if real_case else len(seq)
    for start in range(0, len(seq), block):
        chunk = seq[start:start + block]
        same_layout = {}
        for mode, sample in zip(chunk, v9_batch(build, path, row, chunk), strict=True):
            times[mode].append(sample["cpu_ms"])
            counters.setdefault(mode, {k: sample[k] for k in COUNTERS})
            sig = [sample[k] for k in ("code_bytes", "native", "exits", "helpers")]
            if sig != same_layout.setdefault(mode, sig):
                raise ValueError(f"unstable {mode} on {row['family']}#{row['index']}")
        if "base" in same_layout and "v10-shadow" in same_layout:
            if same_layout["base"] != same_layout["v10-shadow"]:
                raise ValueError(f"v10-shadow altered execution on {row['family']}#{row['index']}")
    return dict(
        index=row["index"],
        family=row["family"],
        archetype=row.get("archetype", "real"),
        lifetime=row["lifetime"],
        times=times,
        counters=counters,
    )


def timed_real_warm(build, path, spec, policies=POLICIES, rounds=8):
    """Measure steady-state (warmup=2) via tightly paired --batch-warm blocks."""
    name, _, marker, cksum, count = spec
    steady = str(Path(build) / "ruby-steady")
    seq = list(ordered(policies, rounds, 10889 + sum(map(ord, name))))
    times = {p: [] for p in policies}
    counters = {}
    vm_steps = None
    block = 2 * len(policies)
    for start in range(0, len(seq), block):
        chunk = seq[start:start + block]
        env = {k: v for k, v in os.environ.items() if not k.startswith(("RB_JIT", "RB_NEURAL"))}
        env.update(RB_JIT="direct", RB_NEURAL="base")
        p = subprocess.run(
            [steady, str(path), marker, str(cksum), str(count), "--batch-warm", *chunk],
            capture_output=True, text=True, env=env, check=True, timeout=180,
        )
        parts = p.stdout.split("checksum=")
        if parts[0] or len(parts) != 1 + len(chunk):
            raise ValueError(f"incomplete warm batch on {name}: got {len(parts) - 1}")
        same_layout = {}
        for mode, body in zip(chunk, parts[1:], strict=True):
            m = {
                k: float(v) if "." in v else int(v)
                for k, v in (tok.split("=", 1) for tok in ("checksum=" + body).split() if "=" in tok)
            }
            if m["checksum"] != cksum or m["iterations"] != count:
                raise ValueError(f"invalid warm sample {mode} on {name}")
            if vm_steps is None:
                vm_steps = m["vm_steps"]
            elif m["vm_steps"] != vm_steps:
                raise ValueError(f"warm vm_steps mismatch {mode} on {name}")
            times[mode].append(m["cpu_ms"] / count)
            counters.setdefault(mode, {k: m[k] for k in COUNTERS})
            sig = [m[k] for k in ("code_bytes", "native", "exits", "helpers")]
            if sig != same_layout.setdefault(mode, sig):
                raise ValueError(f"unstable warm {mode} on {name}")
        if "base" in same_layout and "v10-shadow" in same_layout:
            if same_layout["base"] != same_layout["v10-shadow"]:
                raise ValueError(f"warm v10-shadow altered execution on {name}")
    return dict(
        index=0, family=name, archetype="real_warm", lifetime="warm",
        times=times, counters=counters,
    )


def eval_real(build, rounds=8):
    bench_root = Path(__file__).resolve().parents[1]
    cold_rows, warm_rows = [], []
    for i, spec in enumerate(REAL_SPECS):
        name, rel, marker, cksum, _ = spec
        path = bench_root / rel
        res = run([Path(build) / "ruby-steady", path, marker, str(cksum), "1", "--cold"])
        stats = dict(tok.split("=", 1) for tok in res.stdout.split() if "=" in tok)
        row = dict(
            index=i, family=name, archetype="real_cold", lifetime="cold",
            marker=marker, count=1, checksum=cksum, steps=int(stats["vm_steps"]),
        )
        cold_rows.append(timed_cold_batch(build, path, row, rounds=rounds, real_case=True))
        warm_rows.append(timed_real_warm(build, path, spec, rounds=rounds))
    return cold_rows, warm_rows


def check(build, root, goal, rounds=8, include_holdout=True, include_real=True):
    root = Path(root)
    folder = root / f"gen-{goal:06}"
    models = json.loads((folder / "v10_models.json").read_text())
    speeds = verify_v10(build, folder)

    val_rows = list(records(root, goal, "validation"))
    test_rows = list(records(root, goal, "test")) if include_holdout else []
    # Keep panel crisp and balanced across all 6 validation families
    val_panel = val_rows[:36]
    test_panel = test_rows[:36] if include_holdout else []

    t0 = time.monotonic()
    val_results, test_results, debug = [], [], {}
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "sample.rb"
        for r in val_panel:
            path.write_text(r["source"])
            sample = timed_cold_batch(build, path, r, rounds=rounds)
            val_results.append(sample)
            # Live Python <-> C parity check on both GBDT and MLP logs!
            for tag, a_fn, f_fn, a_key, f_key in (
                ("gbdt", predict_gbdt_admit, predict_gbdt_fb, "gbdt_admit", "gbdt_fb"),
                ("mlp", predict_mlp_admit, predict_mlp_fb, "mlp_admit", "mlp_fb"),
            ):
                m, log = measure(build, path, r["checksum"], r["count"], f"v10-log-{tag}")
                if m["vm_steps"] != r["steps"]:
                    raise ValueError(f"live {tag} vm_steps mismatch on {r['index']}")
                admits, fbs = parse_trace(log)
                for a in admits:
                    if a_fn(models[a_key], a["x"]) != (a["action"], a["scores"]):
                        raise ValueError(f"live {tag} admit parity mismatch on {r['index']}")
                for fb in fbs:
                    if f_fn(models[f_key], fb["f"]) != (fb["action"], fb["scores"]):
                        raise ValueError(f"live {tag} fb parity mismatch on {r['index']}")
                if tag == "gbdt":
                    debug[str(r["index"])] = dict(
                        family=r["family"], archetype=r["archetype"], lifetime=r["lifetime"],
                        checksum=r["checksum"], steps=r["steps"],
                        admits=admits, fbs=fbs,
                    )
        for r in test_panel:
            path.write_text(r["source"])
            test_results.append(timed_cold_batch(build, path, r, rounds=rounds))

    real_cold, real_warm = eval_real(build, rounds=rounds) if include_real else ([], [])
    save(folder / "debug.json", debug)
    out = dict(
        goal=goal,
        cpu_ns=speeds,
        val_n=len(val_results),
        test_n=len(test_results),
        val_rows=val_results,
        test_rows=test_results,
        real_cold=real_cold,
        real_warm=real_warm,
        summary=dict(
            val_gbdt=summarize_paired(val_results, "v10-gbdt") if val_results else {},
            val_mlp=summarize_paired(val_results, "v10-mlp") if val_results else {},
            val_rule=summarize_paired(val_results, "v10-rule") if val_results else {},
            test_gbdt=summarize_paired(test_results, "v10-gbdt") if test_results else {},
            test_mlp=summarize_paired(test_results, "v10-mlp") if test_results else {},
            test_rule=summarize_paired(test_results, "v10-rule") if test_results else {},
            real_cold_gbdt=summarize_paired(real_cold, "v10-gbdt") if real_cold else {},
            real_cold_mlp=summarize_paired(real_cold, "v10-mlp") if real_cold else {},
            real_cold_rule=summarize_paired(real_cold, "v10-rule") if real_cold else {},
            real_warm_gbdt=summarize_paired(real_warm, "v10-gbdt") if real_warm else {},
            real_warm_mlp=summarize_paired(real_warm, "v10-mlp") if real_warm else {},
            real_warm_rule=summarize_paired(real_warm, "v10-rule") if real_warm else {},
        ),
        seconds=round(time.monotonic() - t0, 2),
    )
    save(folder / "live.json", out)
    print(
        f"v10_live goal={goal} val={len(val_results)} test={len(test_results)} "
        f"real={len(real_cold)} ns={speeds}",
        flush=True,
    )
    return out


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build", type=Path)
    cli.add_argument("root", type=Path)
    cli.add_argument("goal", type=int)
    cli.add_argument("--rounds", type=int, default=8)
    cli.add_argument("--no-holdout", action="store_true")
    cli.add_argument("--no-real", action="store_true")
    a = cli.parse_args()
    os.sched_setaffinity(0, {min(os.sched_getaffinity(0))})
    check(a.build, a.root, a.goal, rounds=a.rounds,
          include_holdout=not a.no_holdout, include_real=not a.no_real)
