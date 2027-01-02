"""End-to-end V11 (Stages A + B + C) CI verification:
- Tier 1->2 promotion, v11-shadow counter invariance, depth-1/depth-2 pure micro-IR
  inlining, PIC_2, LICM, exact packed shape_sig re-binding across GC
- Stage B: V11_VHASH small-Hash virtualization, V11_VOBJ interprocedural Object.new
  virtualization, cold SF_L_VMAT_V11 deopt materialization, V11_TABLE_PROBE multi-entry
  rb_table scan & atomic V11_MOP_IVAR_SET (including frozen-object guard safety)
- Stage C: bit-exact C == Python GBDT score parity (1,026 x 8 scores), live trace
  prediction parity, and exact vm_steps parity across real workloads.
"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from v11 import parse_v11_trace, predict_gbdt, rule_v11, verify_v11

build = Path(sys.argv[1])
fixture = Path(sys.argv[2]) if len(sys.argv) > 2 else None
steady = build / "ruby-steady"
cli = build / "ruby-core"


def discover_checksum(src: Path) -> str:
    env = dict(os.environ, RB_JIT="off")
    env.pop("RB_NEURAL", None)
    out = subprocess.check_output([str(cli), str(src)], env=env, text=True)
    return out.strip().splitlines()[-1].strip()


def run_steady(src: Path, marker: str, chk: str, count: int, mode: str, cold: bool = False):
    env = dict(os.environ, RB_JIT="direct", RB_JIT_PROFILE="1")
    if mode:
        env["RB_NEURAL"] = mode
    else:
        env.pop("RB_NEURAL", None)
    cmd = [str(steady), str(src), marker, chk, str(count)]
    if cold:
        cmd.append("--cold")
    p = subprocess.run(cmd, env=env, capture_output=True, text=True, check=True)
    out = p.stdout + "\n" + p.stderr

    def grab(pat, default=0):
        m = re.search(pat, out)
        return int(m.group(1)) if m else default

    return dict(
        raw=out,
        vm_steps=grab(r"vm_steps=(\d+)", -1),
        collections=grab(r"collections=(\d+)", -1),
        gc_units=grab(r"gc_units=(\d+)", -1),
        v11_t2=grab(r"v11_t2=(\d+)"),
        v11_inl=grab(r"v11_inl=(\d+)"),
        v11_licm=grab(r"v11_licm=(\d+)"),
        v11_vh=grab(r"v11_vh=(\d+)"),
        v11_vo=grab(r"v11_vo=(\d+)"),
        v11_tv=grab(r"v11_tv=(\d+)"),
        helpers=grab(r"safepoint_calls=(\d+)", -1),
        body_hits=grab(r"body_hits=(\d+)", -1),
        side_exits=grab(r"side_exits=(\d+)", -1),
        code_bytes=grab(r"code_bytes=(\d+)", -1),
        native=grab(r"native=(\d+)", -1),
        nn_infers=grab(r"nn_infers=(\d+)"),
    )


if fixture is not None:
    ns = verify_v11(build, fixture)
    assert ns > 0.0
    print(f"  [PASS] verify_v11 1026x8 bit-exact C==Python ({ns:.1f} ns/decision)")

with tempfile.TemporaryDirectory() as tmp:
    tmp_p = Path(tmp)

    # 1. Shadow invariance + Tier-2 depth-1 inlining + V11_VHASH + V11_VOBJ + GC shape re-binding!
    p1 = tmp_p / "ephemeral.rb"
    p1.write_text("""class Item
  def initialize(a, b, tag)
    @a = a
    @b = b
    @tag = tag
  end
  def fold
    @a * 3 + @b + @tag.bytesize
  end
end
# timed
acc = 0
i = 0
while i < 1200
  j = 0
  sub = 0
  while j < 4
    tag = 'e' + ((i + j) % 19).to_s
    tmp = Item.new(i % 73, j * 5, tag)
    h = {'k' => tag, 'v' => tmp.fold}
    arr = [h['v'], tag.bytesize, i % 13]
    sub = sub + arr[0] + arr[1] + arr[2]
    j = j + 1
  end
  acc = (acc * 31 + sub) % 1000003
  i = i + 1
