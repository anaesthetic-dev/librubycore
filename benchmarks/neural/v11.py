"""V11 Tier-2 compositional GBDT cost model: export, verify, collect, and evaluate."""
import argparse
import json
import math
import os
from pathlib import Path
import random
import re
import statistics
import subprocess
import sys
import tempfile

from v11_cases import ALL_FAMILIES, program

V11_FEATS = 32
V11_ACTIONS = 8
V11_TREES = 16
V11_CAND_PLANS = (0x000, 0x003, 0x0bf, 0x1bf, 0x6bf, 0x7bf, 0xfbf, 0xfff)
V11_ACTION_NAMES = ("skip", "inl", "opt", "retire", "virt", "virt_ret", "full", "full_nh")

V11_FEAT_NAMES = (
    "mode", "ir_len", "regs", "locals", "site_hits", "t1_size", "versions", "penalty",
    "call_ruby", "edge_1", "edge_2", "edge_poly", "class_new", "op_hash", "op_array",
    "hash_ops", "hash_fresh", "ivar_ops", "fix_ops", "branch_ops", "helper_ops",
    "helper_ratio", "exit_ops", "super_kw", "str_ops", "ir_flags", "cache_kib",
    "body_compiled", "side_exits", "body_side_exits", "collections", "callee_small",
)


def eval_forest(nodes, roots, x, nfeat=V11_FEATS):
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


def predict_gbdt(gbdt, x):
    nodes = gbdt["nodes"]
    scores = [
        gbdt["bias"][a] + eval_forest(nodes, gbdt["roots"][a], x, V11_FEATS)
        for a in range(V11_ACTIONS)
    ]
    best = 0
    for a in range(1, V11_ACTIONS):
        if scores[a] > scores[best]:
            best = a
    return best, scores


def rule_v11(x):
    """Simple hand-crafted Tier-2 heuristic baseline over the 32 site features."""
    if x[7] >= 32 and x[29] >= 16:
        return 3
    has_alloc = x[12] > 0 or x[13] > 0 or x[14] > 0
    has_inl = x[9] > 0 and x[31] > 0
    # Skip Tier-2 on cold/large ORM swarms with no virtualizable allocs or small inlines
    if x[27] >= 32 and not has_alloc and not has_inl:
        return 0
    if has_alloc:
        return 5  # 0x7bf: INLINE + PIC2 + ESCAPE + XREGS + ALIAS + LICM + VHASH + VOBJ + RETIRE
    if x[29] >= 32:
        return 3  # 0x1bf: TIER2_RETIRE
    if has_inl:
        return 1 if x[10] == 0 else 5
    return 0


def parse_v11_trace(log):
    """Parse `v11_t2_site` lines printed by RB_NEURAL=v11-trace / v11-log-*."""
    sites = []
    for line in log.splitlines():
        if not line.startswith("v11_t2_site "):
            continue
        toks = list(map(int, line.split()[1:]))
        if len(toks) != 6 + V11_FEATS + V11_ACTIONS:
            raise ValueError(f"malformed v11_t2_site: {len(toks)}")
        sites.append(dict(
            visit=toks[0], key=toks[1], mode=toks[2], pc=toks[3], line=toks[4],
            action=toks[5],
            x=toks[6:6 + V11_FEATS],
            scores=toks[6 + V11_FEATS:],
        ))
    return sites


def fixture_model():
    """Deterministic compact GBDT fixture for CI verification of all 8 actions."""
    nodes = []
    roots = []
    bias = [0, -10, -20, -15, -25, -5, -18, -30]
    rng = random.Random(11011)
    for a in range(V11_ACTIONS):
        ar = []
        for t in range(V11_TREES):
            r = len(nodes)
            ar.append(r)
            feat = (a * 3 + t * 5) % V11_FEATS
            thresh = rng.randint(8, 100)
            v_lo = rng.randint(-60, 60)
            v_hi = rng.randint(-60, 60)
            nodes.append([feat, thresh, r + 1])
            nodes.append([255, 0, v_lo])
            nodes.append([255, 0, v_hi])
        roots.append(ar)
    return dict(
        version=11,
        feats=V11_FEATS,
        actions=V11_ACTIONS,
        trees=V11_TREES,
        cand_plans=list(V11_CAND_PLANS),
        bias=bias,
        roots=roots,
        nodes=nodes,
    )


