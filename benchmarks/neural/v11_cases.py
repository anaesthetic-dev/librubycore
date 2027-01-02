"""V11 compositional Ruby benchmark generator with strict train/val/test family splits.

Generates diverse Ruby programs exercising orthogonal combinations of V11 Tier-2
compiler passes: depth-1/depth-2 inlining, PIC_2, loop Array/Hash/Object scalar
replacement, LICM, cross-op register caching, alias propagation, compact hash
emission, multi-entry table probing, atomic ivar-set inlining, and Tier-2 retirement.

All eight real benchmark workloads remain completely unseen during generation,
training, and model selection.
"""
import random

TRAIN_FAMILIES = (
    "v11_ephem_obj", "v11_ephem_hash", "v11_ephem_combo", "v11_ephem_escape",
    "v11_depth2_mono", "v11_depth2_poly", "v11_table_env", "v11_table_huge",
    "v11_ivar_mut", "v11_licm_loop", "v11_xreg_arith", "v11_bail_retire",
    "v11_cold_many", "v11_phase_swap", "v11_mix_tree_churn", "v11_mix_pipe_retire",
    "v11_mix_hydrate", "v11_recursive_tree",
)
VAL_FAMILIES = (
    "val_ephem", "val_poly_tbl", "val_hydrate", "val_tree", "val_retire", "val_cold_mix",
)
TEST_FAMILIES = (
    "test_ephem", "test_poly_tbl", "test_hydrate", "test_tree", "test_retire", "test_cold_mix",
)
ALL_FAMILIES = TRAIN_FAMILIES + VAL_FAMILIES + TEST_FAMILIES
LIVES = ("cold_short", "cold_med", "warm_med", "warm_heavy")
SEED = 11011


def _split_of(family):
    if family in VAL_FAMILIES:
        return "validation"
    if family in TEST_FAMILIES:
        return "test"
    return "train"


