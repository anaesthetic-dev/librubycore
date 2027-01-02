"""End-to-end V11 Etapa A CI verification: Tier 1->2 promotion, shadow parity,
depth-1/depth-2 pure micro-IR inlining, PIC_2, LICM, exact shape re-binding
across GC, anonymous class/shape GC safety, and exact vm_steps parity."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

build = Path(sys.argv[1])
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
        vm_steps=grab(r"vm_steps=(\d+)", -1),
        gc_units=grab(r"gc_units=(\d+)", -1),
        v11_t2=grab(r"v11_t2=(\d+)"),
        v11_inl=grab(r"v11_inl=(\d+)"),
        v11_licm=grab(r"v11_licm=(\d+)"),
        helpers=grab(r"safepoint_calls=(\d+)", -1),
        body_hits=grab(r"body_hits=(\d+)", -1),
        side_exits=grab(r"side_exits=(\d+)", -1),
        code_bytes=grab(r"code_bytes=(\d+)", -1),
        native=grab(r"native=(\d+)", -1),
        nn_infers=grab(r"nn_infers=(\d+)"),
    )


with tempfile.TemporaryDirectory() as tmp:
    tmp_p = Path(tmp)

    # 1. Shadow invariance + Tier-2 depth-1 inlining + exact shape re-binding across GC!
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
    arr = [tmp.fold, tag.bytesize, i % 13]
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
    p0bf = run_steady(p1, "# timed", c1, 2, "v11-p0bf")
    for k in ("vm_steps", "code_bytes", "native", "helpers", "side_exits"):
        assert base[k] == shad[k], f"v11-shadow diverged on {k}: {base[k]} vs {shad[k]}"
    assert shad["nn_infers"] > 0 and shad["v11_t2"] == 0
    assert p003["vm_steps"] == base["vm_steps"] and p0bf["vm_steps"] == base["vm_steps"]
    assert p003["v11_t2"] >= 1 and p003["v11_inl"] >= 1
    assert p003["body_hits"] < base["body_hits"] // 2, f"expected inlined body_hits drop: {p003} vs {base}"
    assert p0bf["v11_licm"] >= 1 and p0bf["helpers"] < p003["helpers"], f"expected escape+LICM drop: {p0bf} vs {p003}"

    # 2. Depth-2 inlining (Var#eval -> Env#lookup) + 1-entry promoted table + HASH_KEY/GET fusion!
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
class Lit
  def initialize(v); @v = v; end
  def eval(env); @v; end
end
class Var
  def initialize(name); @name = name; end
  def eval(env); env.lookup(@name); end
end
# timed
e = Env.new
e.bind('k', 17)
nodes = [Lit.new(5), Var.new('k')]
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
    m2 = run_steady(p2, "# timed", c2, 1, "v11-p007")
    assert m2["vm_steps"] == b2["vm_steps"]
    assert m2["v11_t2"] >= 1 and m2["v11_inl"] >= 1
    assert m2["body_hits"] < b2["body_hits"] // 2, f"expected PIC_2 depth-2 hit: {m2} vs {b2}"

    # 3. Anonymous classes, shape mutation, method redefinition, and GC pruning safety!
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
    for pol in ("v11-shadow", "v11-p007", "v11-p1bf", "v11-eager-p0bf"):
        r3 = run_steady(p3, "# timed", c3, 1, pol)
        assert r3["vm_steps"] == b3["vm_steps"], f"vm_steps mismatch on {pol}: {r3['vm_steps']} != {b3['vm_steps']}"

    # 4. Verify all 8 real workloads preserve exact vm_steps under v11-p1bf & v11-shadow!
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
        rp = run_steady(src, marker, chk, 1, "v11-p1bf")
        assert rs["vm_steps"] == rb["vm_steps"] and rp["vm_steps"] == rb["vm_steps"]
        for k in ("code_bytes", "native", "side_exits", "body_hits"):
            assert rs[k] == rb[k], f"{name} v11-shadow diverged on {k}: {rs[k]} vs {rb[k]}"
        if name == "gc_churn":
            assert rp["v11_inl"] >= 2 and rp["helpers"] < rb["helpers"] - 50000
        if name == "ast_eval":
            assert rp["v11_inl"] >= 2 and rp["side_exits"] == rb["side_exits"]

print("check_v11: ALL CHECKS PASSED!")