def export_v11(legacy_header, model, out_header, out_json=None):
    """Append RB_NN_V11 integer GBDT tables onto legacy_header (v10.h)."""
    legacy_text = Path(legacy_header).read_text() if legacy_header and Path(legacy_header).exists() else ""
    nodes = model["nodes"]
    roots = model["roots"]
    bias = model["bias"]
    lines = [legacy_text.rstrip(), "", "/* Generated V11 Tier-2 Compiled Integer GBDT Cost Model */",
             "#ifndef RB_NN_V11", "#define RB_NN_V11 1",
             f"enum {{ V11_FEATS = {V11_FEATS}, V11_ACTIONS = {V11_ACTIONS}, V11_TREES = {V11_TREES} }};",
             f"static const int32_t v11_gbdt_bias[{V11_ACTIONS}] = {{" +
             ", ".join(str(int(b)) for b in bias) + "};",
             f"static const uint16_t v11_gbdt_roots[{V11_ACTIONS}][{V11_TREES}] = {{"]
    for a in range(V11_ACTIONS):
        lines.append("    {" + ", ".join(str(int(r)) for r in roots[a]) + "},")
    lines.append("};")
    lines.append(f"static const rb_nn_tree_node v11_gbdt_nodes[{len(nodes)}] = {{")
    for i in range(0, len(nodes), 6):
        chunk = ", ".join(f"{{{n[0]},{n[1]},{n[2]}}}" for n in nodes[i:i + 6])
        lines.append("    " + chunk + ",")
    lines.append("};")
    lines.append("#endif /* RB_NN_V11 */")
    Path(out_header).parent.mkdir(parents=True, exist_ok=True)
    Path(out_header).write_text("\n".join(lines) + "\n")
    if out_json:
        Path(out_json).write_text(json.dumps(model, separators=(",", ":")))
    return len(nodes) * 4 + V11_ACTIONS * V11_TREES * 2 + V11_ACTIONS * 4


def make_fixture(out_dir):
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    legacy = out / "v10.h"
    if not legacy.exists():
        raise FileNotFoundError(f"expected v10.h fixture in {out}")
    model = fixture_model()
    export_v11(legacy, model, out / "v11.h", out / "v11_model.json")
    rng = random.Random(11022)
    vecs = [[0] * V11_FEATS, [127] * V11_FEATS]
    for _ in range(1024):
        vecs.append([rng.randint(0, 127) for _ in range(V11_FEATS)])
    (out / "v11_vectors.json").write_text(json.dumps(vecs))


def verify_v11(build, folder):
    """Verify bit-exact C == Python GBDT integer scores across 1,026 vectors and measure ns/call."""
    folder = Path(folder)
    model = json.loads((folder / "v11_model.json").read_text())
    vecs = json.loads((folder / "v11_vectors.json").read_text())
    lines = []
    for x in vecs:
        act, sc = predict_gbdt(model, x)
        lines.append(" ".join(map(str, x + [act] + sc)))
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "verify_v11.c"
        exe = Path(td) / "verify_v11"
        src.write_text(r"""
#include <stdint.h>
#include <stdio.h>
#include <time.h>
extern unsigned rb_neural_v11_gbdt(const uint8_t *, int32_t *);
int main(void) {
    uint8_t xs[1026][32];
    int32_t sc[8], exp[8];
    unsigned act, eact, n = 0;
    while (n < 1026) {
        unsigned v;
        if (scanf("%u", &v) != 1) break;
        xs[n][0] = (uint8_t)v;
        for (int i = 1; i < 32; ++i) { if (scanf("%u", &v) != 1) return 1; xs[n][i] = (uint8_t)v; }
        if (scanf("%u", &eact) != 1) return 1;
        for (int a = 0; a < 8; ++a) if (scanf("%d", &exp[a]) != 1) return 1;
        act = rb_neural_v11_gbdt(xs[n], sc);
        if (act != eact) { fprintf(stderr, "v11 act mismatch at %u: %u != %u\n", n, act, eact); return 1; }
        for (int a = 0; a < 8; ++a)
            if (sc[a] != exp[a]) {
                fprintf(stderr, "v11 score mismatch at %u[%d]: %d != %d\n", n, a, sc[a], exp[a]);
                return 1;
            }
        ++n;
    }
    struct timespec t0, t1;
    volatile uint64_t sink = 0;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t0);
    for (int rep = 0; rep < 200; ++rep)
        for (unsigned i = 0; i < n; ++i) sink += rb_neural_v11_gbdt(xs[i], sc);
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t1);
    double ns = ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / (200.0 * n);
    printf("verified=%u ns=%.1f sink=%llu\n", n, ns, (unsigned long long)sink);
    return n == 1026 ? 0 : 1;
}
""")
        lib = Path(build) / "librubycore.a"
        try:
            subprocess.run(["cc", "-O2", str(src), str(lib), "-lm", "-lpthread", "-o", str(exe)],
                           check=True, capture_output=True)
        except subprocess.CalledProcessError:
            subprocess.run(["cc", "-O2", "-flto=auto", str(src), str(lib), "-lm", "-lpthread", "-o", str(exe)],
                           check=True)
        p = subprocess.run([str(exe)], input="\n".join(lines) + "\n", text=True, capture_output=True, check=True)
        m = re.search(r"ns=([0-9.]+)", p.stdout)
        return float(m.group(1)) if m else 0.0


