"""V5. Collect bounded, paired interventions on connected safepoint regions."""
import argparse
import os
from pathlib import Path
import random

import wide
from wide_export import export

DIGITS = "0123456789abcdefw"
SHAPE = {"plan": (48, 64, 32, len(DIGITS))}
BITS = ((1, "inline"), (2, "types"), (4, "escape"), (8, "registers"))


def program(index):
    """Keep unmodified controls and mix opportunities with deliberate near misses."""
    row = wide.program(index)
    rng = random.Random(5005 + index)
    src = row["source"]
    variants = []
    if rng.randrange(3):
        expr = rng.choice(("@cut+x", "x+@cut", "@cut-x", "(@cut+x)*2"))
        src = src.replace("def bias\n    @cut", f"def bias(x)\n    {expr}")
        src = src.replace("t+=obj.bias", "t+=obj.bias(i)")
        variants.append("reader")
    extra = []
    if rng.randrange(2):
        access = rng.choice(("length", "length", "length", "index"))
        extra.append("t+=[i,t]" + (".length" if access == "length" else "[0]"))
        variants.append(access)
    if rng.randrange(2):
        for i in range(rng.randint(1, 4)):
            header = f"def step{i}(x,b)\n"
            src = src.replace(header, header + "    copy=x; b=(copy+b+x)%113\n")
        variants.append("alias")
    if extra:
        src = src.replace("  t=(t+obj.step0", "".join("  "+op+"\n" for op in extra) +
                          "  t=(t+obj.step0")
    return dict(row, source=src, variants=variants)


def options(x):
    # The runtime still checks each proof on the actual IR and hot caches.
    bits = 10 | int(bool(x[11] and x[3])) | (4 if x[37] else 0)
    return [a for a in range(16) if a & bits == a] + ([16] if 0 < x[8] <= 80 else [])


def logits(layers, x):
    for i, (w, b) in enumerate(layers):
        x = [bias + sum(a*t for a, t in zip(v, x)) for v, bias in zip(w, b)]
        if i < 2:
            x = [min(127, max(0, (a+128)//256)) for a in x]
    return x


def predict(layers, x):
    return max(options(x), key=logits(layers, x).__getitem__)


def plans(row, previous):
    rng = random.Random(5043 + row["index"])
    vectors = row["x"]
    legal = [options(x) for x in vectors]
    base = "0"*len(vectors)
    rule = "".join("w" if 16 in choices else "0" for choices in legal)
    choices = dict.fromkeys((base, rule))
    for mask in (1, 2, 4, 8, 15, 14, 13, 11, 7):
        choices["".join(DIGITS[mask & max(a for a in opts if a < 16)] for opts in legal)] = None
    start = rule
    if previous:
        start = "".join(DIGITS[predict(previous["plan"], x)] for x in vectors)
        choices[start] = None
    # Independent mutations plus paired caller/callee changes around a frozen
    # incumbent. Never use validation results to seed the next search.
    for k in range(7):
        plan = list(start if k < 4 else rng.choice(list(choices)))
        if k%2 and row["edges"]:
            sites = rng.choice(row["edges"])
        else:
            sites = [rng.randrange(len(plan))]
        for j in sites:
            plan[j] = rng.choice([DIGITS[a] for a in legal[j] if DIGITS[a] != plan[j]])
        choices["".join(plan)] = None
    return list(choices)


def qualify(build, path, row, previous):
    wide.qualify(build, path, row, previous, prefix="v5-", propose=plans)


def fixture(folder):
    rng = random.Random(5005)
    dims = SHAPE["plan"]
    layers = [([[rng.randint(-127, 127) for _ in range(n)] for _ in range(m)],
               [rng.randint(-4096, 4096) for _ in range(m)]) for n, m in zip(dims, dims[1:])]
    export(folder, folder/"wide.h", {"plan": layers}, SHAPE, "RB_NN_V5", "plan")


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build", type=Path)
    cli.add_argument("root", type=Path, nargs="?")
    cli.add_argument("goal", type=int, nargs="?")
    cli.add_argument("--previous", type=Path)
    args = cli.parse_args()
    if not args.root:
        fixture(args.build)
    else:
        os.sched_setaffinity(0, {min(os.sched_getaffinity(0))})
        wide.collect(args.build, args.root, args.goal, args.previous, program, qualify)
