#!/usr/bin/env python3
"""Generate distinct single-line Ruby loop cases for jit-native-test --corpus."""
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


def generate(seed):
    rng = Random(seed)
    seen = set()
    for family, count in ((arithmetic, 4000), (products, 2000), (divisors, 2000), (nested, 2000)):
        while count:
            program = family(rng)
            if program not in seen:
                seen.add(program)
                yield program
                count -= 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=lambda value: int(value, 0), default=0x4444)
    parser.add_argument("--out", type=Path, help="write a new corpus file instead of standard output")
    args = parser.parse_args()
    payload = "".join(line + "\n" for line in generate(args.seed)).encode("ascii")
    if args.out:
        with args.out.open("xb") as output:
            output.write(payload)
    else:
        sys.stdout.buffer.write(payload)
    count = payload.count(b"\n")
    print(f"seed={args.seed} cases={count} sha256={sha256(payload).hexdigest()}", file=sys.stderr)


if __name__ == "__main__":
    main()