def _lifetime(index):
    return LIVES[(index // len(ALL_FAMILIES) + index) % len(LIVES)]


def _n_and_count(rng, life, short_rng, med_rng, warm_rng):
    if life == "cold_short":
        return rng.randint(*short_rng), 1
    if life == "cold_med":
        return rng.randint(*med_rng), 1
    if life == "warm_med":
        return rng.randint(*med_rng), rng.randint(2, 3)
    return rng.randint(*warm_rng), rng.randint(3, 4)


def _gen_ephem(rng, family, life):
    """Ephemeral Object.new, small Hash, and Array combinations (virtualizable or escaping)."""
    outer, count = _n_and_count(rng, life, (220, 380), (650, 1200), (900, 1600))
    inner = rng.randint(3, 6)
    m1, m2 = rng.randint(2, 7), rng.randint(3, 11)
    p1, p2 = rng.randint(53, 127), rng.randint(11, 29)
    use_obj = family in ("v11_ephem_obj", "v11_ephem_combo", "v11_ephem_escape", "val_ephem", "test_ephem")
    use_hash = family in ("v11_ephem_hash", "v11_ephem_combo", "val_ephem", "test_ephem")
    use_arr = family in ("v11_ephem_combo", "val_ephem", "test_ephem") or rng.random() < 0.5
    use_str = rng.random() < 0.65
    escapes = family == "v11_ephem_escape" or (family in ("val_ephem", "test_ephem") and rng.random() < 0.25)
    sym_keys = family == "test_ephem" or rng.random() < 0.35
    k0, k1 = (":k0", ":k1") if sym_keys else ("'k0'", "'k1'")

    if use_str:
        cls_def = f"""class Cell
  def initialize(a, b, s)
    @a = a
    @b = b
    @s = s
  end
  def score
    @a * {m1} + @b + @s.bytesize
  end
end"""
        tag_line = f"    tag = 'p' + ((i + j) % {p2}).to_s\n"
        new_expr = f"Cell.new(i % {p1}, j * {m2}, tag)"
        extra_term = "tag.bytesize"
    else:
        cls_def = f"""class Cell
  def initialize(a, b, c)
    @a = a
    @b = b
    @c = c
  end
  def score
    @a * {m1} + @b * {m2} + @c
  end
end"""
        tag_line = ""
        new_expr = f"Cell.new(i % {p1}, j + {m2}, (i + j) % {p2})"
        extra_term = f"j + {m1}"

    body_lines = []
    if tag_line:
        body_lines.append(tag_line.rstrip())
    if use_obj:
        body_lines.append(f"    c = {new_expr}")
        if escapes:
            body_lines.append("    ring[j % 4] = c")
        val_expr = "c.score"
    else:
        val_expr = f"(i % {p1}) * {m1} + j * {m2}"

    if use_hash:
        body_lines.append(f"    h = {{{k0} => {extra_term}, {k1} => {val_expr}}}")
        if escapes and not use_obj:
            body_lines.append("    ring[j % 4] = h")
        hval = f"h[{k1}]"
    else:
        hval = val_expr

    if use_arr:
        body_lines.append(f"    a = [{hval}, {extra_term}, i % {p2}]")
        body_lines.append("    sub = sub + a[0] + a[1] + a[2]")
    else:
        body_lines.append(f"    sub = sub + {hval} + {extra_term}")

    src = f"""{cls_def}
# measure
ring = [nil, nil, nil, nil]
acc = 0
i = 0
while i < {outer}
  j = 0
  sub = 0
  while j < {inner}
{chr(10).join(body_lines)}
    j = j + 1
  end
  acc = (acc * 31 + sub) % 1000003
  i = i + 1
end
acc
"""
    return src, count


def _gen_poly_table(rng, family, life):
    """Depth-1/depth-2 monomorphic & polymorphic dispatch with small/multi-entry/huge Hashes."""
    n, count = _n_and_count(rng, life, (350, 600), (1200, 2200), (1800, 3200))
    c1, c2 = rng.randint(2, 9), rng.randint(3, 17)
    nkeys = (
        1 if family == "v11_depth2_mono" else
        rng.randint(3, 7) if family in ("v11_table_env", "val_poly_tbl", "test_poly_tbl") else
        rng.randint(10, 16) if family == "v11_table_huge" else
        rng.randint(1, 5)
    )
    poly = family in ("v11_depth2_poly", "val_poly_tbl", "test_poly_tbl")
    mut_ivar = family == "v11_ivar_mut" or (family in ("val_poly_tbl", "test_poly_tbl") and rng.random() < 0.4)
    keys = [f"k{i}_{rng.randint(1, 9)}" for i in range(nkeys)]
    binds = "\n".join(f"env.bind('{k}', {(i + 1) * c1 + c2})" for i, k in enumerate(keys))
    use_mut_key = family in ("v11_table_env", "val_poly_tbl", "test_poly_tbl")

    if mut_ivar:
        extra_cls = f"""class Counter
  def initialize(base)
    @base = base
    @hits = 0
  end
  def eval(env)
    @hits = @hits + 1
    @base * {c1} + @hits
  end
end"""
    else:
        extra_cls = f"""class Lit
  def initialize(v)
    @v = v
  end
  def eval(env)
    @v * {c1} + {c2}
  end
end"""

    node_init = [f"Var.new('{keys[i % nkeys]}')" for i in range(4)]
    if poly:
        cls_name = "Counter" if mut_ivar else "Lit"
        node_init[1] = f"{cls_name}.new({c2})"
        node_init[3] = f"{cls_name}.new({c1 + c2})"

    lookup_body = """    if @values.key?(name)
      @values[name]
    else
      0
    end""" if not use_mut_key else """    if @values.key?(name)
      @values[name]
    else
      if @parent != nil
        @parent.lookup(name)
      else
        0
      end
    end"""

    src = f"""class Env
  def initialize(parent = nil)
    @parent = parent
    @values = {{}}
  end
  def bind(name, val)
    @values[name] = val
    val
  end
  def lookup(name)
{lookup_body}
  end
end
class Var
  def initialize(name)
    @name = name
  end
  def eval(env)
    env.lookup(@name)
  end
end
{extra_cls}
# measure
env = Env.new(nil)
{binds}
nodes = [{", ".join(node_init)}]
acc = 0
i = 0
while i < {n}
  nd = nodes[i % 4]
  acc = (acc * 13 + nd.eval(env) + i) % 1000003
  i = i + 1
end
acc
"""
    return src, count


def _gen_licm_xreg(rng, family, life):
    """Loops stressing LICM hoisted guards, cross-op register reuse, and Fixnum alias facts."""
    outer, count = _n_and_count(rng, life, (150, 280), (500, 950), (800, 1400))
    inner = rng.randint(12, 28)
    m1, m2, m3 = rng.randint(2, 9), rng.randint(3, 13), rng.randint(5, 19)
    p = rng.randint(47, 199)
    arr_len = rng.randint(8, 16)
    use_str = family == "v11_licm_loop" or rng.random() < 0.5
    str_expr = "+ label.bytesize" if use_str else ""
    src = f"""# measure
arr = [{", ".join(str((k * m1 + m2) % p) for k in range(arr_len))}]
label = '{"x" * rng.randint(4, 14)}'
bias = {rng.randint(7, 41)}
acc = 0
i = 0
while i < {outer}
  j = 0
  s = bias
  while j < {inner}
    x = arr[j % {arr_len}]
    t1 = x * {m1} + bias
    t2 = t1 + j * {m2} {str_expr}
    t3 = (t2 + t1 + x) % {p}
    s = (s + t3 + t1 + {m3}) % 1000003
    j = j + 1
  end
  acc = (acc * 17 + s) % 1000003
  i = i + 1
end
acc
"""
    return src, count


def _gen_bail_retire(rng, family, life):
    """Permanently zero-progress bailing sites alongside productive compute loops."""
    n, count = _n_and_count(rng, life, (220, 380), (700, 1200), (1000, 1800))
    c1, c2 = rng.randint(3, 13), rng.randint(5, 23)
    with_hash = family in ("v11_mix_pipe_retire", "val_retire", "test_retire")
    h_line = "  h = {'a' => x, 'b' => y}; v = h['a'] + h['b']\n" if with_hash else "  v = x + y\n"
    src = f"""def span(lo, hi, &blk)
  w = hi - lo
  if w > 1
    mid = lo + (w - w % 2) / 2
    span(lo, mid, &blk)
    span(mid, hi, &blk)
  else
    if lo < hi
      yield(lo)
    end
  end
end
def work(seed)
  s = 0
  span(0, 16) {{ |k|
    x = (k * {c1} + seed) % 197
    y = (x * 2 + {c2}) % 211
{h_line}    s = (s + v) % 1000003
  }}
  s
end
# measure
acc = 0
i = 0
while i < {n}
  acc = (acc * 31 + work(i % 29)) % 1000003
  i = i + 1
end
acc
"""
    return src, count


def _gen_hydrate(rng, family, life):
    """Multi-class hydration & cold-many workloads testing Tier-2 selectivity & promoted tables."""
    is_cold = family in ("v11_cold_many", "val_cold_mix", "test_cold_mix")
    n_classes = rng.randint(12, 20) if is_cold else rng.randint(10, 18)
    if is_cold:
        n = rng.randint(520, 960)
        count = 1
    else:
        n, count = _n_and_count(rng, life, (600, 1000), (1100, 1800), (1400, 2200))
    wide = (not is_cold) and rng.random() < 0.7
    n_fields = rng.randint(3, 5) if wide else 2
    keys = [f"f{j}" for j in range(n_fields)]
    defs = [
        "class BaseRec\n"
        "  def initialize(r)\n"
        "    @id = r['id']\n"
        "    @val = r['val']\n"
        "    @chk = 0\n"
        "  end\n"
        "  def check(strict: false)\n"
        "    @chk = @chk + 1\n"
        "    strict ? (@val > 20) : (@val >= 0)\n"
        "  end\n"
        "  def base_score(w: 1)\n"
        "    @id + @val * w + @chk\n"
        "  end\n"
        "end"
    ]
    names = []
    for cid in range(n_classes):
        cname = f"Rec{cid:02d}"
        names.append(cname)
        sets = "; ".join(f"@v{cid}_{j} = r['{keys[j]}']" for j in range(n_fields))
        reads = " + ".join(f"@v{cid}_{j}" for j in range(n_fields))
        defs.append(
            f"class {cname} < BaseRec\n"
            f"  def initialize(r); super(r); {sets}; end\n"
            f"  def total(w: 1); base_score(w: w) + {reads}; end\n"
            f"end"
        )
    extra_sets = "\n".join(f"  row['{k}'] = (i * {j + 5} + 3) % 89" for j, k in enumerate(keys))
    src = f"""{chr(10).join(defs)}
RECS = [{", ".join(names)}]
# measure
items = []
i = 0
while i < {n}
  row = {{'id' => i, 'val' => (i * 13 + 7) % 97}}
{extra_sets}
  obj = RECS[i % {n_classes}].new(row)
  items.push(obj)
  i = i + 1
end
acc = 0
j = 0
while j < items.length
  o = items[j]
  if o.check(strict: (j % 3 == 0))
    acc = (acc * 19 + o.total(w: (j % 4) + 1)) % 1000003
  end
  j = j + 1
end
acc
"""
    return src, count


def _gen_recursive_tree(rng, family, life):
    """Recursive AST/expression tree with leaf/var/bin nodes and optional ephemeral churn."""
    n, count = _n_and_count(rng, life, (120, 220), (350, 650), (500, 900))
    c1, c2 = rng.randint(2, 7), rng.randint(3, 13)
    with_churn = family in ("v11_mix_tree_churn", "val_tree", "test_tree")
    churn_block = """
  t = Temp.new(i % 53, res % 37)
  h = {'r' => res, 't' => t.fold}
  res = (res + h['t']) % 1000003""" if with_churn else ""
    src = f"""class Env
  def initialize(parent = nil)
    @parent = parent
    @vals = {{}}
  end
  def bind(k, v)
    @vals[k] = v
    v
  end
  def get(k)
    if @vals.key?(k)
      @vals[k]
    else
      if @parent != nil
        @parent.get(k)
      else
        0
      end
    end
  end
end
class LitN
  def initialize(v); @v = v; end
  def eval(e); @v; end
end
class VarN
  def initialize(k); @k = k; end
  def eval(e); e.get(@k); end
end
class BinN
  def initialize(op, l, r); @op = op; @l = l; @r = r; end
  def eval(e)
    a = @l.eval(e)
    b = @r.eval(e)
    if @op == :add
      a + b
    else
      if @op == :mul
        a * b
      else
        a - b
      end
    end
  end
end
class Temp
  def initialize(a, b); @a = a; @b = b; end
  def fold; @a * {c1} + @b + {c2}; end
end
TREE = BinN.new(:add,
  BinN.new(:mul, VarN.new('x'), LitN.new({c1})),
  BinN.new(:add, BinN.new(:sub, VarN.new('y'), LitN.new({c2})), VarN.new('z')))
# measure
acc = 0
i = 0
while i < {n}
  root = Env.new(nil)
  root.bind('x', i % 31)
  root.bind('y', (i * 5 + 3) % 41)
  root.bind('z', (i * 7 + 1) % 29)
  child = Env.new(root)
  child.bind('k', i % 17)
  res = TREE.eval(child){churn_block}
  acc = (acc * 31 + res) % 1000003
  i = i + 1
end
acc
"""
    return src, count


def _gen_phase_swap(rng, family, life):
    """Mid-run receiver class and shape phase shift testing safe guard deopt."""
    n, count = _n_and_count(rng, life, (300, 500), (900, 1600), (1400, 2400))
    pivot = n // 2
    c1, c2 = rng.randint(2, 9), rng.randint(3, 15)
    src = f"""class PhaseA
  def initialize(x)
    @x = x
  end
  def compute
    @x * {c1} + {c2}
  end
end
class PhaseB
  def initialize(x, y)
    @x = x
    @y = y
  end
  def compute
    @x * {c2} + @y + {c1}
  end
end
# measure
acc = 0
i = 0
while i < {n}
  if i < {pivot}
    obj = PhaseA.new(i % 73)
  else
    obj = PhaseB.new(i % 73, i % 19)
  end
  acc = (acc * 17 + obj.compute) % 1000003
  i = i + 1
end
acc
"""
    return src, count


def program(index, family=None):
    """Return a deterministic V11 benchmark spec dict for `index`."""
    if family is None:
        family = ALL_FAMILIES[index % len(ALL_FAMILIES)]
    # Deterministic string hash independent of PYTHONHASHSEED.
    fh = 0
    for ch in family:
        fh = (fh * 131 + ord(ch)) & 0xffffffff
    rng = random.Random(SEED + index * 1009 + fh)
    life = _lifetime(index)

    if family in ("v11_ephem_obj", "v11_ephem_hash", "v11_ephem_combo",
                  "v11_ephem_escape", "val_ephem", "test_ephem"):
        src, count = _gen_ephem(rng, family, life)
        arch = "ephem"
    elif family in ("v11_depth2_mono", "v11_depth2_poly", "v11_table_env",
                    "v11_table_huge", "v11_ivar_mut", "val_poly_tbl", "test_poly_tbl"):
        src, count = _gen_poly_table(rng, family, life)
        arch = "poly_tbl"
    elif family in ("v11_licm_loop", "v11_xreg_arith"):
        src, count = _gen_licm_xreg(rng, family, life)
        arch = "licm_xreg"
    elif family in ("v11_bail_retire", "v11_mix_pipe_retire", "val_retire", "test_retire"):
        src, count = _gen_bail_retire(rng, family, life)
        arch = "retire"
    elif family in ("v11_cold_many", "v11_mix_hydrate", "val_hydrate", "test_hydrate",
                    "val_cold_mix", "test_cold_mix"):
        src, count = _gen_hydrate(rng, family, life)
        arch = "hydrate"
    elif family in ("v11_recursive_tree", "v11_mix_tree_churn", "val_tree", "test_tree"):
        src, count = _gen_recursive_tree(rng, family, life)
        arch = "tree"
    else:
        src, count = _gen_phase_swap(rng, family, life)
        arch = "phase"

    return dict(
        index=index,
        family=family,
        archetype=arch,
        split=_split_of(family),
        lifetime=life,
        marker="# measure",
        count=count,
        source=src,
    )
