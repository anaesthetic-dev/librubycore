"""Train V11 Tier-2 Compiled Integer GBDT Cost Model `Cost(x, plan_bits) -> ΔCPU`.

Learns per-action log-speedup advantages over keeping Tier-1 (a0 = 0x000) across the
8 orthogonal compositional plan_bits portfolios, with archetype-balanced causal credit
assignment, asymmetric downside risk weighting, and safety margins baked into biases.
"""
import argparse
import json
import math
from pathlib import Path
from statistics import median

import numpy as np
from sklearn.ensemble import GradientBoostingRegressor

from v11 import (
    export_v11, predict_gbdt, V11_ACTIONS, V11_CAND_PLANS, V11_FEATS, V11_TREES,
)

GBDT_SCALE = 4096.0
CLIP_GAIN = 0.50

# Principled safety margins (log-speedup required over keeping Tier 1 = 0x000).
# Slight positive threshold stops gambling on Cold edge-cache flushes for noise!
ACTION_MARGIN = np.array([0.0, 0.003, 0.004, 0.005, 0.004, 0.004, 0.005, 0.008], dtype=np.float32)
ACTION_RISK_NEG = np.array([1.0, 1.4, 1.4, 1.5, 1.4, 1.4, 1.5, 2.0], dtype=np.float32)


def _pair_adv(base_t, alt_t):
    delta = [math.log(b / a) for b, a in zip(base_t, alt_t, strict=True)]
    wins = sum(d > 0.0 for d in delta)
    consistent = max(wins, len(delta) - wins) * 4 >= len(delta) * 3
    w = 1.0 if consistent else 0.25
    return max(-CLIP_GAIN, min(CLIP_GAIN, median(delta))), w


def extract_dataset(rows):
    """Build archetype-balanced, causally attributed (X, Y, W) across all Tier-2 sites."""
    xs, ys, ws, archs = [], [], [], []
    for row in rows:
        if row.get("status") != "ok" or row.get("split") != "train":
            continue
        times = row.get("times") or {}
        base_t = times.get("v11-0")
        sites = row.get("sites") or []
        if not base_t or not sites:
            continue
        n_sites = len(sites)
        arch = row.get("archetype", "unknown")
        prog_scale = 1.0 / max(1.0, n_sites / 2.5)

        sy = [[0.0] * V11_ACTIONS for _ in range(n_sites)]
        sw = [[0.0] * V11_ACTIONS for _ in range(n_sites)]
        for i in range(n_sites):
            sw[i][0] = 1.0

        # 1) Uniform plans v11-1..7
        uni_scale = 1.0 if n_sites == 1 else (0.35 if n_sites <= 4 else 0.12)
        for a in range(1, V11_ACTIONS):
            key = f"v11-{a}"
            if key not in times:
                continue
            adv, w = _pair_adv(base_t, times[key])
            cw = w * uni_scale
            for i in range(n_sites):
                sy[i][a] += cw * adv
                sw[i][a] += cw

        # 2) Direct per-site causal interventions v11-m<digits>
        for mode, mtimes in times.items():
            if not mode.startswith("v11-m"):
                continue
            digits = mode[5:]
            if not digits:
                continue
            acts = [int(digits[i] if i < len(digits) else digits[-1]) for i in range(n_sites)]
            changed = [(i, a) for i, a in enumerate(acts) if a != 0]
            if not changed:
                continue
            adv, w = _pair_adv(base_t, mtimes)
            cw = w * (3.5 if len(changed) == 1 else 1.2)
            for i, a in changed:
                sy[i][a] += cw * adv
                sw[i][a] += cw

        for i, st in enumerate(sites):
            if sum(sw[i][1:]) <= 0.0:
                continue
            yv = [sy[i][a] / sw[i][a] if sw[i][a] > 0.0 else 0.0 for a in range(V11_ACTIONS)]
            wv = [min(4.0, sw[i][a]) * prog_scale for a in range(V11_ACTIONS)]
            xs.append(st["x"])
            ys.append(yv)
            ws.append(wv)
            archs.append(arch)

    X = np.asarray(xs, dtype=np.float32)
    Y = np.asarray(ys, dtype=np.float32)
    W = np.asarray(ws, dtype=np.float32)
    if len(X):
        counts = {}
        for a in archs:
            counts[a] = counts.get(a, 0) + 1
        mean_c = len(archs) / max(1, len(counts))
        for idx, a in enumerate(archs):
            W[idx] *= min(3.0, mean_c / counts[a])
    return X, Y, W


