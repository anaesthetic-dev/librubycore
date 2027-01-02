"""Train V10 Compiled Integer GBDT and Compact QAT INT8 MLP on the exact same dataset.

Both models predict per-action paired log-speedup advantages over default JIT (action 0)
for Stage 1 (48-feature universal safepoint admission/codegen -> 6 actions) and
Stage 2 (16-feature runtime post-window feedback -> 3 actions).
"""
import argparse
import copy
import json
import math
from pathlib import Path
from statistics import median
import time

import numpy as np
from sklearn.ensemble import GradientBoostingRegressor
import torch
from torch import nn
import torch.nn.functional as F

from lab import save
from v10 import (
    ADMIT_FEATS, ADMIT_TREES, export_v10, FB_FEATS, FB_TREES,
    MLP_ADMIT_SHAPE, MLP_FB_SHAPE, predict_gbdt_admit, predict_gbdt_fb,
    predict_mlp_admit, predict_mlp_fb, records, rule_admit, rule_fb,
)

# Quantization scale for GBDT leaf scores (Q12: 4096 = 1.0 log-speedup unit, ~41 = 1%).
GBDT_SCALE = 4096.0
MLP_SCALE = 16384.0
CLIP_GAIN = 0.45

# Principled safety margins (log-speedup required over default action 0).
# Prevents gambling on irreversible SKIP / RETIRE for marginal noise gains.
ADMIT_MARGIN = np.array([0.0, 0.002, 0.005, 0.015, 0.045, 0.008], dtype=np.float32)
FB_MARGIN = np.array([0.0, 0.004, 0.008], dtype=np.float32)
ADMIT_RISK_NEG = np.array([1.0, 1.25, 1.5, 2.5, 2.5, 1.5], dtype=np.float32)
FB_RISK_NEG = np.array([1.0, 1.5, 2.0], dtype=np.float32)


def _pair_advantage(base_times, alt_times):
    delta = [math.log(b / a) for b, a in zip(base_times, alt_times, strict=True)]
    wins = sum(d > 0.0 for d in delta)
    consistent = max(wins, len(delta) - wins) * 4 >= len(delta) * 3
    weight = 1.0 if consistent else 0.25
    return max(-CLIP_GAIN, min(CLIP_GAIN, median(delta))), weight


