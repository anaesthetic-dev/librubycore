"""Synthetic policy for CI. Checks the inference ABI without a trained checkpoint."""
import json
import random
import sys
from pathlib import Path

dst = Path(sys.argv[1])
dst.mkdir(parents=True, exist_ok=True)
rng = random.Random(43023)
params = {}
with (dst/"policy.h").open("w") as out:
    print("#define RB_NN_ADMISSION_MODEL 2 /* Test both entry points. */", file=out)
    for i, n, k in [(1,16,12),(2,3,16)]:
        for key, v, spec in [
            (f"nn_w{i}", [[rng.randint(-127,127) for _ in range(k)] for _ in range(n)],
             f"int8_t nn_w{i}[{n}][{k}]"),
            (f"nn_b{i}", [rng.randint(-900,900) for _ in range(n)], f"int32_t nn_b{i}[{n}]")]:
            params[key] = v
            values = json.dumps(v).replace("[","{").replace("]","}")
            print(f"static const {spec} = {values};", file=out)


def layer(i, x):
    return [sum(a*b for a,b in zip(row,x))+bias for row,bias in
            zip(params[f"nn_w{i}"], params[f"nn_b{i}"])]


def predict(x):
    h = [min(127,max(0,(v+32)//64)) for v in layer(1,x)]
    logits = layer(2,h)
    return logits.index(max(logits))


inputs = [[0]*12,[127]*12] + [[rng.randrange(128) for _ in range(12)] for _ in range(1024)]
(dst/"vectors.json").write_text(json.dumps([inputs,list(map(predict,inputs))]))