def _discover(build, path, marker):
    env = {k: v for k, v in os.environ.items() if not k.startswith(("RB_JIT", "RB_NEURAL"))}
    env["RB_JIT"] = "off"
    chk = subprocess.check_output(
        [str(Path(build) / "ruby-core"), str(path)], env=env, text=True, timeout=30
    ).strip().splitlines()[-1].strip()
    env["RB_JIT"] = "off"
    out = subprocess.check_output(
        [str(Path(build) / "ruby-steady"), str(path), marker, chk, "1", "--cold"],
        env=env, text=True, timeout=30,
    )
    m_steps = re.search(r"vm_steps=(\d+)", out)
    return chk, int(m_steps.group(1))


def run_batch(build, path, marker, chk, count, modes, warm=False, expected_steps=None):
    """Run tightly interleaved ruby-steady --batch / --batch-warm and parse cpu_ms & counters."""
    out_rows = []
    flag = "--batch-warm" if warm else "--batch"
    for start in range(0, len(modes), 24):
        chunk = modes[start:start + 24]
        env = {k: v for k, v in os.environ.items() if not k.startswith(("RB_JIT", "RB_NEURAL"))}
        env["RB_JIT"] = "direct"
        cmd = [str(Path(build) / "ruby-steady"), str(path), marker, str(chk), str(count), flag, *chunk]
        p = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=90)
        if p.returncode != 0:
            raise RuntimeError(f"ruby-steady batch failed ({p.returncode}): {p.stderr[-400:]}")
        parts = p.stdout.split("checksum=")
        if parts[0] or len(parts) != 1 + len(chunk):
            raise ValueError(f"incomplete batch: got {len(parts) - 1}, want {len(chunk)}")
        for mode, body in zip(chunk, parts[1:], strict=True):
            m = {}
            for tok in ("checksum=" + body).split():
                if "=" in tok:
                    k, v = tok.split("=", 1)
                    try:
                        m[k] = float(v) if "." in v else int(v)
                    except ValueError:
                        m[k] = v
            if str(m.get("checksum")) != str(chk):
                raise ValueError(f"checksum mismatch on {mode}: {m.get('checksum')} != {chk}")
            if expected_steps is not None and m.get("vm_steps") != expected_steps:
                raise ValueError(f"vm_steps mismatch on {mode}: {m.get('vm_steps')} != {expected_steps}")
            out_rows.append(m)
    return out_rows


def ordered_rounds(candidates, rounds, seed):
    rng = random.Random(seed)
    seq = []
    for r in range(rounds):
        perm = list(candidates)
        rng.shuffle(perm)
        if r % 2 == 1:
            perm.reverse()
        seq.extend(perm)
    return seq