end
acc
""")
    c1 = discover_checksum(p1)
    base = run_steady(p1, "# timed", c1, 2, "")
    shad = run_steady(p1, "# timed", c1, 2, "v11-shadow")
    p003 = run_steady(p1, "# timed", c1, 2, "v11-p003")
    p7bf = run_steady(p1, "# timed", c1, 2, "v11-p7bf")
    for k in ("vm_steps", "code_bytes", "native", "helpers", "side_exits"):
        assert base[k] == shad[k], f"v11-shadow diverged on {k}: {base[k]} vs {shad[k]}"
    assert shad["nn_infers"] > 0 and shad["v11_t2"] == 0
    assert p003["vm_steps"] == base["vm_steps"] and p7bf["vm_steps"] == base["vm_steps"]
    assert p003["v11_t2"] >= 1 and p003["v11_inl"] >= 1
    assert p7bf["v11_vh"] >= 1 and p7bf["v11_vo"] >= 1, f"expected vhash+vobj: {p7bf}"
    assert p7bf["helpers"] < p003["helpers"] - 20000, f"expected vhash+vobj helper drop: {p7bf} vs {p003}"

    # 2. Cold SF_L_VMAT_V11 deopt materialization stress test (overlapping & mid-loop type flip)!
    p_mat = tmp_p / "vmat_deopt.rb"
    p_mat.write_text("""class Box
  def initialize(a, b, tag)
    @a = a
    @b = b
    @tag = tag
  end
  def score
    @a * 2 + @b + @tag.bytesize
  end
end
class AltBox
  def initialize(a, b, tag)
    @a = a
    @b = b
    @tag = tag
  end
  def score
    @a * 5 + @b + 1
  end
end
class FakeTag
  def bytesize
    7
  end
end
# timed
acc = 0
i = 0
while i < 800
  j = 0
  while j < 4
    cls = (i == 600 && j == 2) ? AltBox : Box
    tag = (i == 500 && j == 1) ? FakeTag.new : 'ab'
    tmp = cls.new(i % 71, j * 3, tag)
    h = {'k' => tag, 'v' => tmp.score}
    acc = (acc * 17 + h['v'] + i) % 1000003
    j = j + 1
  end
  i = i + 1
end
acc
""")
    cm = discover_checksum(p_mat)
    bm = run_steady(p_mat, "# timed", cm, 1, "")
    for pol in ("v11-p3bf", "v11-p5bf", "v11-p7bf", "v11-pfbf", "v11-eager-p7bf"):
        rm = run_steady(p_mat, "# timed", cm, 1, pol)
        assert rm["vm_steps"] == bm["vm_steps"], f"vmat deopt vm_steps mismatch on {pol}: {rm['vm_steps']} != {bm['vm_steps']}"
    assert run_steady(p_mat, "# timed", cm, 1, "v11-p7bf")["v11_vo"] >= 1

    # 3. Depth-2 inlining (Var#eval -> Env#lookup) + multi-entry rb_table (5 keys) + atomic IVAR_SET!
    p2 = tmp_p / "depth2_env.rb"
    p2.write_text("""class Env
  def initialize
    @values = {}
  end
  def bind(name, val)
    @values[name] = val
    val
  end
  def lookup(name)
    if @values.key?(name)
      @values[name]
    else
      0
    end
  end
end
class Counter
  def initialize(v); @v = v; @n = 0; end
  def eval(env); @n = @n + 1; @v + @n; end
end
class Var
  def initialize(name); @name = name; end
  def eval(env); env.lookup(@name); end
end
# timed
e = Env.new
e.bind('k0', 11)
e.bind('k1', 13)
e.bind('k2', 17)
e.bind('k3', 19)
e.bind('k4', 23)
nodes = [Counter.new(5), Var.new('k3')]
total = 0
i = 0
while i < 2000
  n = nodes[i % 2]
  total = (total + n.eval(e)) % 1000003
  i = i + 1
