"""End-to-end V10 CI verification: GBDT/MLP C parity, shadow parity, modes, escape & reuse."""
import json
from pathlib import Path
import sys
import tempfile

from group import batch as v9_batch
from lab import measure
from v10 import (
    ADMIT_ACTIONS, FB_ACTIONS, parse_trace,
    predict_gbdt_admit, predict_gbdt_fb, predict_mlp_admit, predict_mlp_fb,
    prepare, verify_v10,
)
from v10_cases import program

build, fixture = map(Path, sys.argv[1:3])
models = json.loads((fixture / "v10_models.json").read_text())
speeds = verify_v10(build, fixture)
print("V10 inference ns:", speeds)

with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "sample.rb"

    # 1. Check exact Python <-> C live parity & shadow invariance across all 6 archetypes!
    archetypes_seen = set()
    for idx in range(18):
        r = program(idx)
        archetypes_seen.add(r["archetype"])
        prepare(build, path, r)
        base, shadow, gbdt, mlp, rule = v9_batch(
            build, path, r, ["base", "v10-shadow", "v10-gbdt", "v10-mlp", "v10-rule"]
        )
        for key in ("code_bytes", "native", "exits", "helpers"):
            assert base[key] == shadow[key], f"shadow diverged on {r['family']} {key}: {base[key]} vs {shadow[key]}"
        assert shadow["nn_infers"] > 0
        for tag, a_fn, f_fn, ak, fk in (
            ("gbdt", predict_gbdt_admit, predict_gbdt_fb, "gbdt_admit", "gbdt_fb"),
            ("mlp", predict_mlp_admit, predict_mlp_fb, "mlp_admit", "mlp_fb"),
        ):
            m, log = measure(build, path, r["checksum"], r["count"], f"v10-log-{tag}")
            assert m["vm_steps"] == r["steps"]
            admits, fbs = parse_trace(log)
            assert admits, f"expected admits on {r['family']}"
            for a in admits:
                assert a_fn(models[ak], a["x"]) == (a["action"], a["scores"])
            for fb in fbs:
                assert f_fn(models[fk], fb["f"]) == (fb["action"], fb["scores"])
    assert len(archetypes_seen) == 6

    # 2. Verify loop dead-after-loop Array scalar replacement reduces GC allocations in v10-1!
    churn = dict(index=0, count=2, marker="# measure", source="""class Box
  def initialize(a, b); @a = a; @b = b; end
  def fold; @a * 3 + @b; end
end
# measure
acc = 0; i = 0
while i < 600
  j = 0; sub = 0
  while j < 4
    bx = Box.new(i % 73, j * 5)
    arr = [bx.fold, i % 13, j + 1]
    sub = sub + arr[0] + arr[1] + arr[2]
    j = j + 1
  end
  acc = (acc * 31 + sub) % 1000003
  i = i + 1
end
acc
""")
    prepare(build, path, churn)
    m0, m1 = v9_batch(build, path, churn, ["base", "v10-1"])
    assert m0["vm_steps"] == m1["vm_steps"]
    assert m1["gc_units"] < m0["gc_units"], f"expected lower gc_units: {m1['gc_units']} vs {m0['gc_units']}"

    # 3. Verify reactive defer + wake-on-reuse works on loops (v10-3)!
    short_loop = dict(index=1, count=1, marker="# measure", source="""class Demo
  def step(x); v = [x, x + 1]; v[0] + v[1] + 7; end
end
# measure
d = Demo.new; i = 0; t = 0
while i < 110
  t = (t + d.step(i)) % 1000003
  i = i + 1
end
t
""")
    prepare(build, path, short_loop)
    cold_d, = v9_batch(build, path, short_loop, ["v10-3"])
    assert cold_d["v10_a3"] >= 1 and cold_d["nn_wakes"] == 0
    short_loop["count"] = 3
    prepare(build, path, short_loop)
    warm_d, = v9_batch(build, path, short_loop, ["v10-3"])
    assert warm_d["nn_wakes"] >= 1 and warm_d["native"] > 0

    # 4. Verify all 6 uniform admit actions, 3 feedback actions, and per-site fb plans!
    for mode in ("v10-0", "v10-1", "v10-2", "v10-3", "v10-4", "v10-5",
                 "v10-f0", "v10-f1", "v10-f2", "v10-p0:29"):
        m, = v9_batch(build, path, short_loop, [mode])
        assert m["vm_steps"] == short_loop["steps"]

    print("V10 GBDT/MLP parity, shadow invariance, loop array escape, and reuse checks passed!")
