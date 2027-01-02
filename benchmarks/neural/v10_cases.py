"""V10 multi-archetype Ruby generator with strict family-level train/val/test splits.

Six distinct Ruby execution archetypes cover loops, polymorphic class hierarchies,
yield/early-exit streams, recursive tree dispatch, ephemeral allocation churn, and
phase-shifting workloads. All eight real benchmark files remain completely unseen.
"""
import random

TRAIN_FAMILIES = (
    "lp_arith", "lp_array", "lp_hash", "lp_reader",
    "ph_small", "ph_table", "ph_deep",
    "ys_bail_loop", "ys_bail_body", "ys_helper_tiny",
    "td_eval", "td_walk",
    "ca_varr",
    "ps_switch",
)
VAL_FAMILIES = (
    "val_loop", "val_hydrate", "val_yield", "val_tree", "val_churn", "val_phase",
)
TEST_FAMILIES = (
    "test_loop", "test_hydrate", "test_yield", "test_tree", "test_churn", "test_phase",
)
ALL_FAMILIES = TRAIN_FAMILIES + VAL_FAMILIES + TEST_FAMILIES
LIVES = ("cold_short", "cold_med", "warm_reused", "warm_heavy")
SEED = 10010


def _split_of(family):
    if family in VAL_FAMILIES:
        return "validation"
    if family in TEST_FAMILIES:
        return "test"
    return "train"


