"""V11 Stage C scaling campaign: collect compositional training data, train frozen
cuts (200 -> 500 -> 1,000 -> 1,600), verify C==Python integer parity, and evaluate
both the locked synthetic holdout panel and all 8 unseen real Ruby workloads."""
import argparse
import json
import math
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from v11 import (
    collect_one, eval_panel, export_v11, predict_gbdt, run_batch,
    V11_ACTIONS, verify_v11,
)
from v11_cases import program, TEST_FAMILIES, TRAIN_FAMILIES
from v11_train import extract_dataset, train_gbdt

REAL_WORKLOADS = (
    ("ast_eval",           "real/ast_eval.rb",           "# timed",      3),
    ("event_fiber",        "real/event_fiber.rb",        "# timed",      3),
    ("gc_churn",           "real/gc_churn.rb",           "# timed",      2),
    ("json_tree",          "real/json_tree.rb",          "# timed",      3),
    ("middleware_stack",   "real/middleware_stack.rb",   "# timed",      3),
    ("model_hydrate",      "real/model_hydrate.rb",      "# timed",      3),
    ("model_hydrate_hard", "real/model_hydrate_hard.rb", "# timed",      2),
    ("records",            "lua_compare/records.rb",     "checksum = 0", 3),
)


def build_with_header(repo, build_dir, header_path, lto=True):
    cmd = [
        "cmake", "-S", str(repo), "-B", str(build_dir),
        "-DRB_ENABLE_JIT=ON", "-DRB_JIT_NEURAL=ON", "-DRB_BUILD_TOOLS=ON",
        "-DRB_BUILD_TESTS=OFF", "-DCMAKE_BUILD_TYPE=Release",
        f"-DRB_ENABLE_LTO={'ON' if lto else 'OFF'}",
        f"-DRB_NEURAL_WEIGHTS={Path(header_path).resolve()}",
    ]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
    subprocess.run(
        ["cmake", "--build", str(build_dir), "--target", "ruby-core", "ruby-steady", "-j4"],
        check=True, stdout=subprocess.DEVNULL,
    )


