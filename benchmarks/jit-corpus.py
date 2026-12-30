#!/usr/bin/env python3
"""Generate distinct single-line Ruby programs for jit-native-test --corpus."""
import argparse
from hashlib import sha256
from pathlib import Path
from random import Random
import sys


def arithmetic(rng):
    names = "abcdefghqrstuvwxyz"[:rng.randint(2, 13)]
    trips = rng.choice([65, 100, 129, 130, 192, 193, 194, 257, 499, rng.randint(133, 655)])
    statements = [f"{name}={rng.randint(1, 250)}" for name in names]
    statements.extend(["i=0", f"while i<{trips}"])

    def assignment():
        dst, a, b = rng.choices(names, k=3)
        val = rng.randint(2, 172)
        mod = rng.choice([4, 8, 11, 23, 97, 101, 127, 256, 277, 1009])
        expr = rng.choice([f"({a}+{b}+{val})%{mod}", f"({a}*{val}+i)%{mod}", a,
                           f"({a}*{b}+i)%{mod}", f"({a}-{b}+{val})%{mod}", f"({a}+i)%{mod}",
                           str(val), f"({val}*{a}-{b})%{mod}", f"{a}%{mod}"])
        return f"{dst}={expr}"

    for _ in range(rng.randint(1, 6)):
        if rng.random() < 0.35:
            statements.extend([f"if {rng.choice(names)}<{rng.randint(7, 84)}",
                               assignment(), "else", assignment(), "end"])
        else:
            statements.append(assignment())
    checksum = "+".join(f"{name}*{i}" for i, name in enumerate(names, 1))
    return "; ".join([*statements, "i=i+1", "end", checksum])


def products(rng):
    trips = rng.randint(110, 550)
    op = rng.choice(["<", "<=", "==", ">", ">="])
    pivot = rng.randint(60, trips)
    factor = rng.choice([2, 3, 5, 9, 17, 51, 3507, 1073741823, -1073741824, -3])
    mod = rng.choice([2, 3, 4, 5, 11, 23, 49, 229, 257, 1000003])
    other = rng.choice([f"(i*17)%{mod}", f"i%{mod}", f"i+{pivot}", "i*9", "x",
                        "-2147483649", "2147483647", "i-1000"])
    product = rng.choice(["x*2", "x*3", "x*9", f"x*{factor}", "x*5", "x*(-3)"])
    return (f"i=0; x=3; total=3; while i<{trips}; if i{op}{pivot}; x=(i*19)%{mod}; "
            f"else; x={other}; end; total=(total+({product})%997)%1009; i=i+1; end; total")


def divisors(rng):
    ds = [1, 2, 3, 4, 5, 9, 97, 1000003, 2147483647, 2147483648, 4294967295, 4294967296,
          1234567890123, -1, -2, -7, -99, -4294967295]
    xs = [0, 1, 2, 4294967294, 4294966900, -2147483647, -3, -234, 2147483647, 4611686018427387300]
    body = "def f(d,x,n); i=0; a=0; while i<n; a=(a+(x+i)%d)%1000003; i=i+1; end; a; end; "
    return body + "+".join(f"f({rng.choice(ds)},{rng.choice(xs)},{rng.randint(80, 490)})"
                           for _ in range(5))


def nested(rng):
    trips = rng.randint(200, 700)
    a, b = rng.randint(65, trips - 1), rng.randint(65, trips - 1)
    divisor = rng.choice([1, 2, 4, 8, 17, 31])
    outer = rng.choice([f"i<{a}", f"i=={a}", f"i>{a}", f"i%{divisor}==0"])
    inner = rng.choice([f"i<{b}", f"i>{b}", f"i=={b}", f"i%{divisor}==0"])
    mod = rng.choice([3, 7, 17, 31, 97])
    return (f"i=0; s=0; while i<{trips}; i=i+1; if {outer}; if {inner}; s=s+i%{mod}; "
            "else; s=s-i; end; else; s=s+i*5; end; end; s")


def checked(source, expected):
    # A separately calculated value catches mistakes common to all VM modes.
    return f"{source}; raise('checksum') if s!={expected}; s"


def recursive_blocks(rng):
    trips, width = rng.randint(175, 290), rng.randint(2, 11)
    mod, factor, bias = rng.randint(19, 199), rng.randint(2, 13), rng.randint(0, 17)
    varying = rng.choice([True, False])
    arg = f"i%{width}+1" if varying else str(width)
    s = 0
    for i in range(trips):
        n = i % width + 1 if varying else width
        for v in range(n, 0, -1):
            s = (s * factor + v + bias) % mod if v > width // 2 else (s + v * factor) % mod
    return checked(
        "def walk(n,&b); if n>1; yield(n); walk(n-1,&b); else; yield(n); end; end; "
        f"def run; i=0; t=0; while i<{trips}; walk({arg}) {{ |x| "
        f"if x>{width // 2}; t=(t*{factor}+x+{bias})%{mod}; else; t=(t+x*{factor})%{mod}; end }}; "
        "i=i+1; end; t; end; s=run", s)


def callbacks(rng):
    trips, change = rng.randint(245, 370), rng.randint(157, 244)
    a, b, c = rng.randint(1, 9), rng.randint(2, 27), rng.randint(0, 31)
    s = sum((v * a + c) * b if i < change else v * a + c + b
            for i in range(trips) for v in (i, i + 1))
    return checked(
        f"def apply(v,p); p.call(v*{a}+{c}); end; def each_pair(x); yield(x); yield(x+1); end; "
        f"def run(p,q); i=0; t=0; while i<{trips}; each_pair(i) {{ |x| t=t+apply(x,p) }}; "
        f"i=i+1; p=q if i=={change}; end; t; end; s=run(->(x){{x*{b}}},->(x){{x+{b}}})", s)


def enclosing_blocks(rng):
    trips = rng.randint(231, 470)
    base, step, bias = rng.randint(1, 30), rng.randint(1, 17), rng.randint(1, 10)
    mod, mul = rng.randint(53, 253), rng.randint(1, 11)
    s, extra = 0, bias
    for x in range(trips):
        t = x + bias
        for v in (base, base + step):
            t = (t * mul + v + extra) % mod
        extra += step
        s += t + extra
    return checked(
        f"def twice(n); yield(n); yield(n+{step}); end; def once(x); yield(x); end; "
        f"def run; i=0; sum=0; extra={bias}; while i<{trips}; once(i) {{ |x| t=x+{bias}; "
        f"twice({base}) {{ |v| t=(t*{mul}+v+extra)%{mod} }}; extra=extra+{step}; "
        "sum=sum+t+extra }; i=i+1; end; sum; end; s=run", s)


