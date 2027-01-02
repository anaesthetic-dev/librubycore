"""V10 universal safepoint policy: GBDT + QAT INT8 MLP inference, export, verify & collect."""
import argparse
import json
import math
import os
from pathlib import Path
import random
import subprocess
import tempfile
import time

from group import batch as v9_batch, ordered
from lab import measure, run, save
from v10_cases import program

ADMIT_ACTIONS = ("std", "opt", "compact", "defer", "skip", "strict")
FB_ACTIONS = ("keep", "pause", "retire")
ADMIT_FEATS = 48
FB_FEATS = 16
MLP_ADMIT_SHAPE = (48, 64, 32, 6)
MLP_FB_SHAPE = (16, 16, 3)
ADMIT_TREES = 12
FB_TREES = 8

COUNTERS = (
    "nn_visits", "nn_infers", "nn_wakes", "nn_changes", "nn_proposals",
    "code_bytes", "native", "exits", "helpers", "compile_ns", "collections", "gc_units",
    "v10_a0", "v10_a1", "v10_a2", "v10_a3", "v10_a4", "v10_a5",
    "v10_f0", "v10_f1", "v10_f2", "v10_fb_visits",
)

ADMIT_NAMES = (
    "mode", "ir_len", "regs", "locals", "consts", "ics", "site_hits", "code_hits",
    "useful", "inline_ops", "helper_ops", "helper_ratio", "exit_ops", "first_exit",
    "uncond_exit", "call_ruby", "super_kw", "hash_inline", "fresh_hash", "ivar_ops",
    "alloc_ops", "branch_ops", "fix_ops", "flags_bits", "xreg_opps", "alias_opps",
    "escape_ok", "reader_ok", "est_bytes", "hash_param_risk", "span", "dist_log",
    "dist_short", "loop_depth", "frames", "invocation", "collections", "cache_used",
    "compiled", "body_compiled", "committed_pg", "attempts", "side_exits", "guards",
    "sf_pauses", "nn_wakes", "sf_calls", "instructions",
)

FB_NAMES = (
    "kind", "finishes", "sides", "guards", "trips", "steps_avg", "helpers_avg",
    "helper_ratio", "nested", "inline_avg", "code_size", "penalty", "versions",
    "site_hits", "cache_used", "strict_hint",
)


def eval_forest(nodes, roots, x, nfeat):
    total = 0
    for root in roots:
        idx = root
        for _ in range(8):
            feat, thresh, val = nodes[idx]
            if feat == 255:
                total += val
                break
            if feat >= nfeat:
                break
            idx = val + (1 if x[feat] > thresh else 0)
    return total


def predict_gbdt_admit(gbdt, x):
    nodes = gbdt["nodes"]
    scores = [
        gbdt["bias"][a] + eval_forest(nodes, gbdt["roots"][a], x, ADMIT_FEATS)
        for a in range(6)
    ]
    best = 0
    for a in range(1, 6):
        if scores[a] > scores[best]:
            best = a
    return best, scores


def predict_gbdt_fb(gbdt, f):
    nodes = gbdt["nodes"]
    scores = [
        gbdt["bias"][a] + eval_forest(nodes, gbdt["roots"][a], f, FB_FEATS)
        for a in range(3)
    ]
    best = 0
    for a in range(1, 3):
        if scores[a] > scores[best]:
            best = a
    return best, scores