def _lifetime(index):
    return LIVES[(index // len(ALL_FAMILIES) + index) % len(LIVES)]


def _gen_loop_pipe(rng, family, life):
    """Multi-step loops with optional 1-arg readers, aliases, arrays, and hashes."""
    # Keep cold_short observable via dist_short, while cold_med/warm runs are compute-dominated
    # so normal hot loops & callees genuinely benefit from native compilation!
    n_map = dict(cold_short=(95, 160), cold_med=(500, 1400),
                 warm_reused=(300, 700), warm_heavy=(700, 1800))
    n = rng.randint(*n_map[life])
    count = 1 if life.startswith("cold") else rng.randint(3, 5)
    width = rng.randint(2, 5) if life == "cold_short" else rng.randint(3, 6)
    c1, c2, c3 = rng.randint(2, 19), rng.randint(3, 29), rng.randint(7, 97)
    use_reader = family in ("lp_reader", "val_loop", "test_loop") and rng.randrange(3) != 0
    use_arr = family in ("lp_array", "val_loop", "test_loop")
    use_hash = family in ("lp_hash", "val_loop", "test_loop")
    defs, calls = [], []
    for k in range(width):
        m = rng.randint(2, 17)
        p = rng.randint(31, 211)
        if use_arr and k % 2 == 0:
            body = f"a=[x,b,x+{m}]; s=a[0]+a[1]+a[2]; c=s; (c*2+s+b)%{p}"
        elif use_hash and k % 2 == 1:
            if family == "test_loop":
                body = f"h={{:p=>x,:q=>b}}; v=h[:p]+h[:q]; (v+{m})%{p}"
            else:
                body = f"h={{'k'=>x,'v'=>b}}; v=h['k']+h['v']; (v+{m})%{p}"
        else:
            body = f"copy=x+{m}; u=(copy*3+b+@cut)%{p}; (u+copy+b)%{p}"
        if k > 0 and rng.random() < 0.35:
            body = f"({body}) + step{k-1}(x, b) % 97"
        defs.append(f"  def step{k}(x, b)\n    {body}\n  end")
        calls.append(f"  t = (t + obj.step{k}(i, {rng.randint(1, 53)})) % 1000003")
    bias_def = (f"  def bias(x)\n    (@cut + x) * {rng.randint(1, 3)}\n  end"
                if use_reader else "  def bias(x)\n    @cut + x\n  end")
    arr_line = "  tmp = [i, t % 97, i + 1]; t = (t + tmp[0] + tmp[1] + tmp[2]) % 1000003\n" if use_arr else ""
    src = f"""class Pipe
  def initialize
    @cut = {rng.randint(11, 89)}
    @a = {c1}
    @b = {c2}
  end
{bias_def}
{chr(10).join(defs)}
end
# measure
obj = Pipe.new
i = 0
t = 0
while i < {n}
  t = (t + obj.bias(i)) % 1000003
{arr_line}{chr(10).join(calls)}
  i = i + 1
end
t
"""
    return src, count


def _gen_poly_hydrate(rng, family, life):
    """Polymorphic class hierarchies hydrated from either 2-key or 8-12-key Hashes."""
    n_classes = rng.randint(10, 28) if family != "ph_small" else rng.randint(6, 16)
    table_hash = family in ("ph_table", "ph_deep", "val_hydrate", "test_hydrate")
    if family == "val_hydrate":
        table_hash = rng.random() < 0.7
    deep = family in ("ph_deep", "test_hydrate")
    n_items = rng.randint(400, 800) if life == "cold_short" else rng.randint(800, 1800)
    count = 1 if life.startswith("cold") else rng.randint(3, 4)
    n_extra = rng.randint(3, 5) if table_hash else 0
    sub_defs = []
    names = []
    keys = [f"k{j}" for j in range(2 + n_extra)]
    for cid in range(n_classes):
        cname = f"Item{cid:02d}"
        names.append(cname)
        parent = f"Mid{cid % 3}" if deep else "BaseItem"
        iv_inits = "; ".join(f"@f{cid}_{j} = row['{keys[j]}']" for j in range(2, len(keys)))
        iv_reads = " + ".join(f"@f{cid}_{j}" for j in range(2, len(keys)))
        if not iv_inits:
            iv_inits = f"@f{cid}_0 = row['{keys[0]}'] + {cid}"
            iv_reads = f"@f{cid}_0"
        if deep:
            sub_defs.append(
                f"class {cname} < {parent}\n"
                f"  def initialize(row, w: 1); super(row, w: w); {iv_inits}; end\n"
                f"  def metric(scale: 1); super(scale: scale) + {iv_reads}; end\n"
                f"end"
            )
        else:
            sub_defs.append(
                f"class {cname} < {parent}\n"
                f"  def initialize(row); super(row); {iv_inits}; end\n"
                f"  def metric(scale: 1); super(scale: scale) + {iv_reads}; end\n"
                f"end"
            )
    mid_defs = ""
    if deep:
        mids = []
        for m in range(3):
            mids.append(
                f"class Mid{m} < BaseItem\n"
                f"  def initialize(row, w: 1); super(row, w: w); @m{m} = row['{keys[0]}'] + {m + 1}; end\n"
                f"  def metric(scale: 1); super(scale: scale) + @m{m} * {m + 1}; end\n"
                f"end"
            )
        mid_defs = "\n".join(mids) + "\n"
        base_init = f"def initialize(row, w: 1)\n    @id = row['{keys[0]}']\n    @score = row['{keys[1]}'] + w\n  end"
        new_call = "klass.new(row, w: (i % 5) + 1)"
    else:
        base_init = f"def initialize(row)\n    @id = row['{keys[0]}']\n    @score = row['{keys[1]}']\n  end"
        new_call = "klass.new(row)"
    row_lines = [f"  row = {{'{keys[0]}' => i % 97, '{keys[1]}' => (i * 7 + 3) % 101}}"]
    for j in range(2, len(keys)):
        row_lines.append(f"  row['{keys[j]}'] = (i * {j + 2} + {j}) % {13 + j * 4}")
    src = f"""class BaseItem
  {base_init}
  def metric(scale: 1)
    @id + @score * scale
  end
end
{mid_defs}{chr(10).join(sub_defs)}
CLASSES = [{', '.join(names)}]
# measure
acc = 0
i = 0
while i < {n_items}
  klass = CLASSES[i % {n_classes}]
{chr(10).join(row_lines)}
  obj = {new_call}
  acc = (acc * 31 + obj.metric(scale: (i % 3) + 1)) % 1000003
  i = i + 1
end
acc
"""
    return src, count


def _gen_yield_stream(rng, family, life):
    """Yielding loops, recursive span-with-block, ARG_CONVERT exits, and tiny helper blocks."""
    count = 1 if life.startswith("cold") else rng.randint(3, 5)
    n_outer = rng.randint(120, 240) if life == "cold_short" else rng.randint(240, 480)
    inner = rng.randint(20, 40)
    if family in ("ys_bail_body", "test_yield"):
        # Recursive divide-and-conquer span + clean blocks (exposes ARG_CONVERT/yield bailout!)
        batches = rng.randint(220, 420) if life == "cold_short" else rng.randint(400, 800)
        span_n = rng.choice((16, 24, 32))
        src = f"""def walk_span(first, last, &blk)
  width = last - first
  if width > 1
    mid = first + (width - width % 2) / 2
    walk_span(first, mid, &blk)
    walk_span(mid, last, &blk)
  else
    yield(first) if first < last
  end
end
def batch_work(seed)
  tags = ['aa', 'bb', 'cc', 'dd', 'ee', 'ff']
  rows = []
  walk_span(0, {span_n}) {{ |idx|
    name = tags[idx % 6] + ':' + tags[(idx + 2) % 6]
    rows.push({{'k' => name, 'v' => (idx * 13 + seed) % 251}})
  }}
  totals = {{}}
  sum = 0
  walk_span(0, {span_n}) {{ |idx|
    row = rows[idx]
    row['v'] = row['v'] * 2 + 1
    k = row['k']
    old = totals[k]
    old = 0 if old == nil
    totals[k] = old + row['v']
    sum = sum + row['v'] + k.bytesize
  }}
  sum
end
# measure
acc = 0
i = 0
while i < {batches}
  acc = (acc * 31 + batch_work(i % 17)) % 1000003
  i = i + 1
end
acc
"""
        return src, count
    if family == "ys_helper_tiny":
        # Mix of tiny helper-heavy blocks vs clean arithmetic/hash blocks
        src = f"""class Handler
  def initialize
    @base = {rng.randint(3, 19)}
  end
  def tiny(h, k, x)
    v = h[k]
    v = 0 if v == nil
    h[k] = v + x + @base
  end
  def work(n, seed)
    state = {{}}
    i = 0
    s = 0
    while i < n
      k = 's' + ((i + seed) % 8).to_s
      v = tiny(state, k, (i * 5 + seed) % 41)
      s = (s + v + k.bytesize) % 1000003
      i = i + 1
    end
    s
  end
end
H = Handler.new
# measure
acc = 0
j = 0
while j < {n_outer}
  acc = (acc * 17 + H.work({inner}, j)) % 1000003
  j = j + 1
end
acc
"""
        return src, count
    # ys_bail_loop / val_yield: while loop with unconditional yield + small handlers
    src = f"""class Stream
  def emit(n, seed)
    i = 0
    total = 0
    while i < n
      k = 'e' + ((i + seed) % 6).to_s
      val = (i * 11 + seed) % 67
      pkt = {{:k => k, :v => val, :i => i}}
      total = total + yield(pkt)
      i = i + 1
    end
    total
  end
end
class Sink
  def handle(pkt, st, mul)
    k = pkt[:k]
    prev = st[k]
    prev = 0 if prev == nil
    nv = prev + pkt[:v] * mul + pkt[:i]
    st[k] = nv
    nv
  end
end
STREAM = Stream.new
SINK = Sink.new
# measure
acc = 0
j = 0
while j < {n_outer}
  st = {{}}
  mul = (j % 3) + 1
  r = STREAM.emit({inner}, j) {{ |pkt| SINK.handle(pkt, st, mul) }}
  acc = (acc * 29 + r) % 1000003
  j = j + 1
end
acc
"""
    return src, count


def _gen_tree_dispatch(rng, family, life):
    """Polymorphic recursive tree evaluators & case/when walkers (hot tiny callees!)."""
    count = 1 if life.startswith("cold") else rng.randint(3, 5)
    rounds = rng.randint(220, 420) if life == "cold_short" else rng.randint(420, 900)
    if family in ("td_walk", "test_tree"):
        src = f"""def build_node(s)
  {{'a' => s * 2 + 1, 'b' => [s, s + 1, 'x' + (s % 7).to_s], 'c' => {{'k' => s % 19, 'm' => 'v' + (s % 5).to_s}}}}
end
def eval_val(v, mul)
  case v
  when Hash
    t = 0
    v.each {{ |k, x| t = t + k.bytesize + eval_val(x, mul) }}
    t
  when Array
    t = 0
    v.each {{ |x| t = t + eval_val(x, mul) }}
    t
  when Integer
    v * mul + 3
  when String
    v.bytesize * mul
  else
    1
  end
end
# measure
acc = 0
i = 0
while i < {rounds}
  d = build_node(i)
  acc = (acc * 37 + eval_val(d, (i % 3) + 1)) % 1000003
  i = i + 1
end
acc
"""
        return src, count
    # td_eval / val_tree: AST-like polymorphic node evaluation with hot compact callees
    m1, m2 = rng.randint(2, 7), rng.randint(3, 11)
    src = f"""class Node; def eval(env); 0; end; end
class Num < Node
  def initialize(v); @v = v; end
  def eval(env); @v; end
end
class Ref < Node
  def initialize(k); @k = k; end
  def eval(env); env[@k]; end
end
class Op < Node
  def initialize(kind, l, r); @kind = kind; @l = l; @r = r; end
  def eval(env)
    a = @l.eval(env)
    b = @r.eval(env)
    if @kind == 0; a + b
    elsif @kind == 1; a * {m1} + b
    else; (a - b) * {m2} + 1
    end
  end
end
def make_tree(d, s)
  return (s % 2 == 0 ? Num.new((s * 7) % 53) : Ref.new(s % 2 == 1 ? :x : :y)) if d == 0
  Op.new(s % 3, make_tree(d - 1, s * 2 + 1), make_tree(d - 1, s * 2 + 2))
end
TREE = make_tree(4, {rng.randint(1, 19)})
# measure
acc = 0
i = 0
while i < {rounds}
  env = {{:x => i % 41, :y => (i * 3) % 37}}
  acc = (acc * 31 + TREE.eval(env)) % 1000003
  i = i + 1
end
acc
"""
    return src, count


def _gen_churn_alloc(rng, family, life):
    """Allocation-churn loops with dead-after-loop temporary Arrays, Hashes, Objects."""
    count = 1 if life.startswith("cold") else rng.randint(3, 4)
    n_outer = rng.randint(700, 1300) if life == "cold_short" else rng.randint(1400, 2800)
    inner = rng.randint(3, 6)
    k1, k2 = rng.randint(2, 9), rng.randint(3, 13)
    src = f"""class Box
  def initialize(a, b, s)
    @a = a
    @b = b
    @s = s
  end
  def fold
    @a * {k1} + @b + @s.bytesize
  end
end
# measure
acc = 0
i = 0
while i < {n_outer}
  j = 0
  sub = 0
  while j < {inner}
    tag = 't' + ((i + j) % 17).to_s
    bx = Box.new(i % 73, j * {k2}, tag)
    h = {{'k' => tag, 'v' => bx.fold}}
    arr = [h['v'], tag.bytesize, i % 11]
    sub = sub + arr[0] + arr[1] + arr[2]
    j = j + 1
  end
  acc = (acc * 31 + sub) % 1000003
  i = i + 1
end
acc
"""
    return src, count


def _gen_phase_shift(rng, family, life):
    """Phase-shifting A->B->A programs testing pause/recovery vs permanent retire."""
    count = 1 if life.startswith("cold") else rng.randint(3, 5)
    n = rng.randint(800, 1400) if life == "cold_short" else rng.randint(1400, 2800)
    p1 = n // 4
    p2 = (3 * n) // 4
    m = rng.randint(3, 19)
    src = f"""class Shifter
  def initialize(p1, p2)
    @p1 = p1
    @p2 = p2
  end
  def run_step(i, acc)
    if i >= @p1 && i < @p2
      s = 'p:' + (i % 23).to_s
      (acc + s.bytesize * {m} + i) % 1000003
    else
      v = [i % 61, acc % 89, {m}]
      (acc + v[0] * 3 + v[1] + v[2]) % 1000003
    end
  end
end
SH = Shifter.new({p1}, {p2})
# measure
acc = 0
i = 0
while i < {n}
  acc = SH.run_step(i, acc)
  i = i + 1
end
acc
"""
    return src, count


def program(index, family=None):
    rng = random.Random((SEED << 32) + index)
    fam = family or ALL_FAMILIES[index % len(ALL_FAMILIES)]
    split = _split_of(fam)
    life = _lifetime(index)
    if fam.startswith("lp_") or fam in ("val_loop", "test_loop"):
        src, count = _gen_loop_pipe(rng, fam, life)
        arch = "loop_pipe"
    elif fam.startswith("ph_") or fam in ("val_hydrate", "test_hydrate"):
        src, count = _gen_poly_hydrate(rng, fam, life)
        arch = "poly_hydrate"
    elif fam.startswith("ys_") or fam in ("val_yield", "test_yield"):
        src, count = _gen_yield_stream(rng, fam, life)
        arch = "yield_stream"
    elif fam.startswith("td_") or fam in ("val_tree", "test_tree"):
        src, count = _gen_tree_dispatch(rng, fam, life)
        arch = "tree_dispatch"
    elif fam.startswith("ca_") or fam in ("val_churn", "test_churn"):
        src, count = _gen_churn_alloc(rng, fam, life)
        arch = "churn_alloc"
    else:
        src, count = _gen_phase_shift(rng, fam, life)
        arch = "phase_shift"
    return dict(index=index, family=fam, archetype=arch, split=split,
                lifetime=life, count=count, marker="# measure", source=src)