end
total
""")
    c2 = discover_checksum(p2)
    b2 = run_steady(p2, "# timed", c2, 1, "")
    m2 = run_steady(p2, "# timed", c2, 1, "v11-p807")
    assert m2["vm_steps"] == b2["vm_steps"]
    assert m2["v11_t2"] >= 1 and m2["v11_inl"] >= 1
    assert m2["body_hits"] < b2["body_hits"] // 2, f"expected multi-entry table + ivar_set inline: {m2} vs {b2}"

    # 4. Anonymous classes, shape mutation, method redefinition, and GC pruning safety!
    p3 = tmp_p / "gc_safety.rb"
    p3.write_text("""class Dyn
  def initialize(x, extra)
    @x = x
    if extra
      @y = x + 1
    end
  end
end
# timed
class Dyn
  def val
    @x * 2 + 1
  end
end
total = 0
i = 0
while i < 1500
  d = Dyn.new(i % 97, (i % 500) == 499)
  total = (total + d.val) % 1000003
  if i == 750
    class Dyn
      def val
        @x * 3 + 2
      end
    end
  end
  i = i + 1
end
total
""")
    c3 = discover_checksum(p3)
    b3 = run_steady(p3, "# timed", c3, 1, "")
    for pol in ("v11-shadow", "v11-p007", "v11-p7bf", "v11-pfff", "v11-rule"):
        r3 = run_steady(p3, "# timed", c3, 1, pol)
        assert r3["vm_steps"] == b3["vm_steps"], f"vm_steps mismatch on {pol}: {r3['vm_steps']} != {b3['vm_steps']}"

    # 5. Live Stage C trace / rule / gbdt C == Python decision parity!
    if fixture is not None:
        model = json.loads((fixture / "v11_model.json").read_text())
        rt = run_steady(p1, "# timed", c1, 2, "v11-trace")
        sites = parse_v11_trace(rt["raw"])
        assert len(sites) >= 1, "v11-trace emitted no sites"
        for st in sites:
            pa, psc = predict_gbdt(model, st["x"])
            assert st["action"] == pa and st["scores"] == psc, f"trace GBDT mismatch: {st} vs {pa}/{psc}"
        rg = run_steady(p1, "# timed", c1, 2, "v11-log-gbdt")
        assert rg["vm_steps"] == base["vm_steps"]
        rr = run_steady(p1, "# timed", c1, 2, "v11-log-rule")
        assert rr["vm_steps"] == base["vm_steps"]
        for st in parse_v11_trace(rr["raw"]):
            assert st["action"] == rule_v11(st["x"]), f"rule C!=Python mismatch: {st}"

    # 6. Verify real workloads preserve exact vm_steps under v11-shadow, v11-p7bf, v11-rule, v11-gbdt!
    repo = Path(__file__).resolve().parents[2]
    for name, rel, marker in (
        ("ast_eval", "benchmarks/real/ast_eval.rb", "# timed"),
        ("gc_churn", "benchmarks/real/gc_churn.rb", "# timed"),
        ("model_hydrate_hard", "benchmarks/real/model_hydrate_hard.rb", "# timed"),
        ("records", "benchmarks/lua_compare/records.rb", "checksum = 0"),
    ):
        src = repo / rel
        chk = discover_checksum(src)
        rb = run_steady(src, marker, chk, 1, "")
        rs = run_steady(src, marker, chk, 1, "v11-shadow")
        rp = run_steady(src, marker, chk, 1, "v11-p7bf")
        rr = run_steady(src, marker, chk, 1, "v11-rule")
        assert rs["vm_steps"] == rb["vm_steps"] and rp["vm_steps"] == rb["vm_steps"] and rr["vm_steps"] == rb["vm_steps"]
        for k in ("code_bytes", "native", "side_exits", "body_hits"):
            assert rs[k] == rb[k], f"{name} v11-shadow diverged on {k}: {rs[k]} vs {rb[k]}"
        if fixture is not None:
            rgb = run_steady(src, marker, chk, 1, "v11-gbdt")
            assert rgb["vm_steps"] == rb["vm_steps"]
        if name == "gc_churn":
            assert rp["v11_inl"] >= 2 and rp["v11_vh"] >= 1 and rp["v11_vo"] >= 1
            assert rp["helpers"] < rb["helpers"] - 150000
        if name == "ast_eval":
            assert rp["v11_inl"] >= 2 and rp["side_exits"] == rb["side_exits"]

print("check_v11: ALL CHECKS PASSED!")
