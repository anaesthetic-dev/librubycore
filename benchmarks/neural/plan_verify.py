"""Check every INT32 logit in both kernels, including masked and tied actions."""
import json
from pathlib import Path
import random
import subprocess
import tempfile

from plan import logits, options


def verify(build, folder):
    layers = json.loads((folder/"plan_models.json").read_text())["plan"]
    rng = random.Random(5005)
    rows = [[0]*48, [127]*48] + [[rng.randrange(128) for _ in range(48)] for _ in range(1024)]
    text = []
    for x in rows:
        scores = logits(layers, x)
        text.append(" ".join(map(str, x+[max(options(x), key=scores.__getitem__)]+scores)))
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp)/"verify"
        src = Path(tmp)/"verify.c"
        src.write_text(r"""
#include <stdint.h>
#include <stdio.h>
#include <time.h>
extern unsigned rb_neural_plan(const uint8_t *, int32_t *, unsigned);
int main(void) {
    uint8_t x[1026][48];
    int32_t scores[17];
    for (unsigned i=0;i<1026;++i) {
        int action, v, expect[17];
        for (unsigned j=0;j<48;++j) {
            if (scanf("%d",&v)!=1 || v<0 || v>127) return 2;
            x[i][j]=(uint8_t)v;
        }
        if (scanf("%d",&action)!=1) return 2;
        for (unsigned j=0;j<17;++j) if (scanf("%d",&expect[j])!=1) return 2;
        for (unsigned scalar=0;scalar<=1;++scalar) {
            if (rb_neural_plan(x[i],scores,scalar)!=(unsigned)action) return 1;
            for (unsigned j=0;j<17;++j) if (scores[j]!=expect[j]) return 1;
        }
    }
    for (unsigned scalar=0;scalar<=1;++scalar) {
        volatile unsigned sum=0;
        clock_t t=clock();
        for (unsigned i=0;i<20000;++i) sum+=rb_neural_plan(x[i%1026],scores,scalar);
        printf("%.1f\n",1e9*(clock()-t)/CLOCKS_PER_SEC/20000.);
    }
    return 0;
}
""")
        subprocess.run(["cc", "-O2", src, build/"librubycore.a", "-lm", "-pthread", "-o", exe], check=True)
        t = subprocess.run([exe], input="\n".join(text), text=True, capture_output=True, check=True)
    return dict(zip(("auto", "scalar"), map(float, t.stdout.split()), strict=True))