def extract_dataset(rows):
    """Build archetype-balanced, causally attributed (X, Y, W) for Stage 1 and Stage 2."""
    ax_list, ay_list, aw_list, a_arch = [], [], [], []
    fx_list, fy_list, fw_list, f_arch = [], [], [], []

    for row in rows:
        times = row.get("times") or {}
        base_t = times.get("v10-0")
        if not base_t:
            continue
        admits = row["admits"]
        fbs = row.get("fbs") or []
        arch = row.get("archetype", "unknown")
        n_sites = len(admits)
        # Program-level normalization prevents 60-site programs from drowning 2-site programs!
        prog_scale = 1.0 / max(1.0, n_sites / 3.0)

        # Accumulate evidence per site and action: [sum(w*y), sum(w)]
        site_y = [[0.0] * 6 for _ in range(n_sites)]
        site_w = [[0.0] * 6 for _ in range(n_sites)]
        for i in range(n_sites):
            site_w[i][0] = 1.0

        # 1) Uniform Stage-1 interventions: full weight for 1-site, very weak for large hierarchies
        uni_scale = 1.0 if n_sites == 1 else (0.25 if n_sites <= 6 else 0.08)
        for act in range(1, 6):
            mode = f"v10-{act}"
            if mode not in times:
                continue
            adv, w = _pair_advantage(base_t, times[mode])
            cw = w * uni_scale
            for i in range(n_sites):
                site_y[i][act] += cw * adv
                site_w[i][act] += cw

        # 2) Rule intervention (credit only to sites where rule chose act != 0)
        if "v10-rule" in times:
            adv, w = _pair_advantage(base_t, times["v10-rule"])
            acts = [rule_admit(a["x"]) for a in admits]
            changed = [i for i, a in enumerate(acts) if a != 0]
            if changed:
                cw = w * (1.5 if len(changed) == 1 else 0.45)
                for i in changed:
                    site_y[i][acts[i]] += cw * adv
                    site_w[i][acts[i]] += cw

        # 3) Per-site & group plans v10-p<digits>: DIRECT high-weight causal credit!
        # When a mixed group plan uses '1' on core sites and a tail action on other sites,
        # attribute the marginal effect vs v10-1 ONLY to the tail sites so a1 isn't blamed
        # for tail regressions.
        for mode, mtimes in times.items():
            if not mode.startswith("v10-p") or ":" in mode:
                continue
            plan = mode[5:]
            if not plan:
                continue
            acts_p = [int(plan[i] if i < len(plan) else plan[-1]) for i in range(n_sites)]
            distinct = {a for a in acts_p if a != 0}
            if len(distinct) == 2 and 1 in distinct and "v10-1" in times:
                other = (distinct - {1}).pop()
                adv, w = _pair_advantage(times["v10-1"], mtimes)
                changed = [(i, other) for i, a in enumerate(acts_p) if a == other]
                cw = w * 1.4
                for i, act in changed:
                    site_y[i][act] += cw * adv
                    site_w[i][act] += cw
                continue
            adv, w = _pair_advantage(base_t, mtimes)
            changed = [(i, a) for i, a in enumerate(acts_p) if a != 0]
            if not changed:
                continue
            cw = w * (3.0 if len(changed) == 1 else 1.2)
            for i, act in changed:
                site_y[i][act] += cw * adv
                site_w[i][act] += cw

        for i, a in enumerate(admits):
            if sum(site_w[i][1:]) <= 0.0:
                continue
            y_vec = [site_y[i][k] / site_w[i][k] if site_w[i][k] > 0.0 else 0.0 for k in range(6)]
            w_vec = [min(3.5, site_w[i][k]) * prog_scale for k in range(6)]
            ax_list.append(a["x"])
            ay_list.append(y_vec)
            aw_list.append(w_vec)
            a_arch.append(arch)

        # Stage-2 feedback labels: isolated per-site plans v10-p0:<fb> first!
        if fbs:
            key_to_idx = {}
            for i, a in enumerate(admits):
                if "key" in a and a["key"] not in key_to_idx:
                    key_to_idx[a["key"]] = i
            per_site_adv = {}
            per_site_wt = {}
            for mode, mtimes in times.items():
                if not mode.startswith("v10-p0:"):
                    continue
                fplan = mode.split(":", 1)[1]
                active = [(i, int(ch)) for i, ch in enumerate(fplan) if ch in ("0", "1", "2")]
                if len(active) != 1:
                    continue
                sidx, fa = active[0]
                adv, w = _pair_advantage(base_t, mtimes)
                pa = per_site_adv.setdefault(sidx, [0.0, 0.0, 0.0])
                pw = per_site_wt.setdefault(sidx, [0.0, 0.0, 0.0])
                pa[fa] += 2.5 * w * adv
                pw[fa] += 2.5 * w

            # Fallback to global v10-f0..2 ONLY if all windows came from one site
            uniq_keys = {fb.get("key") for fb in fbs}
            if len(uniq_keys) <= 1:
                only_idx = key_to_idx.get(next(iter(uniq_keys), None), 0)
                for fa in range(3):
                    mname = f"v10-f{fa}"
                    if mname not in times:
                        continue
                    adv, w = _pair_advantage(base_t, times[mname])
                    pa = per_site_adv.setdefault(only_idx, [0.0, 0.0, 0.0])
                    pw = per_site_wt.setdefault(only_idx, [0.0, 0.0, 0.0])
                    pa[fa] += 1.0 * w * adv
                    pw[fa] += 1.0 * w

            # Group feedback windows by site_idx and emit balanced per-site training samples
            by_site = {}
            for fb in fbs:
                sidx = key_to_idx.get(fb.get("key"), 0)
                if sidx in per_site_wt:
                    by_site.setdefault(sidx, []).append(fb["f"])
            for sidx, flist in by_site.items():
                pa, pw = per_site_adv[sidx], per_site_wt[sidx]
                if sum(pw) <= 0.0:
                    continue
                # Normalize relative to f0 (KEEP) if f0 was measured, else base
                base_f = pa[0] / pw[0] if pw[0] > 0.0 else 0.0
                y_fb = [(pa[k] / pw[k] - base_f) if pw[k] > 0.0 else 0.0 for k in range(3)]
                y_fb[0] = 0.0
                w_fb = [min(2.5, pw[k]) if pw[k] > 0.0 else (1.0 if k == 0 else 0.0) for k in range(3)]
                step = max(1, len(flist) // 6)
                picked = flist[::step][:6]
                fb_scale = 1.0 / max(1, len(picked))
                for feat in picked:
                    fx_list.append(feat)
                    fy_list.append(y_fb)
                    fw_list.append([v * fb_scale for v in w_fb])
                    f_arch.append(arch)

    def finalize(x_l, y_l, w_l, arches, margin, risk_neg, nfeat):
        if not x_l:
            return (np.zeros((0, nfeat), dtype=np.int32),
                    np.zeros((0, len(margin)), dtype=np.float32),
                    np.zeros((0, len(margin)), dtype=np.float32))
        X = np.array(x_l, dtype=np.int32)
        Y = np.array(y_l, dtype=np.float32)
        W = np.array(w_l, dtype=np.float32)
        # Equalize total weight across all archetypes present!
        totals = {}
        for i, ar in enumerate(arches):
            totals[ar] = totals.get(ar, 0.0) + float(W[i].sum())
        if totals:
            target = sum(totals.values()) / len(totals)
            for i, ar in enumerate(arches):
                if totals[ar] > 0.0:
                    W[i] *= (target / totals[ar])
        # Asymmetric downside weighting + safety margin baked directly into targets!
        for a in range(1, len(margin)):
            neg_mask = Y[:, a] < -0.012
            W[neg_mask, a] *= risk_neg[a]
            Y[:, a] -= margin[a]
        return X, Y, W

    return (
        finalize(ax_list, ay_list, aw_list, a_arch, ADMIT_MARGIN, ADMIT_RISK_NEG, ADMIT_FEATS),
        finalize(fx_list, fy_list, fw_list, f_arch, FB_MARGIN, FB_RISK_NEG, FB_FEATS),
    )


def _serialize_tree(tree, nodes, scale):
    """Serialize one sklearn DecisionTreeRegressor into compact 4-byte integer nodes.

    Children of every internal node are placed consecutively (left, left+1) via
    recursive pre-allocation so C lookup is `idx = val + (x[feat] > thresh)`.
    """
    t = tree.tree_
    root_idx = len(nodes)
    nodes.append(None)

    def build(sk_node, out_idx):
        left = int(t.children_left[sk_node])
        right = int(t.children_right[sk_node])
        if left == -1 or right == -1:
            v = int(round(float(t.value[sk_node, 0, 0]) * scale))
            v = max(-32767, min(32767, v))
            nodes[out_idx] = [255, 0, v]
            return
        feat = int(t.feature[sk_node])
        # sklearn splits `x <= threshold`; since x is integer in [0..127], floor(threshold) matches!
        thresh = int(math.floor(float(t.threshold[sk_node])))
        thresh = max(0, min(127, thresh))
        child_base = len(nodes)
        nodes.append(None)
        nodes.append(None)
        nodes[out_idx] = [feat, thresh, child_base]
        build(left, child_base)
        build(right, child_base + 1)

    build(0, root_idx)
    return root_idx


def train_gbdt(X, Y, W, nclasses, ntrees, nfeat, seed):
    """Train one integer-quantized GBDT ensemble per action class."""
    nodes = []
    roots = []
    bias = []
    for a in range(nclasses):
        mask = W[:, a] > 0.0 if len(X) else np.zeros(0, dtype=bool)
        if int(mask.sum()) < 20:
            # Fallback zero forest when insufficient data
            c_roots = []
            for _ in range(ntrees):
                idx = len(nodes)
                nodes.append([255, 0, 0])
                c_roots.append(idx)
            roots.append(c_roots)
            bias.append(0)
            continue
        xa = X[mask].astype(np.float32)
        ya = Y[mask, a].astype(np.float64)
        wa = W[mask, a].astype(np.float64)
        lr = 0.12
        reg = GradientBoostingRegressor(
            loss="huber",
            alpha=0.85,
            learning_rate=lr,
            n_estimators=ntrees,
            max_depth=4 if nclasses == 3 else 3,
            min_samples_leaf=max(4, int(len(xa) * 0.008)),
            subsample=0.85,
            random_state=seed + a * 31,
        )
        reg.fit(xa, ya, sample_weight=wa)
        init_val = float(reg.init_.predict(xa[:1])[0])
        bias.append(int(round(init_val * GBDT_SCALE)))
        c_roots = []
        for est_row in reg.estimators_:
            r_idx = _serialize_tree(est_row[0], nodes, lr * GBDT_SCALE)
            c_roots.append(r_idx)
        roots.append(c_roots)
    return dict(nodes=nodes, roots=roots, bias=bias)


class QLinear(nn.Module):
    """QAT linear layer matching C Q8 weights and Q14/Q6 integer arithmetic."""

    def __init__(self, n_in, n_out, relu=True):
        super().__init__()
        self.weight = nn.Parameter(torch.empty(n_out, n_in))
        self.bias = nn.Parameter(torch.zeros(n_out))
        nn.init.kaiming_uniform_(self.weight, a=math.sqrt(5))
        self.relu = relu

    def forward(self, x):
        w = self.weight.clamp(-127.0 / 256.0, 127.0 / 256.0)
        wq = w + ((w * 256.0).round() / 256.0 - w).detach()
        b = self.bias.clamp(-64.0, 64.0)
        bq = b + ((b * 16384.0).round() / 16384.0 - b).detach()
        y = F.linear(x, wq, bq)
        if not self.relu:
            return y
        y = y.clamp(0.0, 127.0 / 64.0)
        return y + (torch.floor(y * 64.0 + 0.5) / 64.0 - y).detach()

    def pack(self):
        w = (self.weight.detach().clamp(-127.0 / 256.0, 127.0 / 256.0) * 256.0).round().int().tolist()
        b = (self.bias.detach().clamp(-64.0, 64.0) * 16384.0).round().int().tolist()
        return [w, b]


class QMLP(nn.Module):
    def __init__(self, shape):
        super().__init__()
        self.layers = nn.ModuleList([
            QLinear(n, m, relu=(i < len(shape) - 2))
            for i, (n, m) in enumerate(zip(shape, shape[1:]))
        ])

    def forward(self, x):
        for layer in self.layers:
            x = layer(x)
        return x

    def pack(self):
        return [layer.pack() for layer in self.layers]


def train_mlp(X, Y, W, shape, seed, epochs=80):
    torch.manual_seed(seed)
    net = QMLP(shape)
    if len(X) < 20:
        return net.pack()
    mean_net = copy.deepcopy(net).requires_grad_(False)
    xt = torch.tensor(X, dtype=torch.float32) / 64.0
    yt = torch.tensor(Y, dtype=torch.float32)
    wt = torch.tensor(W, dtype=torch.float32)
    opt = torch.optim.AdamW(net.parameters(), lr=2.5e-3, weight_decay=3e-3)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=epochs, eta_min=3e-4)
    batch_sz = min(128, max(16, len(X) // 8))
    for ep in range(epochs):
        perm = torch.randperm(len(xt))
        for idx in perm.split(batch_sz):
            pred = net(xt[idx])
            loss_raw = F.smooth_l1_loss(pred, yt[idx], beta=0.04, reduction="none")
            denom = wt[idx].sum().clamp(min=1e-6)
            loss = (loss_raw * wt[idx]).sum() / denom
            opt.zero_grad(set_to_none=True)
            loss.backward()
            nn.utils.clip_grad_norm_(net.parameters(), 1.0)
            opt.step()
            with torch.no_grad():
                decay = 0.92 if ep > epochs // 3 else 0.7
                for pm, p in zip(mean_net.parameters(), net.parameters()):
                    pm.mul_(decay).add_(p, alpha=1.0 - decay)
        sched.step()
    # Verify exact float-QAT vs packed integer match on sample inputs
    layers = mean_net.pack()
    check_x = X[:min(64, len(X))]
    with torch.no_grad():
        raw = (mean_net(torch.tensor(check_x, dtype=torch.float32) / 64.0) * MLP_SCALE).round().int().tolist()
    pred_fn = predict_mlp_admit if shape[0] == ADMIT_FEATS else predict_mlp_fb
    for row_x, exp_s in zip(check_x.tolist(), raw, strict=True):
        _, got_s = pred_fn(layers, row_x)
        if got_s != exp_s:
            raise ValueError(f"QAT vs integer MLP mismatch: {got_s} != {exp_s}")
    return layers


def train_all(root, goal, legacy_h):
    root = Path(root)
    folder = root / f"gen-{goal:06}"
    folder.mkdir(parents=True, exist_ok=True)
    if (folder / "report.json").exists():
        return
    t0 = time.monotonic()
    train_rows = list(records(root, goal, "train"))
    val_rows = list(records(root, goal, "validation"))
    (ax, ay, aw), (fx, fy, fw) = extract_dataset(train_rows)

    gbdt_admit = train_gbdt(ax, ay, aw, 6, ADMIT_TREES, ADMIT_FEATS, 10100 + goal)
    gbdt_fb = train_gbdt(fx, fy, fw, 3, FB_TREES, FB_FEATS, 10200 + goal)
    mlp_admit = train_mlp(ax, ay, aw, MLP_ADMIT_SHAPE, 10300 + goal, epochs=80)
    mlp_fb = train_mlp(fx, fy, fw, MLP_FB_SHAPE, 10400 + goal, epochs=70)

    models = dict(
        gbdt_admit=gbdt_admit, gbdt_fb=gbdt_fb,
        mlp_admit=mlp_admit, mlp_fb=mlp_fb,
    )
    sizes = export_v10(folder, legacy_h, models)

    # Tally validation action distributions for GBDT, MLP, and rule
    dist = {k: [0] * 6 for k in ("gbdt", "mlp", "rule")}
    fb_dist = {k: [0] * 3 for k in ("gbdt", "mlp", "rule")}
    for r in val_rows:
        for a in r["admits"]:
            dist["gbdt"][predict_gbdt_admit(gbdt_admit, a["x"])[0]] += 1
            dist["mlp"][predict_mlp_admit(mlp_admit, a["x"])[0]] += 1
            dist["rule"][rule_admit(a["x"])] += 1
        for fb in r.get("fbs") or []:
            fb_dist["gbdt"][predict_gbdt_fb(gbdt_fb, fb["f"])[0]] += 1
            fb_dist["mlp"][predict_mlp_fb(mlp_fb, fb["f"])[0]] += 1
            fb_dist["rule"][rule_fb(fb["f"])] += 1

    report = dict(
        goal=goal,
        train_programs=len(train_rows),
        val_programs=len(val_rows),
        admit_samples=int(len(ax)),
        fb_samples=int(len(fx)),
        sizes=sizes,
        val_admit_dist=dist,
        val_fb_dist=fb_dist,
        seconds=round(time.monotonic() - t0, 2),
    )
    save(folder / "report.json", report)
    print(json.dumps(report), flush=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("root", type=Path)
    cli.add_argument("goal", type=int)
    cli.add_argument("--legacy", type=Path, required=True)
    args = cli.parse_args()
    torch.set_num_threads(1)
    torch.set_num_interop_threads(1)
    train_all(args.root, args.goal, args.legacy)