def _compile_tree(tree, nodes, scale):
    """Compile one sklearn regression tree into compact 4-byte rb_nn_tree_node entries."""
    t = tree.tree_
    out_idx = {}

    def emit(nid):
        idx = len(nodes)
        out_idx[nid] = idx
        feat = int(t.feature[nid])
        if feat < 0:
            val = int(round(float(t.value[nid][0, 0]) * scale))
            val = max(-32000, min(32000, val))
            nodes.append([255, 0, val])
        else:
            thresh = int(math.floor(float(t.threshold[nid])))
            thresh = max(0, min(254, thresh))
            # Placeholder: children will be placed consecutively at c_left, c_left + 1!
            nodes.append([feat, thresh, 0])
            left_id = int(t.children_left[nid])
            right_id = int(t.children_right[nid])
            c_left = len(nodes)
            nodes[idx][2] = c_left
            # Reserve consecutive pair for left & right so `val + (x[feat] > thresh)` works!
            nodes.append([0, 0, 0])
            nodes.append([0, 0, 0])
            fill(left_id, c_left)
            fill(right_id, c_left + 1)
        return idx

    def fill(nid, slot):
        feat = int(t.feature[nid])
        if feat < 0:
            val = int(round(float(t.value[nid][0, 0]) * scale))
            val = max(-32000, min(32000, val))
            nodes[slot] = [255, 0, val]
        else:
            thresh = int(math.floor(float(t.threshold[nid])))
            thresh = max(0, min(254, thresh))
            c_left = len(nodes)
            nodes[slot] = [feat, thresh, c_left]
            nodes.append([0, 0, 0])
            nodes.append([0, 0, 0])
            fill(int(t.children_left[nid]), c_left)
            fill(int(t.children_right[nid]), c_left + 1)

    return emit(0)


def train_gbdt(X, Y, W, n_trees=V11_TREES, max_depth=4, lr=0.10, seed=11011):
    """Train one integer-compiled GBDT cost model per candidate action."""
    nodes = []
    roots = []
    bias = [0] * V11_ACTIONS

    # Action 0 (keep Tier 1) has exact 0.0 advantage by definition!
    r0 = len(nodes)
    nodes.append([255, 0, 0])
    roots.append([r0] * n_trees)

    for a in range(1, V11_ACTIONS):
        mask = W[:, a] > 0.0
        if int(mask.sum()) < 8:
            ra = len(nodes)
            nodes.append([255, 0, -int(round(ACTION_MARGIN[a] * GBDT_SCALE))])
            roots.append([ra] * n_trees)
            bias[a] = 0
            continue
        Xa = X[mask]
        ya = Y[mask, a]
        wa = W[mask, a].copy()
        # Asymmetric downside weighting prevents reckless regressions on unseen code!
        wa[ya < 0.0] *= float(ACTION_RISK_NEG[a])
        reg = GradientBoostingRegressor(
            n_estimators=n_trees,
            max_depth=max_depth,
            learning_rate=lr,
            min_samples_leaf=max(4, min(12, len(Xa) // 30)),
            subsample=0.85,
            loss="huber",
            alpha=0.85,
            random_state=seed + a * 97,
        )
        reg.fit(Xa, ya, sample_weight=wa)
        init_val = float(reg.init_.constant_[0, 0])
        bias[a] = int(round((init_val - float(ACTION_MARGIN[a])) * GBDT_SCALE))
        ar = []
        for t in range(n_trees):
            ar.append(_compile_tree(reg.estimators_[t, 0], nodes, lr * GBDT_SCALE))
        roots.append(ar)

    return dict(
        version=11,
        feats=V11_FEATS,
        actions=V11_ACTIONS,
        trees=n_trees,
        cand_plans=list(V11_CAND_PLANS),
        bias=bias,
        roots=roots,
        nodes=nodes,
        train_sites=int(len(X)),
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dataset_jsonl", help="Collected JSONL training records")
    ap.add_argument("legacy_header", help="Path to legacy v10.h header")
    ap.add_argument("out_header", help="Output v11.h header")
    ap.add_argument("out_json", help="Output v11_model.json")
    ap.add_argument("--max-programs", type=int, default=0, help="Cap training programs for scaling curve")
    args = ap.parse_args()

    rows = []
    for line in Path(args.dataset_jsonl).read_text().splitlines():
        if not line.strip():
            continue
        r = json.loads(line)
        if r.get("split") == "train" and r.get("status") == "ok":
            rows.append(r)
            if args.max_programs and len(rows) >= args.max_programs:
                break

    X, Y, W = extract_dataset(rows)
    model = train_gbdt(X, Y, W)
    nbytes = export_v11(args.legacy_header, model, args.out_header, args.out_json)
    # Quick in-sample action histogram
    hist = [0] * V11_ACTIONS
    for x in X.astype(int):
        a, _ = predict_gbdt(model, x)
        hist[a] += 1
    print(f"V11 GBDT trained on {len(rows)} programs ({len(X)} Tier-2 sites): "
          f"{len(model['nodes'])} nodes ({nbytes} B), action_hist={hist}")


if __name__ == "__main__":
    main()