def _mlp_forward(layers, x):
    cur = list(x)
    for idx, (w, b) in enumerate(layers):
        nxt = [bias + sum(a * t for a, t in zip(row, cur)) for row, bias in zip(w, b)]
        if idx < len(layers) - 1:
            cur = [0 if v <= 0 else (127 if v >= 127 * 256 else (v + 128) // 256) for v in nxt]
        else:
            cur = nxt
    return cur


def predict_mlp_admit(layers, x):
    scores = _mlp_forward(layers, x)
    best = 0
    for a in range(1, 6):
        if scores[a] > scores[best]:
            best = a
    return best, scores


def predict_mlp_fb(layers, f):
    scores = _mlp_forward(layers, f)
    best = 0
    for a in range(1, 3):
        if scores[a] > scores[best]:
            best = a
    return best, scores


def rule_admit(x):
    if x[14] >= 64:
        return 4
    if x[32] and x[0] == 48 and x[31] >= 24:
        return 3
    if x[29] >= 48 and (x[0] == 96 or x[37] >= 32):
        return 2
    if x[0] == 96 and x[37] >= 48 and x[11] >= 64:
        return 3
    if x[24] >= 12 or x[25] or x[26] or x[27]:
        return 1
    return 0


def rule_fb(f):
    if f[11] >= 32 and not f[4] and not f[8] and f[2] >= 112:
        return 2
    if f[4] or f[8] or f[1] >= 48:
        return 0
    return 1


def parse_trace(log):
    admits, fbs = [], []
    for line in log.splitlines():
        if line.startswith("v10_admit "):
            toks = list(map(int, line.split()[1:]))
            if len(toks) != 6 + ADMIT_FEATS + 6:
                raise ValueError(f"malformed v10_admit: {len(toks)}")
            admits.append(dict(
                visit=toks[0], key=toks[1], mode=toks[2], pc=toks[3], line=toks[4],
                action=toks[5], x=toks[6:6 + ADMIT_FEATS], scores=toks[6 + ADMIT_FEATS:],
            ))
        elif line.startswith("v10_fb "):
            toks = list(map(int, line.split()[1:]))
            if len(toks) != 3 + FB_FEATS + 3:
                raise ValueError(f"malformed v10_fb: {len(toks)}")
            fbs.append(dict(
                visit=toks[0], key=toks[1], action=toks[2],
                f=toks[3:3 + FB_FEATS], scores=toks[3 + FB_FEATS:],
            ))
    return admits, fbs


def _check_forest(gbdt, nclasses, ntrees, nfeat):
    nodes = gbdt["nodes"]
    roots = gbdt["roots"]
    bias = gbdt["bias"]
    assert len(roots) == nclasses and len(bias) == nclasses
    assert all(len(r) == ntrees for r in roots)
    for feat, thresh, val in nodes:
        if feat == 255:
            assert -32768 <= val <= 32767
        else:
            assert 0 <= feat < nfeat and 0 <= thresh <= 127
            assert 0 <= val and val + 1 < len(nodes)


def export_v10(folder, legacy_h, models):
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    ga, gf = models["gbdt_admit"], models["gbdt_fb"]
    ma, mf = models["mlp_admit"], models["mlp_fb"]
    admit_trees = len(ga["roots"][0])
    fb_trees = len(gf["roots"][0])
    _check_forest(ga, 6, admit_trees, ADMIT_FEATS)
    _check_forest(gf, 3, fb_trees, FB_FEATS)

    lines = [Path(legacy_h).read_text(), "#define RB_NN_V10 1"]
    lines.append(f"enum {{ V10_ADMIT_TREES = {admit_trees}, V10_FB_TREES = {fb_trees} }};")

    def emit_forest(prefix, g, nclasses):
        nstr = ",".join(f"{{{ft},{th},{v}}}" for ft, th, v in g["nodes"])
        rstr = ",".join("{" + ",".join(map(str, row)) + "}" for row in g["roots"])
        bstr = ",".join(map(str, g["bias"]))
        lines.append(f"static const rb_nn_tree_node {prefix}_nodes[] = {{{nstr}}};")
        lines.append(f"static const uint16_t {prefix}_roots[{nclasses}][{len(g['roots'][0])}] = {{{rstr}}};")
        lines.append(f"static const int32_t {prefix}_bias[{nclasses}] = {{{bstr}}};")
        return 4 * len(g["nodes"]) + 2 * nclasses * len(g["roots"][0]) + 4 * nclasses

    def emit_mlp(prefix, layers, shape):
        size = 0
        assert len(layers) == len(shape) - 1
        for j, (n, m) in enumerate(zip(shape, shape[1:]), 1):
            w, b = layers[j - 1]
            assert len(w) == len(b) == m and all(len(row) == n for row in w)
            flat = [v for row in w for v in row]
            assert max(map(abs, flat)) <= 127 and max(map(abs, b)) <= 2**20
            lines.append(f"static const int8_t {prefix}_w{j}[] = {{{','.join(map(str, flat))}}};")
            lines.append(f"static const int32_t {prefix}_b{j}[] = {{{','.join(map(str, b))}}};")
            size += n * m + 4 * m
        return size

    sizes = dict(
        gbdt_admit=emit_forest("v10_admit", ga, 6),
        gbdt_fb=emit_forest("v10_fb", gf, 3),
        mlp_admit=emit_mlp("v10a", ma, MLP_ADMIT_SHAPE),
        mlp_fb=emit_mlp("v10f", mf, MLP_FB_SHAPE),
    )
    sizes["gbdt_total"] = sizes["gbdt_admit"] + sizes["gbdt_fb"]
    sizes["mlp_total"] = sizes["mlp_admit"] + sizes["mlp_fb"]
    save(folder / "v10_models.json", models)
    tmp = folder / "v10.tmp"
    tmp.write_text("\n".join(lines) + "\n")
    tmp.replace(folder / "v10.h")
    return sizes


def verify_v10(build, folder):
    models = json.loads((Path(folder) / "v10_models.json").read_text())
    rng = random.Random(10101)
    x_rows = [[0] * ADMIT_FEATS, [127] * ADMIT_FEATS] + [
        [rng.randrange(128) for _ in range(ADMIT_FEATS)] for _ in range(1024)
    ]
    f_rows = [[0] * FB_FEATS, [127] * FB_FEATS] + [
        [rng.randrange(128) for _ in range(FB_FEATS)] for _ in range(1024)
    ]
    lines = []
    for x, f in zip(x_rows, f_rows, strict=True):
        ga, gs = predict_gbdt_admit(models["gbdt_admit"], x)
        gfa, gfs = predict_gbdt_fb(models["gbdt_fb"], f)
        ma, ms = predict_mlp_admit(models["mlp_admit"], x)
        mfa, mfs = predict_mlp_fb(models["mlp_fb"], f)
        lines.append(" ".join(map(str, x + f + [ga] + gs + [gfa] + gfs + [ma] + ms + [mfa] + mfs)))
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "verify_v10"
        src = Path(tmp) / "verify_v10.c"
        src.write_text(r"""
#include <stdint.h>
#include <stdio.h>
#include <time.h>
extern unsigned rb_neural_v10_gbdt_admit(const uint8_t *, int32_t *);
extern unsigned rb_neural_v10_gbdt_fb(const uint8_t *, int32_t *);
extern unsigned rb_neural_v10_mlp_admit(const uint8_t *, int32_t *, unsigned);
extern unsigned rb_neural_v10_mlp_fb(const uint8_t *, int32_t *);
static double bench_ns(clock_t d, unsigned n) {
    return 1e9 * (double)d / (double)CLOCKS_PER_SEC / (double)n;
}
int main(void) {
    uint8_t X[1026][48], F[1026][16];
    for (unsigned i = 0; i < 1026; ++i) {
        int v, ea, es[6], efa, efs[3];
        int32_t s[6], fs[3];
        for (unsigned j = 0; j < 48; ++j) { if (scanf("%d", &v) != 1) return 2; X[i][j] = (uint8_t)v; }
        for (unsigned j = 0; j < 16; ++j) { if (scanf("%d", &v) != 1) return 2; F[i][j] = (uint8_t)v; }
        if (scanf("%d", &ea) != 1) return 2;
        for (unsigned j = 0; j < 6; ++j) if (scanf("%d", &es[j]) != 1) return 2;
        if (rb_neural_v10_gbdt_admit(X[i], s) != (unsigned)ea) return 10;
        for (unsigned j = 0; j < 6; ++j) if (s[j] != es[j]) return 11;
        if (scanf("%d", &efa) != 1) return 2;
        for (unsigned j = 0; j < 3; ++j) if (scanf("%d", &efs[j]) != 1) return 2;
        if (rb_neural_v10_gbdt_fb(F[i], fs) != (unsigned)efa) return 12;
        for (unsigned j = 0; j < 3; ++j) if (fs[j] != efs[j]) return 13;
        if (scanf("%d", &ea) != 1) return 2;
        for (unsigned j = 0; j < 6; ++j) if (scanf("%d", &es[j]) != 1) return 2;
        for (unsigned sc = 0; sc <= 1; ++sc) {
            if (rb_neural_v10_mlp_admit(X[i], s, sc) != (unsigned)ea) return 14;
            for (unsigned j = 0; j < 6; ++j) if (s[j] != es[j]) return 15;
        }
        if (scanf("%d", &efa) != 1) return 2;
        for (unsigned j = 0; j < 3; ++j) if (scanf("%d", &efs[j]) != 1) return 2;
        if (rb_neural_v10_mlp_fb(F[i], fs) != (unsigned)efa) return 16;
        for (unsigned j = 0; j < 3; ++j) if (fs[j] != efs[j]) return 17;
    }
    int32_t s[6], fs[3];
    volatile unsigned sink = 0;
    const unsigned N = 40000;
    clock_t t = clock();
    for (unsigned i = 0; i < N; ++i) sink += rb_neural_v10_gbdt_admit(X[i % 1026], s);
    double g_admit = bench_ns(clock() - t, N);
    t = clock();
    for (unsigned i = 0; i < N; ++i) sink += rb_neural_v10_gbdt_fb(F[i % 1026], fs);
    double g_fb = bench_ns(clock() - t, N);
    t = clock();
    for (unsigned i = 0; i < N; ++i) sink += rb_neural_v10_mlp_admit(X[i % 1026], s, 0);
    double m_admit = bench_ns(clock() - t, N);
    t = clock();
    for (unsigned i = 0; i < N; ++i) sink += rb_neural_v10_mlp_admit(X[i % 1026], s, 1);
    double m_admit_sc = bench_ns(clock() - t, N);
    t = clock();
    for (unsigned i = 0; i < N; ++i) sink += rb_neural_v10_mlp_fb(F[i % 1026], fs);
    double m_fb = bench_ns(clock() - t, N);
    printf("%.1f %.1f %.1f %.1f %.1f\n", g_admit, g_fb, m_admit, m_admit_sc, m_fb);
    return 0;
}
""")
        subprocess.run(
            ["cc", "-O2", src, Path(build) / "librubycore.a", "-lm", "-pthread", "-o", exe],
            check=True,
        )
        p = subprocess.run([exe], input="\n".join(lines), text=True, capture_output=True, check=True)
    vals = list(map(float, p.stdout.split()))
    return dict(zip(("gbdt_admit", "gbdt_fb", "mlp_admit", "mlp_admit_scalar", "mlp_fb"), vals, strict=True))


def _rand_forest(rng, nclasses, ntrees, nfeat):
    nodes = []
    roots = []
    for _ in range(nclasses):
        class_roots = []
        for _ in range(ntrees):
            r = len(nodes)
            class_roots.append(r)
            # Depth-2 complete tree: 1 root + 2 children + 4 leaves = 7 nodes
            nodes.append([rng.randrange(nfeat), rng.randrange(128), r + 1])
            nodes.append([rng.randrange(nfeat), rng.randrange(128), r + 3])
            nodes.append([rng.randrange(nfeat), rng.randrange(128), r + 5])
            for _ in range(4):
                nodes.append([255, 0, rng.randint(-400, 400)])
        roots.append(class_roots)
    bias = [rng.randint(-200, 200) for _ in range(nclasses)]
    return dict(nodes=nodes, roots=roots, bias=bias)


def _rand_mlp(rng, shape):
    return [
        ([[rng.randint(-127, 127) for _ in range(n)] for _ in range(m)],
         [rng.randint(-4096, 4096) for _ in range(m)])
        for n, m in zip(shape, shape[1:])
    ]


def fixture(folder):
    folder = Path(folder)
    rng = random.Random(10009)
    models = dict(
        gbdt_admit=_rand_forest(rng, 6, 4, ADMIT_FEATS),
        gbdt_fb=_rand_forest(rng, 3, 4, FB_FEATS),
        mlp_admit=_rand_mlp(rng, MLP_ADMIT_SHAPE),
        mlp_fb=_rand_mlp(rng, MLP_FB_SHAPE),
    )
    return export_v10(folder, folder / "group.h", models)


def prepare(build, path, row):
    path.write_text(row["source"])
    row["checksum"] = int(run([Path(build) / "ruby-core", path]).stdout)
    idle, _ = measure(build, path, row["checksum"], row["count"], "idle")
    row["steps"] = idle["vm_steps"]


def _propose_plans(row, previous):
    """Build compact causal intervention candidates covering both admit & per-site feedback."""
    admits = row["admits"]
    fbs = row.get("fbs") or []
    n_sites = len(admits)
    rng = random.Random(10077 + row["index"])
    modes = ["v10-0", "v10-1", "v10-2", "v10-3", "v10-4", "v10-5", "v10-rule"]

    # Targeted Stage-1 interventions (tail char repeats for sites >= len(plan))
    if n_sites >= 2:
        callees = [i for i, a in enumerate(admits) if a["mode"] == 2]
        if callees:
            if n_sites <= 28:
                for ca in (2, 3, 4):
                    p = "".join(str(ca) if a["mode"] == 2 else "1" for a in admits)
                    modes.append("v10-p" + p)
            else:
                # Polymorphic hierarchy: keep hot core/base sites compiled, vary tail!
                # Also explicitly test skipping core sites (negative causal contrast).
                modes.extend(["v10-p40", "v10-p040"])
                for k in (2, 4, 6):
                    for ca in (2, 3, 4):
                        modes.append("v10-p" + ("1" * k) + str(ca))
        exits = [i for i, a in enumerate(admits) if a["x"][14] >= 64 or a["x"][12] >= 16]
        if exits and len(exits) < n_sites and n_sites <= 28:
            p = "".join("4" if (a["x"][14] >= 64 or a["x"][12] >= 16) else "1" for a in admits)
            modes.append("v10-p" + p)
        if n_sites <= 28:
            # Direct single-site counterfactual mutations (up to 3 diverse focal sites)
            prio = []
            for pred in (
                lambda a: a["x"][26] > 0 or a["x"][24] >= 12,
                lambda a: a["x"][12] > 0,
                lambda a: a["mode"] == 2,
            ):
                cand = [i for i, a in enumerate(admits) if pred(a) and i not in prio]
                if cand:
                    prio.append(rng.choice(cand))
            rest = [i for i in range(n_sites) if i not in prio]
            while len(prio) < min(3, n_sites) and rest:
                pick = rng.choice(rest)
                prio.append(pick)
                rest.remove(pick)
            for idx in prio:
                for act in (1, 2, 3, 4):
                    p = ["0"] * n_sites
                    p[idx] = str(act)
                    modes.append("v10-p" + "".join(p))

    # Isolated per-site Stage-2 feedback interventions using '9' = default for untouched sites!
    if fbs:
        key_to_idx = {}
        for i, a in enumerate(admits):
            if "key" in a and a["key"] not in key_to_idx:
                key_to_idx[a["key"]] = i
        site_stats = {}
        for fb in fbs:
            sidx = key_to_idx.get(fb.get("key"))
            if sidx is not None and sidx < 30:
                st = site_stats.setdefault(sidx, [0, 0])
                st[0] += fb["f"][2]  # sides
                st[1] += fb["f"][1]  # finishes
        # Pick up to 3 focal feedback sites: prioritize bailing sites AND clean sites for contrast
        fb_focal = []
        bailing = [i for i, (sd, _) in site_stats.items() if sd > 0]
        clean = [i for i, (sd, fn) in site_stats.items() if sd == 0 and fn > 0]
        if bailing:
            fb_focal.append(max(bailing, key=lambda i: site_stats[i][0]))
        if clean:
            fb_focal.append(max(clean, key=lambda i: site_stats[i][1]))
        for i in sorted(site_stats):
            if i not in fb_focal and len(fb_focal) < 3:
                fb_focal.append(i)
        if len(site_stats) <= 1:
            modes.extend(["v10-f0", "v10-f1", "v10-f2"])
        for sidx in fb_focal:
            # Pad to sidx + 2 ending with '9' so tail-repeat leaves sites > sidx at default!
            for fa in (0, 1, 2):
                fplan = ["9"] * (sidx + 2)
                fplan[sidx] = str(fa)
                modes.append("v10-p0:" + "".join(fplan))

    if previous and n_sites <= 28:
        for key, fn in (("gbdt_admit", predict_gbdt_admit), ("mlp_admit", predict_mlp_admit)):
            if key in previous:
                p = "".join(str(fn(previous[key], a["x"])[0]) for a in admits)
                modes.append("v10-p" + p)
    return list(dict.fromkeys(modes))


def v10_batch(build, path, row, modes):
    """Run ruby-steady --batch in bounded chunks with generous timeout."""
    out = []
    # Keep per-call fork count modest (<= 24) to stay well below timeouts.
    for start in range(0, len(modes), 24):
        chunk = modes[start:start + 24]
        env = {k: v for k, v in os.environ.items() if not k.startswith(("RB_JIT", "RB_NEURAL"))}
        env.update(RB_JIT="direct", RB_NEURAL="base")
        cmd = [
            str(Path(build) / "ruby-steady"), str(path), row.get("marker", "# measure"),
            str(row["checksum"]), str(row["count"]), "--batch", *chunk,
        ]
        p = subprocess.run(cmd, text=True, capture_output=True, timeout=60, env=env)
        if p.returncode:
            raise RuntimeError(f"v10_batch failed status={p.returncode}: {p.stderr[-400:]}")
        parts = p.stdout.split("checksum=")
        if parts[0] or len(parts) != 1 + len(chunk):
            raise ValueError(f"incomplete v10_batch: got {len(parts) - 1}, want {len(chunk)}")
        for mode, body in zip(chunk, parts[1:], strict=True):
            m = {
                k: float(v) if "." in v else int(v)
                for k, v in (tok.split("=", 1) for tok in ("checksum=" + body).split() if "=" in tok)
            }
            if (m["checksum"] != row["checksum"] or m["iterations"] != row["count"] or
                    m["vm_steps"] != row["steps"] or not math.isfinite(m["cpu_ms"]) or m["cpu_ms"] <= 0):
                raise ValueError(f"invalid {mode} sample on {row['index']}")
            out.append(m)
    return out


def qualify(build, path, row, previous, rounds=4):
    prepare(build, path, row)
    m, log = measure(build, path, row["checksum"], row["count"], "v10-trace")
    if m["vm_steps"] != row["steps"]:
        raise ValueError(f"v10-trace vm_steps mismatch on {row['index']}")
    admits, fbs = parse_trace(log)
    if not admits:
        row["status"] = "empty"
        return
    row.update(
        status="ok",
        admits=[dict(key=a["key"], mode=a["mode"], pc=a["pc"], line=a["line"], x=a["x"]) for a in admits],
        fbs=[dict(key=fb["key"], f=fb["f"]) for fb in fbs],
    )
    if row["split"] != "train":
        return
    candidates = _propose_plans(row, previous)
    seq = list(ordered(candidates, rounds, 10211 + row["index"]))
    times = {k: [] for k in candidates}
    stats = {}
    for mode, sample in zip(seq, v10_batch(build, path, row, seq), strict=True):
        times[mode].append(round(sample["cpu_ms"] * 1e6))
        if mode not in stats:
            stats[mode] = dict(
                code_bytes=sample["code_bytes"],
                exits=sample["exits"],
                helpers=sample["helpers"],
                native=sample["native"],
                collections=sample["collections"],
                gc_units=sample["gc_units"],
                admit=[sample[f"v10_a{i}"] for i in range(6)],
                fb=[sample[f"v10_f{i}"] for i in range(3)],
            )
    row["times"] = times
    row["stats"] = stats


def records(root, goal, split):
    for path in sorted((Path(root) / "replay").glob("batch-*.json")):
        start = int(path.stem.split("-")[1])
        if start >= goal:
            continue
        for row in json.loads(path.read_text()):
            if row["index"] < goal and row["split"] == split and row["status"] == "ok":
                yield row


def collect(build, root, goal, previous=None, rounds=4):
    root = Path(root)
    replay = root / "replay"
    replay.mkdir(parents=True, exist_ok=True)
    files = sorted(replay.glob("batch-*.json"))
    first = json.loads(files[-1].read_text())[-1]["index"] + 1 if files else 0
    prior = json.loads(Path(previous).read_text()) if previous and Path(previous).exists() else {}
    print(f"v10_collect resume={first} goal={goal}", flush=True)
    t0 = time.monotonic()
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "sample.rb"
        for j in range(first, goal, 20):
            if (replay / "STOP").exists():
                return
            batch = []
            for i in range(j, min(j + 20, goal)):
                row = program(i)
                try:
                    qualify(build, path, row, prior, rounds=rounds)
                except Exception as exc:
                    save(root / "failure.json", dict(row, reason=str(exc)))
                    raise
                batch.append(row)
            save(replay / f"batch-{j:07}.json", batch)
            print(
                f"checkpoint={j + len(batch)} elapsed={time.monotonic() - t0:.1f}s "
                f"ok={sum(r['status'] == 'ok' for r in batch)}/20",
                flush=True,
            )


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build", type=Path)
    cli.add_argument("root", type=Path, nargs="?")
    cli.add_argument("goal", type=int, nargs="?")
    cli.add_argument("--previous", type=Path)
    cli.add_argument("--rounds", type=int, default=4)
    a = cli.parse_args()
    if a.root is None:
        print("V10 fixture sizes:", fixture(a.build))
    else:
        os.sched_setaffinity(0, {min(os.sched_getaffinity(0))})
        collect(a.build, a.root, a.goal, a.previous, rounds=a.rounds)