def eval_real(repo, build_dir, policies, rounds=16):
    steady = str(Path(build_dir) / "ruby-steady")
    cli = str(Path(build_dir) / "ruby-core")
    chks = {}
    for name, rel, _, _ in REAL_WORKLOADS:
        env = {k: v for k, v in os.environ.items() if not k.startswith(("RB_JIT", "RB_NEURAL"))}
        env["RB_JIT"] = "off"
        chks[name] = subprocess.check_output(
            [cli, str(Path(repo) / "benchmarks" / rel)], env=env, text=True
        ).strip().splitlines()[-1].strip()

    res = {}
    for mode_label, warm in (("warm", True), ("cold", False)):
        table = {p: {} for p in policies}
        for name, rel, marker, count in REAL_WORKLOADS:
            path = str(Path(repo) / "benchmarks" / rel)
            for pol in policies:
                seq = []
                for r in range(rounds):
                    seq.extend(["", pol] if r % 2 == 0 else [pol, ""])
                samples = run_batch(build_dir, path, marker, chks[name], count, seq, warm=warm)
                steps = {s["vm_steps"] for s in samples}
                assert len(steps) == 1, f"vm_steps mismatch on {name}/{pol}: {steps}"
                ratios = []
                for r in range(rounds):
                    a, b = samples[2 * r]["cpu_ms"], samples[2 * r + 1]["cpu_ms"]
                    base_t, pol_t = (a, b) if r % 2 == 0 else (b, a)
                    ratios.append(pol_t / base_t)
                med = statistics.median(ratios)
                wins = sum(1 for x in ratios if x < 1.0)
                table[pol][name] = dict(saved_pct=(1.0 - med) * 100.0, wins=wins, rounds=rounds, ratio=med)
        geo = {}
        for pol in policies:
            gm = math.exp(sum(math.log(table[pol][n]["ratio"]) for n, _, _, _ in REAL_WORKLOADS) / len(REAL_WORKLOADS))
            geo[pol] = (1.0 - gm) * 100.0
        res[mode_label] = dict(per_workload=table, geomean=geo)
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("state_dir", help="Campaign state directory")
    ap.add_argument("base_build", help="Base Release LTO build dir for collection")
    ap.add_argument("legacy_header", help="Path to legacy v10.h header")
    ap.add_argument("--cuts", default="200,500,1000,1600", help="Comma-separated training program cuts")
    ap.add_argument("--collect-rounds", type=int, default=4)
    ap.add_argument("--test-per-family", type=int, default=8, help="Locked test cases per test family (x6)")
    ap.add_argument("--test-rounds", type=int, default=8)
    ap.add_argument("--real-rounds", type=int, default=16)
    args = ap.parse_args()

    repo = Path(__file__).resolve().parents[2]
    state = Path(args.state_dir)
    state.mkdir(parents=True, exist_ok=True)
    ds_path = state / "dataset.jsonl"
    cuts = [int(x) for x in args.cuts.split(",") if x.strip()]
    max_goal = max(cuts)

    # Load existing collected records if resuming
    rows = []
    seen_idx = set()
    if ds_path.exists():
        for line in ds_path.read_text().splitlines():
            if not line.strip():
                continue
            r = json.loads(line)
            rows.append(r)
            seen_idx.add(r["index"])
    ok_train = [r for r in rows if r.get("status") == "ok" and r.get("split") == "train"]
    print(f"[campaign] Resumed with {len(ok_train)} valid train programs (goal={max_goal})", flush=True)

    # Locked holdout test panel (48 completely unseen synthetic cases, 8 per test family)
    test_panel = []
    for k in range(args.test_per_family):
        for fi, fam in enumerate(TEST_FAMILIES):
            test_panel.append((900000 + k * 37 + fi, fam))

    # Build a reusable vectors file for verify_v11
    rng_v = __import__("random").Random(11022)
    vecs = [[0] * 32, [127] * 32] + [[rng_v.randint(0, 127) for _ in range(32)] for _ in range(1024)]

    next_idx = (max(seen_idx) + 1) if seen_idx else 0
    prev_model = None
    t_start = time.time()

    for cut in cuts:
        # 1. Collect up to `cut` valid training programs
        with ds_path.open("a") as f_out:
            while len(ok_train) < cut:
                fam = TRAIN_FAMILIES[next_idx % len(TRAIN_FAMILIES)]
                spec = program(next_idx, fam)
                next_idx += 1
                try:
                    rec = collect_one(args.base_build, spec, rounds=args.collect_rounds, prev_model=prev_model)
                except Exception as exc:
                    print(f"  [warn] case {spec['index']} ({fam}) failed: {exc}", flush=True)
                    continue
                f_out.write(json.dumps(rec, separators=(",", ":")) + "\n")
                f_out.flush()
                if rec.get("status") == "ok":
                    ok_train.append(rec)
                    if len(ok_train) % 50 == 0 or len(ok_train) == cut:
                        elapsed = time.time() - t_start
                        rate = len(ok_train) / max(1.0, elapsed) * 60.0
                        print(f"  [collect] {len(ok_train)}/{cut} train programs ({elapsed:.0f}s, {rate:.0f}/min)", flush=True)

        # 2. Train frozen cut model on exact first `cut` training programs
        cut_dir = state / f"gen-{cut:06d}"
        cut_dir.mkdir(parents=True, exist_ok=True)
        eval_json = cut_dir / "eval.json"
        if eval_json.exists():
            print(f"[cut {cut}] Already evaluated, loading {eval_json}", flush=True)
            prev_model = json.loads((cut_dir / "v11_model.json").read_text())
            continue

        subset = ok_train[:cut]
        X, Y, W = extract_dataset(subset)
        model = train_gbdt(X, Y, W)
        nbytes = export_v11(args.legacy_header, model, cut_dir / "v11.h", cut_dir / "v11_model.json")
        (cut_dir / "v11_vectors.json").write_text(json.dumps(vecs))
        prev_model = model

        hist = [0] * V11_ACTIONS
        for xv in X.astype(int):
            a, _ = predict_gbdt(model, xv)
            hist[a] += 1
        print(f"\n=== [CUT {cut}] Trained on {len(subset)} progs ({len(X)} sites), "
              f"{len(model['nodes'])} nodes ({nbytes} B), train_hist={hist} ===", flush=True)

        # 3. Build Release LTO binary with this cut's v11.h & verify C==Python bit-exactness
        cut_build = state / "build-cut-lto"
        build_with_header(repo, cut_build, cut_dir / "v11.h", lto=True)
        ns_call = verify_v11(cut_build, cut_dir)
        print(f"  [verify_v11] 1026/1026 bit-exact PASS, latency={ns_call:.1f} ns/decision", flush=True)

        # 4. Evaluate on locked holdout test panel (48 unseen synthetic programs)
        test_pols = ["v11-gbdt", "v11-rule", "v11-p7bf", "v11-pfbf"]
        test_sum, _ = eval_panel(cut_build, test_panel, test_pols, rounds=args.test_rounds)
        print(f"  [LOCKED TEST ({len(test_panel)} unseen)]", flush=True)
        for p in test_pols:
            s = test_sum[p]
            archs = " ".join(f"{k}:{v:+.1f}%" for k, v in s["by_arch"].items())
            print(f"    {p:10s}: {s['saved_pct']:+6.2f}% ({s['wins']:2d}/{s['total']}) | {archs}", flush=True)

        # 5. Evaluate on ALL 8 unseen real Ruby workloads (Warm + Cold, 16-round AB/BA)
        real_pols = ["v11-gbdt", "v11-rule", "v11-shadow", "v11-p7bf"]
        real_res = eval_real(repo, cut_build, real_pols, rounds=args.real_rounds)
        for mode_label in ("warm", "cold"):
            gm = real_res[mode_label]["geomean"]
            pw = real_res[mode_label]["per_workload"]
            print(f"  [UNSEEN REAL {mode_label.upper()} ({args.real_rounds} AB/BA)] "
                  + " ".join(f"{p}={gm[p]:+.2f}%" for p in real_pols), flush=True)
            for name, _, _, _ in REAL_WORKLOADS:
                line = f"    {name:20s}:"
                for p in real_pols:
                    r = pw[p][name]
                    line += f" {p}={r['saved_pct']:+5.2f}%({r['wins']:2d}/{r['rounds']})"
                print(line, flush=True)

        summary = dict(
            cut=cut, train_sites=int(len(X)), nodes=len(model["nodes"]), bytes=nbytes,
            ns_per_decision=ns_call, train_hist=hist,
            locked_test=test_sum, unseen_real=real_res,
        )
        eval_json.write_text(json.dumps(summary, indent=2))
        print(f"=== [CUT {cut}] SAVED {eval_json} ===\n", flush=True)


if __name__ == "__main__":
    main()