def dispatch(rng):
    trips = rng.randint(170, 410)
    a, b, c = rng.randint(1, 19), rng.randint(21, 49), rng.randint(1, 15)
    same_shape = rng.choice([False, True])
    init = "@x=x; @y=3" if same_shape else "@y=3; @x=x"
    body = rng.choice(["super(i)", "i+@x"])
    s = sum(i + (b + c if i % 2 else a) for i in range(trips))
    return checked(
        "class A; def initialize(x); @x=x; @y=3; end; def value(i); i+@x; end; end; "
        f"class B<A; def initialize(x); {init}; end; def value(i); {body}+{c}; end; end; "
        f"items=[A.new({a}),B.new({b})]; i=0; s=0; while i<{trips}; "
        "s=s+items[i%2].value(i); i=i+1; end", s)


def rollback(rng):
    trips, change = rng.randint(240, 480), rng.randint(160, 233)
    a, b = rng.randint(1, 21), rng.randint(2, 110)
    # The second yield raises after the first has already updated s.
    s = 2 * trips * a + b + sum(v % b for i in range(trips) if i != change for v in (i, i + 1))
    return checked(
        f"def twice(x); yield(x); yield(x+1); end; i=0; s=0; while i<{trips}; d={b}; "
        f"d=1 if i=={change}; begin; twice(i) {{ |v| s=s+{a}; s=s+v%d; d=0 if i=={change} }}; "
        f"rescue ZeroDivisionError; s=s+{b}; end; i=i+1; end", s)


def readers(rng):
    trips, change = rng.randint(225, 450), rng.randint(120, 220)
    a, b, c = rng.randint(1, 17), rng.randint(19, 49), rng.randint(1, 29)
    other = rng.choice(["V", "W"])
    s = sum(i * (a if i < change else b) + c + int(i >= change and other == "W")
            for i in range(trips))
    return checked(
        f"class V; def initialize(x); @m=x; @c={c}; end; def score(x); x*@m+@c; end; end; "
        f"class W<V; def score(x); x*@m+@c+1; end; end; v=V.new({a}); w={other}.new({b}); "
        f"i=0; s=0; while i<{trips}; s=s+v.score(i); i=i+1; v=w if i=={change}; end", s)


def fields(rng):
    trips, mul, mod = rng.randint(120, 550), rng.randint(2, 19), rng.randint(59, 509)
    x, y = rng.randint(0, 38), rng.randint(1, 31)
    a, b = x, y
    for i in range(trips):
        a = (a * mul + b + i) % mod
        b = (b + a) % mod
    return checked(
        f"class V; def initialize; @a={x}; @b={y}; end; def run; i=0; while i<{trips}; "
        f"@a=(@a*{mul}+@b+i)%{mod}; @b=(@b+@a)%{mod}; i=i+1; end; @a+@b; end; end; "
        "s=V.new.run", a + b)


def iter_times_range(rng):
    n = rng.randint(200, 520)
    kind = rng.choice(["times", "excl", "incl"])
    base = 0 if kind == "times" else rng.randint(-120, 80)
    mul, bias = rng.randint(2, 9), rng.randint(1, 29)
    cut = base + rng.randint(16, 96)
    stop = rng.choice([None, base + rng.randint(175, n - 5)])
    values = range(0, n) if kind == "times" else range(base, base + n + (kind == "incl"))
    recv = f"{n}.times" if kind == "times" else f"({base}{'..' if kind == 'incl' else '...'}{base + n}).each"
    brk = f"; break if x=={stop}" if stop is not None else ""
    if base >= 0 and rng.choice([True, False]):
        mod = rng.choice([97, 199, 509, 1009])
        s = 0
        for x in values:
            s = (s + x * mul) % mod if x < cut else (s + x + bias) % mod
            if stop is not None and x == stop:
                break
        return checked(
            f"s=0; {recv} {{ |x| if x<{cut}; s=(s+x*{mul})%{mod}; else; s=(s+x+{bias})%{mod}; end{brk} }}",
            s)
    s = 0
    for x in values:
        s = s + x * mul + bias if x < cut else s - x
        if stop is not None and x == stop:
            break
    return checked(
        f"s=0; {recv} {{ |x| if x<{cut}; s=s+x*{mul}+{bias}; else; s=s-x; end{brk} }}",
        s)