def collect_one(build, row, rounds=4, prev_model=None):
    """Trace Tier-2 sites and collect causal paired timings for one V11 program."""
    with tempfile.TemporaryDirectory() as td:
        src_path = Path(td) / f"case_{row['index']}.rb"
        src_path.write_text(row["source"])
        chk, steps_1 = _discover(build, src_path, row["marker"])
        warm = row["lifetime"].startswith("warm")
        count = row["count"]
        # Run v11-trace with the same warm/cold mode to observe exact Tier-2 sites!
        env = {k: v for k, v in os.environ.items() if not k.startswith(("RB_JIT", "RB_NEURAL"))}
        env.update(RB_JIT="direct", RB_NEURAL="v11-trace")
        cmd = [str(Path(build) / "ruby-steady"), str(src_path), row["marker"], chk, str(count)]
        if not warm:
            cmd.append("--cold")
        p = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60, check=True)
        sites = parse_v11_trace(p.stderr + "\n" + p.stdout)
        m_st = re.search(r"vm_steps=(\d+)", p.stdout)
        expected_steps = int(m_st.group(1))
        out = dict(
            index=row["index"], family=row["family"], archetype=row["archetype"],
            split=row["split"], lifetime=row["lifetime"], warm=warm,
            count=count, checksum=chk, steps=expected_steps,
            sites=[dict(key=s["key"], mode=s["mode"], pc=s["pc"], line=s["line"], x=s["x"]) for s in sites],
        )
        if not sites:
            out["status"] = "empty"
            return out
        out["status"] = "ok"
        if row["split"] != "train":
            return out

        # Candidate plans: all 8 uniform actions + targeted per-site mutations!
        cands = [f"v11-{a}" for a in range(V11_ACTIONS)]
        n_sites = len(sites)
        if 2 <= n_sites <= 8:
            # Focus up to 2 most informative sites (allocs / calls / bailouts / highest hits)
            ranked = sorted(
                range(n_sites),
                key=lambda i: (sites[i]["x"][12] + sites[i]["x"][13] + sites[i]["x"][14] +
                               sites[i]["x"][9] + sites[i]["x"][7] + sites[i]["x"][4]),
                reverse=True,
            )[:2]
            for sidx in ranked:
                for act in (1, 3, 5, 6, 7):
                    digits = ["0"] * n_sites
                    digits[sidx] = str(act)
                    cands.append("v11-m" + "".join(digits))
        if prev_model is not None and n_sites <= 16:
            digits = [str(predict_gbdt(prev_model, s["x"])[0]) for s in sites]
            cands.append("v11-m" + "".join(digits))
        cands = list(dict.fromkeys(cands))

        seq = ordered_rounds(cands, rounds, 11311 + row["index"])
        samples = run_batch(build, src_path, row["marker"], chk, count, seq,
                            warm=warm, expected_steps=expected_steps)
        times = {c: [] for c in cands}
        for c, sm in zip(seq, samples, strict=True):
            times[c].append(round(sm["cpu_ms"] * 1e6))
        out["times"] = times
        return out


def eval_panel(build, indices_families, policies, rounds=8):
    """Evaluate a panel of synthetic cases via tight 2-policy AB/BA against base JIT."""
    results = {p: [] for p in policies}
    with tempfile.TemporaryDirectory() as td:
        for idx, fam in indices_families:
            row = program(idx, fam)
            src_path = Path(td) / f"eval_{idx}_{fam}.rb"
            src_path.write_text(row["source"])
            chk, _ = _discover(build, src_path, row["marker"])
            warm = row["lifetime"].startswith("warm")
            for pol in policies:
                seq = []
                for r in range(rounds):
                    seq.extend(["", pol] if r % 2 == 0 else [pol, ""])
                samples = run_batch(build, src_path, row["marker"], chk, row["count"], seq, warm=warm)
                steps = {s["vm_steps"] for s in samples}
                assert len(steps) == 1, f"vm_steps mismatch on {idx}/{fam}/{pol}: {steps}"
                ratios = []
                for r in range(rounds):
                    a, b = samples[2 * r]["cpu_ms"], samples[2 * r + 1]["cpu_ms"]
                    base_t, pol_t = (a, b) if r % 2 == 0 else (b, a)
                    ratios.append(pol_t / base_t)
                results[pol].append(dict(
                    index=idx, family=fam, archetype=row["archetype"], warm=warm,
                    ratio=statistics.median(ratios),
                    wins=sum(1 for x in ratios if x < 1.0),
                ))
    summary = {}
    for pol, rows in results.items():
        gm = math.exp(sum(math.log(r["ratio"]) for r in rows) / max(1, len(rows)))
        wins = sum(1 for r in rows if r["ratio"] < 1.0)
        by_arch = {}
        for r in rows:
            by_arch.setdefault(r["archetype"], []).append(r["ratio"])
        summary[pol] = dict(
            saved_pct=(1.0 - gm) * 100.0,
            wins=wins,
            total=len(rows),
            by_arch={k: (1.0 - math.exp(sum(math.log(v) for v in vs) / len(vs))) * 100.0
                     for k, vs in sorted(by_arch.items())},
        )
    return summary, results


if __name__ == "__main__":
    if len(sys.argv) == 2 and not sys.argv[1].startswith("-"):
        make_fixture(sys.argv[1])
        print(f"v11 fixture generated in {sys.argv[1]}")
    else:
        ap = argparse.ArgumentParser()
        ap.add_argument("--fixture", help="Generate deterministic V11 fixture in directory")
        args = ap.parse_args()
        if args.fixture:
            make_fixture(args.fixture)
