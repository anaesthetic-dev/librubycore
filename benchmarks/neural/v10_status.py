"""Read-only V10 dashboard and GBDT/MLP counterfactual decision explanations."""
import argparse
import json
from pathlib import Path
from statistics import median

from v10 import (
    ADMIT_ACTIONS, ADMIT_NAMES, FB_ACTIONS, FB_NAMES,
    predict_gbdt_admit, predict_mlp_admit,
)

RULE = "-" * 86


def _fmt_pct(entry):
    if not entry:
        return "       -"
    return f"{entry['saved_pct']:+6.2f}% ({entry['wins']}/{entry['n']})"


def display(root, cut=None):
    root = Path(root)
    cuts = sorted(p for p in root.glob("gen-*") if (p / "live.json").exists())
    if not cuts:
        print("No completed V10 checkpoints found yet.")
        return
    folder = root / f"gen-{cut:06}" if cut is not None else cuts[-1]
    live = json.loads((folder / "live.json").read_text())
    rep = json.loads((folder / "report.json").read_text())
    ns = live["cpu_ns"]
    sz = rep["sizes"]

    print(RULE)
    print(f"V10 Checkpoint gen-{rep['goal']:06}  |  Train {rep['train_programs']} progs "
          f"({rep['admit_samples']} admit, {rep['fb_samples']} fb)  |  Val {rep['val_programs']}")
    print(f"  Compiled GBDT : {sz['gbdt_total']:5d} B (admit {sz['gbdt_admit']} B, fb {sz['gbdt_fb']} B)  "
          f"| {ns['gbdt_admit']:.0f} ns admit / {ns['gbdt_fb']:.0f} ns fb")
    print(f"  QAT INT8 MLP  : {sz['mlp_total']:5d} B (admit {sz['mlp_admit']} B, fb {sz['mlp_fb']} B)  "
          f"| {ns['mlp_admit']:.0f} ns admit ({ns['mlp_admit_scalar']:.0f} ns scalar) / {ns['mlp_fb']:.0f} ns fb")
    print(RULE)
    print(f"  {'Panel / Policy':20s} {'vs JIT':>15s} {'vs V8':>15s} {'vs V9-reuse':>15s} {'vs V10-rule':>15s}")
    s = live["summary"]
    for label, key in (
        ("Val   GBDT", "val_gbdt"),
        ("Val   MLP", "val_mlp"),
        ("Val   Rule", "val_rule"),
        ("Test  GBDT", "test_gbdt"),
        ("Test  MLP", "test_mlp"),
        ("Test  Rule", "test_rule"),
        ("RealC GBDT", "real_cold_gbdt"),
        ("RealC MLP", "real_cold_mlp"),
        ("RealC Rule", "real_cold_rule"),
        ("RealW GBDT", "real_warm_gbdt"),
        ("RealW MLP", "real_warm_mlp"),
        ("RealW Rule", "real_warm_rule"),
    ):
        d = s.get(key) or {}
        if not d:
            continue
        print(f"  {label:20s} {_fmt_pct(d.get('base')):>15s} {_fmt_pct(d.get('v8-model')):>15s} "
              f"{_fmt_pct(d.get('v9-reuse')):>15s} {_fmt_pct(d.get('v10-rule')):>15s}")

    if live.get("real_cold") or live.get("real_warm"):
        print(RULE)
        print("  Unseen Real Ruby Workloads (paired CPU saved vs default JIT):")
        print(f"  {'Workload':19s} | {'Cold GBDT':>9s} {'Cold MLP':>9s} {'Cold Rule':>9s} | "
              f"{'Warm GBDT':>9s} {'Warm MLP':>9s} {'Warm Rule':>9s}")
        by_c = {r["family"]: r for r in live.get("real_cold", [])}
        by_w = {r["family"]: r for r in live.get("real_warm", [])}
        for name in sorted(by_c.keys() | by_w.keys()):
            def pct(row, pol):
                if not row:
                    return "      -"
                rat = median(a / b for a, b in zip(row["times"][pol], row["times"]["base"]))
                return f"{100 * (1 - rat):+6.2f}%"
            rc, rw = by_c.get(name), by_w.get(name)
            print(f"  {name:19s} | {pct(rc, 'v10-gbdt'):>9s} {pct(rc, 'v10-mlp'):>9s} {pct(rc, 'v10-rule'):>9s} | "
                  f"{pct(rw, 'v10-gbdt'):>9s} {pct(rw, 'v10-mlp'):>9s} {pct(rw, 'v10-rule'):>9s}")
    print(RULE)


def explain(root, cut, case, site_idx=0):
    root = Path(root)
    folder = root / f"gen-{cut:06}"
    debug = json.loads((folder / "debug.json").read_text())
    models = json.loads((folder / "v10_models.json").read_text())
    key = str(case) if case is not None else next(iter(debug))
    obs = debug[key]
    a = obs["admits"][site_idx]
    x = a["x"]
    ga, gs = predict_gbdt_admit(models["gbdt_admit"], x)
    ma, ms = predict_mlp_admit(models["mlp_admit"], x)
    print(f"Case #{key} ({obs['family']} / {obs['archetype']} / {obs['lifetime']}) site {site_idx} "
          f"mode={a['mode']} pc={a['pc']} line={a['line']}")
    print("  GBDT:", ADMIT_ACTIONS[ga], gs)
    print("  MLP :", ADMIT_ACTIONS[ma], ms)
    print("  Counterfactual feature sensitivity (* = GBDT decision changed):")
    for i, name in enumerate(ADMIT_NAMES):
        if not x[i]:
            continue
        alt = list(x)
        alt[i] = 0
        ng, _ = predict_gbdt_admit(models["gbdt_admit"], alt)
        nm, _ = predict_mlp_admit(models["mlp_admit"], alt)
        if ng != ga or nm != ma:
            print(f"    * x[{i:2d}] {name:16s} = {x[i]:3d} -> GBDT:{ADMIT_ACTIONS[ng]:7s} MLP:{ADMIT_ACTIONS[nm]:7s}")


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("root", type=Path)
    cli.add_argument("--cut", type=int)
    cli.add_argument("--explain", action="store_true")
    cli.add_argument("--case", type=int)
    cli.add_argument("--site", type=int, default=0)
    args = cli.parse_args()
    if args.explain:
        cuts = sorted(p for p in args.root.glob("gen-*") if (p / "live.json").exists())
        cut = args.cut if args.cut is not None else int(cuts[-1].name[4:])
        explain(args.root, cut, args.case, args.site)
    else:
        display(args.root, args.cut)