def iter_array_each_map(rng):
    n = rng.randint(180, 480)
    mul, bias, mod = rng.randint(2, 9), rng.randint(1, 29), rng.choice([97, 251, 1009])
    mode = rng.choice(["each", "map", "float_bail", "div_rollback"])
    setup = f"a=[]; i=0; while i<{n}; a.push(i); i=i+1; end; "
    if mode == "each":
        cut = rng.randint(16, 96)
        s = 0
        for x in range(n):
            s = (s + x * mul + bias) % mod if x < cut else (s + x) % mod
        return checked(
            setup + f"s=0; a.each {{ |x| if x<{cut}; s=(s+x*{mul}+{bias})%{mod}; else; s=(s+x)%{mod}; end }}",
            s)
    if mode == "map":
        vals = [(x * mul + bias) % mod for x in range(n)]
        s = sum(vals) + n + vals[0] + vals[n // 2] + vals[-1]
        return checked(
            setup + f"s=0; b=a.map {{ |x| y=(x*{mul}+{bias})%{mod}; s=s+y; y }}; "
            f"s=s+b.length+b[0]+b[{n // 2}]+b[-1]", s)
    if mode == "float_bail":
        bad = rng.randint(135, n - 10)
        vals = [x * 2 for x in range(n)]
        vals[bad] = 7
        s = n + vals[bad] + vals[bad + 1] + vals[-1] + n
        return checked(
            setup + f"a[{bad}]=3.5; s=0; b=a.map {{ |x| s=s+1; x*2 }}; "
            f"s=s+b[{bad}].to_i+b[{bad + 1}]+b[-1]+b.length", s)
    boom = rng.randint(135, n - 10)
    return checked(
        setup + f"s=0; begin; a.map {{ |x| s=s+1; 37%(x-{boom}) }}; rescue ZeroDivisionError; s; end",
        boom + 1)


def iter_find_predicates(rng):
    n = rng.randint(200, 520)
    setup = f"a=[]; i=0; while i<{n}; a.push(i); i=i+1; end; "
    mode = rng.choice(["ge", "expr", "miss", "side_effect", "lambda"])
    limit = rng.randint(135, n - 5)
    if mode == "ge":
        return checked(setup + f"s=a.find {{ |x| x>={limit} }}", limit)
    if mode == "expr":
        mul, bias = rng.randint(2, 7), rng.randint(1, 23)
        cut = limit * mul + bias
        return checked(setup + f"s=a.detect {{ |x| x*{mul}+{bias}>={cut} }}", limit)
    if mode == "miss":
        fb = rng.randint(11, 99)
        return checked(setup + f"s=a.find(->(){{{fb}}}) {{ |x| x>{n + 5} }}", fb)
    if mode == "side_effect":
        return checked(setup + f"c=0; r=a.find {{ |x| c=c+1; x>={limit} }}; s=c+r", 2 * limit + 1)
    return checked(setup + f"def mk(m); ->(v){{v>=m}}; end; p=mk({limit}); s=a.find(&p)", limit)


def iter_array_extensions(rng):
    n = rng.randint(180, 460)
    mul, bias = rng.randint(2, 7), rng.randint(1, 19)
    setup = f"a=[]; i=0; while i<{n}; a.push(i); i=i+1; end; "
    mode = rng.choice(["helper", "map_yield", "early_return", "forwarded_proc"])
    if mode == "helper":
        s = sum(x * mul + bias for x in range(n))
        return checked(
            setup + f"class Array; def helper(x); x*{mul}+{bias}; end; "
            "def ext_sum; t=0; each {|x| t=t+helper(x)}; t; end; end; s=a.ext_sum", s)
    if mode == "map_yield":
        k = rng.randint(1, 11)
        mid = rng.randint(100, n - 20)
        vals = [((x + k) + bias) * mul for x in range(n)]
        s = n + vals[mid] + vals[-1] + n
        return checked(
            setup + f"class Array; def ext_map(k); map {{|x| yield(x+k)*{mul}}}; end; end; "
            f"s=0; b=a.ext_map({k}) {{|x| s=s+1; x+{bias}}}; s=s+b[{mid}]+b[-1]+b.length", s)
    if mode == "early_return":
        limit = rng.randint(135, n - 10)
        return checked(
            setup + "class Array; def ext_first; each {|x| return x if yield(x)}; -1; end; end; "
            f"s=0; r=a.ext_first {{|x| s=s+1; x>={limit}}}; s=s+r", 2 * limit + 1)
    init = rng.randint(1, 31)
    total = init + sum(range(n))
    return checked(
        setup + "class Array; def ext_list; map {|x| yield(x)}; end; end; "
        f"def acc(v); ->(x){{v=v+x}}; end; f=acc({init}); b=a.ext_list(&f); s=b[-1]+f.call(0)",
        2 * total)


def iter_alias_redef_gc(rng):
    n = rng.randint(200, 420)
    pivot = rng.randint(135, n - 20)
    mul, bias = rng.randint(2, 7), rng.randint(1, 19)
    setup = f"a=[]; i=0; while i<{n}; a.push(i); i=i+1; end; "
    mode = rng.choice(["redef_helper", "gc_forwarded", "gc_proc_bail", "redef_each", "alias_each"])
    if mode == "redef_helper":
        r1 = sum(x * mul + x * mul for x in range(n))
        r2 = sum((x + 1) + x * mul for x in range(n))
        return checked(
            setup + f"class Array; def step_v(x); x*{mul}; end; alias orig_step step_v; "
            "def run_all; t=0; each {|x| t=t+step_v(x)+orig_step(x)}; t; end; end; "
            "r1=a.run_all; class Array; def step_v(x); x+1; end; end; r2=a.run_all; s=r1+r2",
            r1 + r2)
    if mode == "gc_forwarded":
        rounds = rng.randint(8, 14)
        per = sum(x * mul + bias for x in range(n))
        return checked(
            setup + "class Array; def run_fwd; map {|x| yield(x)}; end; end; "
            f"s=0; j=0; b=nil; while j<{rounds}; b=a.run_fwd {{|x| y=x*{mul}+{bias}; s=s+y; y}}; "
            "j=j+1; end; s=s+b[0]+b[-1]+b.length",
            rounds * per + bias + ((n - 1) * mul + bias) + n)
    if mode == "gc_proc_bail":
        bad = rng.randint(135, n - 10)
        rounds = rng.randint(6, 10)
        even_mul = rng.choice([2, 4, 6, 8])
        bad_val = 7 * (even_mul // 2) + bias
        return checked(
            setup + f"a[{bad}]=3.5; class Array; def run_fwd; map {{|x| yield(x)}}; end; end; "
            f"def mk(m,b); ->(x){{x*m+b}}; end; p=mk({even_mul},{bias}); s=0; j=0; "
            f"while j<{rounds}; b=a.run_fwd(&p); s=s+b[{bad}].to_i+b[-1]+b.length; j=j+1; end",
            rounds * (bad_val + ((n - 1) * even_mul + bias) + n))
    if mode == "redef_each":
        extra = rng.randint(10, 99)
        return checked(
            setup + f"r1=a.find {{|x| x>={pivot}}}; def a.each; yield({extra}); end; "
            "r2=a.find {true}; s=r1+r2", pivot + extra)
    extra = rng.randint(10, 99)
    r1 = sum(x * mul for x in range(n))
    return checked(
        setup + f"class Array; alias my_each each; def via_alias; t=0; my_each {{|x| t=t+x*{mul}}}; "
        f"t; end; end; r1=a.via_alias; class Array; def each; yield({extra}); end; end; "
        "r2=a.via_alias; r3=a.find {true}; s=r1+r2+r3", r1 + r1 + extra)


def real_hash_string(rng):
    trips = rng.randint(120, 260)
    k1 = rng.choice(["name", "id", "tag", "key"])
    k2 = rng.choice(["score", "val", "cnt", "num"])
    k3 = rng.choice(["miss", "absent", "none"])
    base = rng.randint(1, 29)
    mul = rng.randint(2, 7)
    s = 0
    for i in range(trips):
        tag = f"p{i % 7}:{i % 5}"
        v = (i * mul + base) % 97
        s += v * 2 + len(tag) + 1
    return checked(
        f"def run_h; t=0; i=0; while i<{trips}; tag='p'+(i%7).to_s+':'+(i%5).to_s; "
        f"h={{'{k1}'=>tag,'{k2}'=>(i*{mul}+{base})%97}}; h['{k2}']=h['{k2}']*2; "
        f"h['{k1}']=h['{k1}']+'!'; m=h['{k3}']; t=t+h['{k2}']+h['{k1}'].bytesize; "
        "if m!=nil; t=t+99; end; i=i+1; end; t; end; s=run_h", s)


def real_scalar_array(rng):
    trips = rng.randint(140, 280)
    c1, c2, c3 = rng.randint(2, 7), rng.randint(3, 11), rng.randint(1, 19)
    mode = rng.choice(["basic", "alias", "overflow"])
    if mode == "basic":
        s = sum(i + i * c1 + i * c2 + c3 for i in range(trips))
        return checked(
            f"def f(x); if x>=0; a=[x,x*{c1},x*{c2},{c3}]; a[0]+a[1]+a[2]+a[3]; else; 0; end; end; "
            f"i=0; s=0; while i<{trips}; s=s+f(i); i=i+1; end", s)
    if mode == "alias":
        s = sum(2 * (i + i * c1 + c3) for i in range(trips))
        return checked(
            f"def f(x); a=[x,x*{c1},{c3}]; b=a; a[0]+a[1]+a[2]+b[0]+b[1]+b[2]; end; "
            f"i=0; s=0; while i<{trips}; s=s+f(i); i=i+1; end", s)
    big = 1 << 60
    s = sum(i * 3 for i in range(trips)) + 1
    return checked(
        "def f(x); a=[x,x+x]; a[0]+a[1]; end; i=0; s=0; "
        f"while i<{trips}; s=s+f(i); i=i+1; end; r=f({big}); if r=={big * 3}; s=s+1; else; s=s+99; end", s)


def real_dynamic_oo(rng):
    trips = rng.randint(120, 240)
    w = rng.randint(2, 9)
    b1, b2 = rng.randint(5, 31), rng.randint(32, 99)
    s = 0
    for i in range(trips):
        kind = i % 3
        base = (i * w + b1) if kind == 0 else ((i + b2) if kind == 1 else (i * 2 + 3))
        if i % 47 == 0:
            base += b2
        s += base
    return checked(
        f"class RBase; def initialize(k,v); @k=k; @v=v; end; "
        f"def calc(mul: 1); case @k; when :a; @v*mul+{b1}; when :b; @v+{b2}; else; @v*2+3; end; end; end; "
        "KS=[:a,:b,:c]; i=0; s=0; while i<" + str(trips) + "; o=RBase.new(KS[i%3],i); "
        f"if i%47==0; def o.extra; {b1}; end; o.extra; def o.extra; {b2}; end; end; "
        f"s=s+o.calc(mul: {w}); if o.respond_to?(:extra); s=s+o.extra; end; i=i+1; end", s)


def real_control_fiber(rng):
    trips = rng.randint(100, 200)
    step = rng.randint(3, 17)
    pivot = rng.randint(40, trips - 10)
    s = sum((i + step if i < pivot else i + step * 2) for i in range(trips)) + step
    return checked(
        f"def bump(x); x+{step}; end; fib=Fiber.new {{ |n| j=0; while j<n; Fiber.yield(bump(j)); j=j+1; end; {step} }}; "
        f"i=0; s=0; while i<{trips}; s=s+fib.resume({trips}); "
        f"if i=={pivot - 1}; def bump(x); x+{step * 2}; end; end; i=i+1; end; s=s+fib.resume({trips})", s)


def real_generational(rng):
    trips = rng.randint(160, 300)
    mod = rng.choice([17, 31, 47, 73])
    keep = rng.randint(8, 24)
    ring = [0] * keep
    s = 0
    for i in range(trips):
        lbl = f"g{i % mod}:{i % 7}"
        ring[i % keep] = len(lbl) + (i % mod)
        s += ring[i % keep]
    return checked(
        f"ring=[]; k=0; while k<{keep}; ring.push({{'v'=>0,'s'=>'x'}}); k=k+1; end; "
        f"i=0; s=0; while i<{trips}; lbl='g'+(i%{mod}).to_s+':'+(i%7).to_s; "
        f"h=ring[i%{keep}]; h['s']=lbl; h['v']=lbl.bytesize+(i%{mod}); "
        "t='pad:'+lbl+':0123456789'; s=s+h['v']; if t.bytesize==0; s=s+99; end; i=i+1; end", s)


def growing_ring(rng):
    # Vary when []= first sees an existing element relative to warmup,
    # the pause windows and the first opportunity to rebuild the loop.
    width = rng.choice([7, 63, 64, 65, 80, 127, 193, 256, rng.randint(32, 400)])
    n = rng.randint(width + 400, width + 1300)
    factor, bias = rng.randint(-11, 11), rng.randint(-35, 35)
    expr, score = rng.choice([
        ("@x", lambda x, y: x),
        (f"@x*@y+({bias})", lambda x, y: x*y+bias),
        (f"({factor})*@y-@x", lambda x, y: factor*y-x),
        (f"@x-@y*({factor})", lambda x, y: x-y*factor),
    ])
    total = sum(score(i, i+bias) for i in range(n))
    last = ((n-1)//width)*width
    return checked(
        "class Pair; def initialize(x,y); @x=x; @y=y; end; "
        f"def score; {expr}; end; end; ring=[]; i=0; s=0; while i<{n}; "
        f"v=Pair.new(i,i+({bias})); ring[i%{width}]=v; s=s+v.score; i=i+1; end; "
        "s=s+ring.length+ring[0].score", total+width+score(last, last+bias))


def changing_reader(rng):
    # A failed guard must resume after push and before score. Returning
    # to the first receiver also exercises recovery from repeated misses.
    x, y, k = rng.randint(-100, 100), rng.randint(-100, 100), rng.randint(-8, 8)
    n, m = rng.randint(150, 400), rng.randint(1, 300)
    other, value = rng.choice([
        (f"run(Line.new({y},{x}).tag,{m})", y*k-x),
        (f"run(Line.new({y}.0,{x}),{m}).to_i", y*k-x),
        (f"run(Other.new({y},{x}),{m})", y+x),
    ])
    return checked(
        "class Line; def initialize(x,y); @x=x; @y=y; end; def tag; @tag=1; self; end; "
        f"def score; @x*({k})-@y; end; end; class Other < Line; def score; @y+@x; end; end; "
        "def run(v,n); a=[]; i=0; t=0; while i<n; a.push(i); t=t+v.score; i=i+1; end; "
        "t+a.length; end; "
        f"obj=Line.new({x},{y}); s=run(obj,{n})+{other}+run(obj,800)",
        (x*k-y+1)*(n+800)+(value+1)*m)


def class_decisions(rng):
    """Vary the order of the arms and change dispatch after warmup."""
    arms = [("String", "11"), ("Hash", "13"), ("Array", "17"),
            ("Float", f"((v+y)*{rng.randint(2, 5)}-y).to_i"), ("Integer", "v+19")]
    rng.shuffle(arms)
    body = " ".join(f"when {klass}; {expr};" for klass, expr in arms)
    inputs = ["'x'", "{}", "[]", "Child.new", "-2.5", "0.0", "9", "true", ":k", "nil"]
    rng.shuffle(inputs)
    # A late match can send an unexpected type into an arithmetic arm.
    # Only replace a predicate whose result selects a constant expression.
    change = rng.choice(["String", "Hash", "Array"])
    return (f"class Child<Hash; end; def score(v,y); case v; {body} else; 23; end; end; "
            f"a=[{','.join(inputs)}]; b=[{rng.randint(-7, 7)},1.5]; i=0; t=0; "
            f"while i<{rng.randint(185, 350)}; t=t+score(a[i%10],b[i%2]); i=i+1; end; "
            f"def {change}.===(x); true; end; t+score(nil,1)")


def keyword_decisions(rng):
    """Exercise small and table-backed keyword packets at the same method."""
    defaults = [rng.randint(1, 50) for _ in range(4)]
    signature = ", ".join(f"{k}: {v}" for k, v in zip("abcd", defaults))
    calls = []
    for n in rng.sample(range(5), 5):
        args = ", ".join(f"{k}: {rng.choice(['nil', 'false', str(rng.randint(1, 30))])}"
                         for k in rng.sample("abcd", n))
        calls.append(f"score({args})")
    return (f"def score({signature}); x=(a || 0)+(b || 0)*2; "
            f"y=(c || 0)*3+(d || 0)*4; x+y; end; i=0; t=0; "
            f"while i<{rng.randint(65, 135)}; t=t+{'+'.join(calls)}; i=i+1; end; t")


def nested_ast_poly(rng):
    """Polymorphic recursive AST evaluation with lexical chains and rescue."""
    trips = rng.randint(120, 220)
    k1, k2 = rng.randint(2, 7), rng.randint(3, 11)
    bias = rng.randint(1, 19)
    div_hit = rng.randint(13, 37)
    s = 0
    for i in range(trips):
        x = i % 23
        d = 0 if i % div_hit == 0 else (5 + i % 11)
        if d == 0:
            res = x * k2 + bias
        else:
            res = (x * k1 + bias) % d + (x + 1 if x < 10 else x - 1)
        s = (s * 31 + res) % 1000003
    return checked(
        "class EE < StandardError; end; "
        "class EF; def initialize(p = nil); @p = p; @v = {}; end; "
        "def bind(k, v); @v[k] = v; v; end; "
        "def get(k); if @v.key?(k); @v[k]; else; if @p != nil; @p.get(k); else; raise(EE, k); end; end; end; end; "
        "class Lit; def initialize(v); @v = v; end; def ev(e); @v; end; end; "
        "class Var; def initialize(n); @n = n; end; def ev(e); e.get(@n); end; end; "
        "class Bin; def initialize(op, l, r); @op = op; @l = l; @r = r; end; "
        "def ev(e); a = @l.ev(e); b = @r.ev(e); "
        "case @op; when :add; a + b; when :sub; a - b; when :mul; a * b; "
        "when :mod; raise(EE, 'z') if b == 0; a % b; when :lt; a < b; else; 0; end; end; end; "
        "class IfN; def initialize(c, y, n); @c = c; @y = y; @n = n; end; "
        "def ev(e); if @c.ev(e); @y.ev(e); else; @n.ev(e); end; end; end; "
        "class TryN; def initialize(a, b); @a = a; @b = b; end; "
        "def ev(e); begin; @a.ev(e); rescue EE; @b.ev(e); end; end; end; "
        f"p1 = Bin.new(:mod, Bin.new(:add, Bin.new(:mul, Var.new('x'), Lit.new({k1})), Var.new('b')), Var.new('d')); "
        "p2 = IfN.new(Bin.new(:lt, Var.new('x'), Lit.new(10)), Bin.new(:add, Var.new('x'), Lit.new(1)), Bin.new(:sub, Var.new('x'), Lit.new(1))); "
        f"fb = Bin.new(:add, Bin.new(:mul, Var.new('x'), Lit.new({k2})), Var.new('b')); "
        "prog = TryN.new(Bin.new(:add, p1, p2), fb); "
        f"s = 0; i = 0; while i < {trips}; "
        f"e0 = EF.new(nil); e0.bind('x', i % 23); e0.bind('b', {bias}); "
        f"dv = if i % {div_hit} == 0; 0; else; 5 + i % 11; end; "
        "e1 = EF.new(e0); e1.bind('d', dv); "
        "e2 = EF.new(e1); e2.bind('u', i); "
        "s = (s * 31 + prog.ev(e2)) % 1000003; i = i + 1; end", s)


def nested_tail_chain(rng):
    """Self-tail recursion across short/deep chains, subclasses, shapes, locals and raises."""
    depth = rng.choice([2, 4, 8, 15, 16, 17, 24, rng.randint(3, 28)])
    trips = rng.randint(90, 160)
    mode = rng.choice(["plain", "subclass", "shape", "raise_bt", "local_nil", "acc2"])
    if mode == "acc2":
        n = rng.randint(5, 24)
        base = rng.randint(1, 25)
        per = base + n * (n + 1) // 2
        return checked(
            "class Acc; def go(n, s); if n == 0; s; else; go(n - 1, s + n); end; end; end; "
            f"o = Acc.new; s = 0; i = 0; while i < {trips}; s = s + o.go({n}, {base}); i = i + 1; end",
            trips * per)
    if mode == "local_nil":
        return checked(
            "class Loc; def go(n); if n > 0; tmp = n; end; if n == 0; if tmp == nil; 3; else; 99; end; else; go(n - 1); end; end; end; "
            f"o = Loc.new; s = 0; i = 0; while i < {trips}; s = s + o.go({depth}); i = i + 1; end",
            trips * 3)
    if mode == "raise_bt":
        d = rng.randint(2, 12)
        return checked(
            "class Nd; def initialize(p, v); @p = p; @v = v; end; "
            "def find(k); if @v == k; @v; else; if @p != nil; @p.find(k); else; raise('e'); end; end; end; end; "
            f"c = Nd.new(nil, 0); j = 1; while j <= {d}; c = Nd.new(c, j); j = j + 1; end; "
            f"s = 0; i = 0; while i < {trips}; s = s + c.find(0); i = i + 1; end; "
            "begin; c.find(-1); rescue RuntimeError => e; s = s + e.backtrace.length; end",
            d + 2)
    if mode == "subclass":
        hit = rng.randint(1, depth)
        val = rng.randint(10, 99)
        return checked(
            "class Nd; def initialize(p, v); @p = p; @v = v; end; "
            "def find(k); if @v == k; @v; else; if @p != nil; @p.find(k); else; -1; end; end; end; end; "
            f"class Sub < Nd; def find(k); {val}; end; end; "
            f"c = Nd.new(nil, 0); j = 1; while j <= {depth}; c = if j == {hit}; Sub.new(c, j); else; Nd.new(c, j); end; j = j + 1; end; "
            f"s = 0; i = 0; while i < {trips}; s = s + c.find(0); i = i + 1; end",
            trips * val)
    if mode == "shape":
        hit = rng.randint(0, depth)
        return checked(
            "class Nd; def initialize(p, v); @p = p; @v = v; end; "
            "def mark; @extra = 1; self; end; "
            "def find(k); if @v == k; @v; else; if @p != nil; @p.find(k); else; -1; end; end; end; end; "
            f"c = Nd.new(nil, 0); c.mark if {hit} == 0; "
            f"j = 1; while j <= {depth}; c = Nd.new(c, j); c.mark if j == {hit}; j = j + 1; end; "
            f"s = 0; i = 0; while i < {trips}; s = s + c.find(0) + c.find({depth}); i = i + 1; end",
            trips * depth)
    target = rng.randint(0, depth)
    return checked(
        "class Nd; def initialize(p, v); @p = p; @v = v; end; "
        "def find(k); if @v == k; @v; else; if @p != nil; @p.find(k); else; -1; end; end; end; end; "
        f"c = Nd.new(nil, 0); j = 1; while j <= {depth}; c = Nd.new(c, j); j = j + 1; end; "
        f"s = 0; i = 0; while i < {trips}; s = s + c.find({target}); i = i + 1; end",
        trips * target)


def nested_hash_key_get(rng):
    """Hash key? + [] probe reuse on small/table Hashes, falsy values and mutations."""
    trips = rng.randint(120, 240)
    nkeys = rng.choice([1, 2, 3, 5, 7])
    vals = [rng.choice([None, False, rng.randint(1, 50)]) for _ in range(nkeys)]
    keys = [f"k{j}" for j in range(nkeys)]
    mutate = rng.choice([False, True])
    lit = ", ".join(
        f"'{k}' => {'nil' if v is None else ('false' if v is False else v)}"
        for k, v in zip(keys, vals)
    )
    probe_keys = keys + ["miss"]
    s = 0
    for i in range(trips):
        idx = i % len(probe_keys)
        if idx < nkeys:
            if mutate:
                s += 77
            else:
                v = vals[idx]
                s += 100 if v is None else (200 if v is False else v)
        else:
            s += 3
    if mutate:
        body = "if @h.key?(k); @h[k] = 77; @h[k]; else; 3; end"
    else:
        body = "if @h.key?(k); v = @h[k]; if v == nil; 100; elsif v == false; 200; else; v; end; else; 3; end"
    pk_lit = ", ".join(f"'{k}'" for k in probe_keys)
    return checked(
        f"class Box; def initialize; @h = {{{lit}}}; end; def step(k); {body}; end; end; "
        f"b = Box.new; ks = [{pk_lit}]; s = 0; i = 0; "
        f"while i < {trips}; s = s + b.step(ks[i % {len(probe_keys)}]); i = i + 1; end", s)


def nested_poly_plus_nil(rng):
    """Polymorphic Fixnum/String + and guard-free nil comparisons with late override."""
    trips = rng.randint(110, 220)
    str_first = rng.choice([True, False])
    a_val = rng.randint(1, 40)
    redef = rng.choice(["none", "eq", "neq", "int_plus"])
    s = 0
    for i in range(trips):
        is_str = (i < 70) if str_first else (i >= 70 and i % 2 == 0)
        v = 3 if is_str else (i + a_val)
        s += v + (1 if i % 3 == 0 else 2)
    extra = 0
    tail = ""
    if redef == "eq":
        tail = "class Tag; def ==(o); true; end; end; s = s + chk(Tag.new, 1, 2)"
        extra = (1 + 2) + 1
    elif redef == "neq":
        tail = "class Tag; def !=(o); false; end; end; s = s + chk(Tag.new, 1, 2)"
        extra = (1 + 2) + 2
    elif redef == "int_plus":
        tail = "class Integer; alias _o +; def +(x); _o(x)._o(5); end; end; s = s._o(chk(nil, 3, 4))"
        extra = (3 + 4 + 5) + 1 + 5
    cond = "i < 70" if str_first else "i >= 70 && i % 2 == 0"
    return checked(
        "class Tag; end; def chk(x, a, b); r = a + b; "
        "v = if r == nil; 0; elsif x == nil; 1; else; 2; end; "
        "if x != nil; v = v; end; "
        "n = case r; when String; r.bytesize; else; r; end; n + v; end; "
        f"tg = Tag.new; s = 0; i = 0; while i < {trips}; "
        "x = if i % 3 == 0; nil; else; tg; end; "
        f"s = s + (if {cond}; chk(x, 'a', 'bc'); else; chk(x, i, {a_val}); end); i = i + 1; end; {tail}",
        s + extra)


def nested_opt_ctor(rng):
    """Optional-default constructors with varying arity, inline ivars and GC."""
    trips = rng.randint(120, 240)
    d1, d2 = rng.randint(1, 30), rng.randint(1, 30)
    s = 0
    for i in range(trips):
        m = i % 3
        b = d1 if m == 0 else (i % 7)
        c = d2 if m < 2 else (i % 5)
        s += i + b + c
    return checked(
        f"class Rec; def initialize(a, b = {d1}, c = {d2}); @a = a; @b = b; @c = c; end; "
        "def total; @a + @b + @c; end; end; "
        f"s = 0; i = 0; while i < {trips}; m = i % 3; "
        "r = if m == 0; Rec.new(i); elsif m == 1; Rec.new(i, i % 7); else; Rec.new(i, i % 7, i % 5); end; "
        "s = s + r.total; i = i + 1; end", s)


def adaptive_zero_trip_loop(rng):
    """Short loop prefixes exiting at to_s without completing backedges, then shifting."""
    n1 = rng.randint(150, 420)
    n2 = rng.randint(120, 320)
    k = rng.randint(2, 9)
    bias = rng.randint(1, 19)
    s1 = sum(len(f"k{((i * k + bias) % 53) % 7}") + ((i * k + bias) % 53) for i in range(n1))
    s2 = sum(((i * k + bias) % 53) + (i % 4) * 3 for i in range(n2))
    return checked(
        f"def loop_step(n, fast); i = 0; t = 0; while i < n; "
        f"m = i % 4; v = (i * {k} + {bias}) % 53; "
        "if fast; t = t + v + m * 3; "
        "else; s = 'k' + (v % 7).to_s; t = t + s.bytesize + v; end; "
        "i = i + 1; end; t; end; "
        f"s = loop_step({n1}, false) + loop_step({n2}, true)",
        s1 + s2)


def adaptive_aba_loop(rng):
    """A -> B -> A loop transitions with pauses, resumes, and optional redefinition."""
    na = rng.randint(140, 280)
    nb = rng.randint(260, 520)
    nc = rng.randint(200, 420)
    m = rng.randint(3, 13)
    d = rng.randint(1, 11)
    redef = rng.choice([False, True])
    d2 = d + rng.randint(1, 7) if redef else d
    sa = sum((i * m + d) % 97 for i in range(na))
    sb = sum(len(str((i * m) % 31)) + (i % 5) for i in range(nb))
    sc = sum((i * m + d2) % 97 for i in range(nc))
    mid = f"def bump(x); x + {d2}; end; " if redef else ""
    return checked(
        f"def bump(x); x + {d}; end; "
        f"def drive(n, mode); i = 0; t = 0; while i < n; "
        f"x = i * {m}; "
        "if mode == 0; t = t + (bump(x) % 97); "
        "else; t = t + (x % 31).to_s.bytesize + (i % 5); end; "
        "i = i + 1; end; t; end; "
        f"a = drive({na}, 0); b = drive({nb}, 1); {mid}c = drive({nc}, 0); s = a + b + c",
        sa + sb + sc)


def leaf_to_s_loop(rng):
    """Allocating loop with Integer#to_s, Symbol#to_s, String#+ and small Hash/Array."""
    n = rng.randint(80, 160)
    mod1 = rng.randint(7, 29)
    mod2 = rng.randint(5, 19)
    k = rng.randint(2, 9)
    s = 0
    for i in range(n):
        tag = f"e{(i + k) % mod1}:{i % mod2}"
        v = (i % 31) * k + len(tag)
        s += v + len(tag) + (i % 11)
    return checked(
        "class Ef; def initialize(a, b, t); @a = a; @b = b; @t = t; end; "
        "def fold; @a * @b + @t.bytesize; end; end; "
        f"s = 0; i = 0; while i < {n}; "
        f"tag = 'e' + ((i + {k}) % {mod1}).to_s + ':' + (i % {mod2}).to_s; "
        f"tmp = Ef.new(i % 31, {k}, tag); h = {{'k' => tag, 'v' => tmp.fold}}; "
        "s = s + h['v'] + tag.bytesize + (i % 11); i = i + 1; end", s)


def leaf_respond_and_singletons(rng):
    """Polymorphic respond_to?, singleton methods, respond_to_missing?, and frozen?."""
    n = rng.randint(90, 170)
    b1, b2, b3 = rng.randint(3, 19), rng.randint(5, 23), rng.randint(7, 29)
    s = 0
    for i in range(n):
        kind = i % 4
        if kind == 0:
            s += b1 + 10
        elif kind == 1:
            s += b2 + 10
        elif kind == 2:
            s += b3 + 20
        else:
            s += 1
    return checked(
        f"class A; def bonus; {b1}; end; end; "
        "class B; end; "
        f"class C; def respond_to_missing?(m, inc = false); m == :ghost; end; def method_missing(m, *a); {b3}; end; end; "
        "def eval_obj(o); t = 0; "
        "if o.respond_to?(:bonus); t = t + o.bonus + 10; else; "
        "if o.respond_to?(:ghost); t = t + o.ghost + 20; else; t = t + 1; end; end; t; end; "
        f"o0 = A.new; o1 = B.new; def o1.bonus; {b2}; end; o2 = C.new; o3 = B.new; "
        "arr = [o0, o1, o2, o3]; "
        f"s = 0; i = 0; while i < {n}; s = s + eval_obj(arr[i % 4]); i = i + 1; end", s)


def leaf_mixed_float_bits_alias(rng):
    """Mix Fixnum+Float, Float==nil, bit shifts, succ, <=>, empty?, frozen?, and singleton String."""
    n = rng.randint(85, 165)
    sh = rng.randint(1, 3)
    hit = rng.randint(70, n - 5)
    s = 0
    for i in range(n):
        ex = 0 if i % 4 == 0 else int(i + 0.5)
        f = int(i + 0.5)
        b = ((i & 15) << sh) + ((i >> 1) & 7) + (i + 1) + ((i > 10) - (i < 10))
        em = 1 if (i % 5) == 0 else 0
        s += ex + f + b + em + (99 if i == hit else 2)
    return checked(
        f"def mix(x, ex, h, txt); r = if ex == nil; 0; else; ex.to_i; end; "
        f"f = x + 0.5; b = ((x & 15) << {sh}) + ((x >> 1) & 7) + x.succ + (x <=> 10); "
        "em = (h.empty? && 1 || 0) + (txt.frozen? && 8 || 0); "
        "r + f.to_i + b + em + txt.to_s.bytesize; end; "
        "sub = 'xy'; def sub.bytesize; 99; end; "
        f"s = 0; i = 0; while i < {n}; "
        "ex = if i % 4 == 0; nil; else; i + 0.5; end; "
        "hh = if i % 5 == 0; {}; else; {'3' => 17}; end; "
        f"tx = if i == {hit}; sub; else; 'ab'; end; "
        "s = s + mix(i, ex, hh, tx); i = i + 1; end", s)


def leaf_early_return_nested(rng):
    """Early OP_RETURN across branches in direct and nested SF_OP_CALL_RUBY methods."""
    n = rng.randint(100, 190)
    base = rng.randint(3, 25)
    m1, m2 = rng.randint(2, 7), rng.randint(3, 9)
    s = 0
    for i in range(n):
        if i % 6 == 0:
            v = base + 100
        elif i % 5 == 0:
            v = base + i * m1
        else:
            v = base + i * m2 + 1
        s += v
    return checked(
        f"class R; def initialize(b); @b = b; end; "
        "def pick(x, early); "
        "if early; a = @b + 100; return a; end; "
        f"if x % 5 == 0; c = @b + x * {m1}; return c; end; "
        f"d = @b + x * {m2}; d + 1; end; "
        "def run(n); i = 0; t = 0; while i < n; t = t + pick(i, i % 6 == 0); i = i + 1; end; t; end; end; "
        f"s = R.new({base}).run({n})", s)


def orm_poly_new_super(rng):
    """Polymorphic Class#new across 6-8 leaf subclasses, prepend, super chains, and return inside initialize."""
    n = rng.randint(85, 165)
    kcnt = rng.randint(6, 8)
    padd = rng.randint(2, 11)
    bias = rng.randint(1, 19)
    rmod = rng.randint(3, 7)
    s = 0
    for i in range(n):
        c = i % kcnt
        a = i % 11
        b = (i * 3) % 13
        extra = (bias + c) if (i % rmod == 0) else (a + b + c)
        s += (i % 29) + padd + extra
    defs = []
    names = []
    for c in range(kcnt):
        nm = f"K{c}"
        names.append(nm)
        defs.append(
            f"class {nm} < Base; def initialize(r, flg: false); super(r, flg: flg); "
            f"if flg; @x{c} = {bias + c}; return 777; end; @x{c} = r['a'] + r['b'] + {c}; end; "
            f"def val; super + @x{c}; end; end"
        )
    return checked(
        f"module Pre; def initialize(r, flg: false); @p = {padd}; super(r, flg: flg); end; "
        "def val; super + @p; end; end; "
        "class Base; prepend Pre; def initialize(r, flg: false); @id = r['id']; end; def val; @id; end; end; "
        + "; ".join(defs) + "; "
        f"KS = [{', '.join(names)}]; s = 0; i = 0; while i < {n}; "
        "row = {'id' => i % 29, 'a' => i % 11, 'b' => (i * 3) % 13}; "
        f"o = KS[i % {kcnt}].new(row, flg: i % {rmod} == 0); s = s + o.val; i = i + 1; end", s)


def orm_keywords_and_defaults(rng):
    """Multi-keyword sends, omitted defaults, 0-kw calls, false/nil explicit values, and forwarded super."""
    n = rng.randint(85, 165)
    da = rng.randint(2, 15)
    db = rng.randint(3, 17)
    dc = rng.randint(1, 11)
    scale = rng.randint(2, 6)
    s = 0
    for i in range(n):
        m = i % 4
        if m == 0:
            a, b, flag = da, db, False
        elif m == 1:
            a, b, flag = i % 9, db, True
        elif m == 2:
            a, b, flag = da, i % 7, False
        else:
            a, b, flag = i % 5, i % 11, True
        v = a * scale + b + (dc if flag else 0) + (i % 13)
        s += v + 1
    return checked(
        f"class KB; def calc(x, a: {da}, b: {db}, flag: false); "
        f"a * {scale} + b + (if flag; {dc}; else; 0; end) + x; end; end; "
        f"class KS < KB; def calc(x, a: {da}, b: {db}, flag: false); "
        "super(x, a: a, b: b, flag: flag) + 1; end; end; "
        f"o = KS.new; s = 0; i = 0; while i < {n}; m = i % 4; x = i % 13; "
        "v = if m == 0; o.calc(x); else; if m == 1; o.calc(x, a: i % 9, flag: true); else; "
        "if m == 2; o.calc(x, b: i % 7, flag: false); else; o.calc(x, a: i % 5, b: i % 11, flag: true); end; end; end; "
        "s = s + v; i = i + 1; end", s)


def orm_prepend_alias_singleton(rng):
    """prepend + include + alias_method + super + singleton constants/super + late dynamic ivars."""
    n = rng.randint(90, 170)
    padd = rng.randint(1, 13)
    madd = rng.randint(2, 17)
    sconst = rng.randint(5, 29)
    sadd = rng.randint(3, 19)
    lmod = rng.randint(3, 7)
    s = 0
    for i in range(n):
        sc = (i % 23) + (i % 7) * 2 + padd + madd
        if i % 37 == 0:
            sc += sadd
        met = (i % 23) + (i % 7) + padd + madd
        v = sc + met
        if i % 29 == 0:
            v += sconst
        if i % lmod == 0:
            v += 2 + (i % 5)
        s += v
    return checked(
        f"module M1; def score(w: 1); super(w: w) + {padd}; end; end; "
        f"module M2; def mix(w: 1); @id + @sc * w + {madd}; end; end; "
        "class B; prepend M1; include M2; def initialize(id, sc); @id = id; @sc = sc; end; "
        "def score(w: 1); mix(w: w); end; alias_method(:metric, :score); "
        "def late(f, ord); if ord == 0; @la = 'ok'; @lb = f; else; @lb = f; @la = 'ok'; end; end; "
        "def lval; a = @la; b = @lb; (if a == nil; 0; else; a.bytesize; end) + (if b == nil; 0; else; b; end); end; end; "
        "class S1 < B; end; class S2 < B; end; "
        f"items = []; i = 0; while i < {n}; "
        "o = (if i % 2 == 0; S1; else; S2; end).new(i % 23, i % 7); "
        f"if i % {lmod} == 0; o.late(i % 5, i % 2); end; "
        f"if i % 29 == 0; def o.bonus; {sconst}; end; end; "
        f"if i % 37 == 0; def o.score(w: 1); super(w: w) + {sadd}; end; end; "
        "items.push(o); i = i + 1; end; "
        "s = 0; items.each { |o| v = o.score(w: 2) + o.metric(w: 1) + o.lval; "
        "if o.respond_to?(:bonus); v = v + o.bonus; end; s = s + v }", s)


def orm_redef_and_errors(rng):
    """Mid-run superclass redefinition, custom Sub.new, super with forwarded block, and keyword ArgumentError."""
    n1 = rng.randint(70, 105)
    n2 = rng.randint(25, 55)
    v1 = rng.randint(1, 17)
    v2 = rng.randint(18, 37)
    badd = rng.randint(2, 13)
    etag = rng.randint(3, 19)
    s = 0
    for i in range(n1):
        v = (i % 11) + v1 + 1
        if i % 8 == 0:
            v = ((i % 11) + v1 + badd) + 1
        s += v + (i % 7) * 5
    s += etag + (etag + 1)
    for i in range(n2):
        v = (i % 11) + v2 + 1
        if i % 8 == 0:
            v = ((i % 11) + v2 + badd) + 1
        s += v + (i % 7) * 5
    return checked(
        f"class P; def f(x, k: {v1}); r = x + k; if defined?(yield); yield(r); else; r; end; end; "
        "def req(x, must:); x + must; end; end; "
        f"class C < P; def f(x, k: {v1}); super(x, k: k) + 1; end; end; "
        "class Alt; def self.new(x); super(x * 5); end; def initialize(v); @v = v; end; def v; @v; end; end; "
        f"def step_loop(o, n); t = 0; i = 0; while i < n; "
        f"v = if i % 8 == 0; o.f(i % 11) {{ |r| r + {badd} }}; else; o.f(i % 11); end; "
        "t = t + v + Alt.new(i % 7).v; i = i + 1; end; t; end; "
        f"c = C.new; s = step_loop(c, {n1}); "
        f"s = s + (begin; c.req(1); rescue ArgumentError; {etag}; end); "
        f"s = s + (begin; c.f(1, nope: 2); rescue ArgumentError; {etag + 1}; end); "
        f"class P; def f(x, k: {v2}); r = x + k; if defined?(yield); yield(r); else; r; end; end; end; "
        f"class C < P; def f(x, k: {v2}); super(x, k: k) + 1; end; end; "
        f"s = s + step_loop(c, {n2})", s)


def generate(seed, suite="loops"):
    rng = Random(seed)
    seen = set()
    families = ((arithmetic, 4000), (products, 2000), (divisors, 2000), (nested, 2000))
    if suite == "calls":
        families = ((recursive_blocks, 2000), (callbacks, 1000), (enclosing_blocks, 2000),
                    (rollback, 1000), (readers, 1000), (dispatch, 2000), (fields, 1000))
    elif suite == "iterators":
        families = ((iter_times_range, 1000), (iter_array_each_map, 1000),
                    (iter_find_predicates, 1000), (iter_array_extensions, 1000),
                    (iter_alias_redef_gc, 1000))
    elif suite == "real":
        families = ((real_hash_string, 1000), (real_scalar_array, 1000),
                    (real_dynamic_oo, 1000), (real_control_fiber, 1000),
                    (real_generational, 1000))
    elif suite == "allocating":
        families = ((growing_ring, 1000), (changing_reader, 1000))
    elif suite == "decisions":
        families = ((class_decisions, 1000), (keyword_decisions, 1000))
    elif suite == "nested":
        families = ((nested_ast_poly, 500), (nested_tail_chain, 500),
                    (nested_hash_key_get, 400), (nested_poly_plus_nil, 300),
                    (nested_opt_ctor, 300))
    elif suite == "adaptive":
        families = ((adaptive_zero_trip_loop, 1000), (adaptive_aba_loop, 1000))
    elif suite == "leaves":
        families = ((leaf_to_s_loop, 500), (leaf_respond_and_singletons, 500),
                    (leaf_mixed_float_bits_alias, 500), (leaf_early_return_nested, 500))
    elif suite == "orm":
        families = ((orm_poly_new_super, 500), (orm_keywords_and_defaults, 500),
                    (orm_prepend_alias_singleton, 500), (orm_redef_and_errors, 500))
    for family, count in families:
        while count:
            program = family(rng)
            if program not in seen:
                seen.add(program)
                yield program
                count -= 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=lambda value: int(value, 0), default=0x4444)
    parser.add_argument("--suite", choices=["loops", "calls", "iterators", "real", "allocating", "decisions", "nested", "adaptive", "leaves", "orm"],
                        default="loops")
    parser.add_argument("--out", type=Path, help="write a new corpus file instead of standard output")
    args = parser.parse_args()
    payload = "".join(line + "\n" for line in generate(args.seed, args.suite)).encode("ascii")
    if args.out:
        with args.out.open("xb") as output:
            output.write(payload)
    else:
        sys.stdout.buffer.write(payload)
    count = payload.count(b"\n")
    print(f"seed={args.seed} cases={count} sha256={sha256(payload).hexdigest()}", file=sys.stderr)


if __name__ == "__main__":
    main()
