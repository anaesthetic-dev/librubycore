"""Check every INT32 logit in both kernels, including masked and tied actions."""
import json
from pathlib import Path
import random
import subprocess
import tempfile

from plan import logits, options


def verify(build, folder, v6=False, *, v7=False, v8=False, v9=False):
    if v9:
        import group
        layers = json.loads((folder/"group_models.json").read_text())["group"]
    elif v8:
        import fused
        model = json.loads((folder/"fused_models.json").read_text())
    elif v7:
        from residual import override
        layers = json.loads((folder/"residual_models.json").read_text())["res"]
    elif v6:
        import split
        layers = json.loads((folder/"split_models.json").read_text())
    else:
        layers = json.loads((folder/"plan_models.json").read_text())["plan"]
    rng = random.Random(5005)
    width = 64 if v6 or v7 or v8 else 48
    rows = [[0]*width,[127]*width] + [[rng.randrange(128) for _ in range(width)] for _ in range(1024)]
    text = []
    for i,x in enumerate(rows):
        if v9:
            x[1] = 64*(i%2)
            choice,scores = group.predict(layers,x)
            out = [choice,*scores]
        elif v8:
            scores = fused.scores(model,x)
            out = [max(fused.options(x),key=scores.__getitem__),*scores,fused.route(model["tree"],x)]
        elif v7:
            horizon = i % 514
            x[52] = 64 if i%3 else 0
            scores = logits(layers,x)
            out = [int(override(scores,horizon,x[52]))]+scores
        elif v6:
            x[48:52] = [64 if i & (1<<k) else 0 for k in range(4)]
            gate = logits(layers["gate"],x[:48])
            opt = logits(layers["opt"],x)
            wait = int(0 < x[8] <= 80 and gate[1] > gate[0])
            choice = max((a for a in split.options(x) if a<16),key=opt.__getitem__)
            out = [choice + 16*wait] + gate + opt
        else:
            scores = logits(layers, x)
            out = [max(options(x), key=scores.__getitem__)] + scores
        text.append(" ".join(map(str, x+out)))
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp)/"verify"
        src = Path(tmp)/"verify.c"
        src.write_text(r"""
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#ifdef V9
enum { INPUT = 48, OUTPUT = 4 };
extern unsigned rb_neural_group(const uint8_t *, int32_t *, unsigned);
static unsigned infer(const uint8_t *x, int32_t *s, unsigned scalar, unsigned i) {
    (void)i;
    return rb_neural_group(x,s,scalar);
}
#elif defined(V8)
enum { INPUT = 64, OUTPUT = 17 };
extern unsigned rb_neural_fused(const uint8_t *, int32_t *, unsigned);
extern unsigned rb_neural_route(const uint8_t *);
static unsigned infer(const uint8_t *x, int32_t *s, unsigned scalar, unsigned i) {
    (void)i;
    return rb_neural_fused(x,s,scalar);
}
#elif defined(V7)
enum { INPUT = 64, OUTPUT = 3 };
extern unsigned rb_neural_residual(const uint8_t *,int32_t *,unsigned,unsigned);
extern unsigned rb_neural_override(const int32_t *,unsigned,unsigned);
static unsigned infer(const uint8_t *x, int32_t *s, unsigned scalar, unsigned i) {
    return rb_neural_residual(x,s,i%514,scalar);
}
#elif defined(V6)
enum { INPUT = 64, OUTPUT = 18 };
extern unsigned rb_neural_gate(const uint8_t *, int32_t *, unsigned);
extern unsigned rb_neural_opt(const uint8_t *, int32_t *, unsigned);
static unsigned infer(const uint8_t *x, int32_t *s, unsigned scalar, unsigned i) {
    (void)i;
    unsigned wait = rb_neural_gate(x,s,scalar);
    return wait*16+rb_neural_opt(x,s+2,scalar);
}
#else
enum { INPUT = 48, OUTPUT = 17 };
extern unsigned rb_neural_plan(const uint8_t *, int32_t *, unsigned);
static unsigned infer(const uint8_t *x, int32_t *s, unsigned scalar, unsigned i) {
    (void)i;
    return rb_neural_plan(x,s,scalar);
}
#endif
int main(void) {
#ifdef V7
    /* Exactly 1 us is not enough. The relative threshold is inclusive.
     * A missing or excessive horizon must always preserve the anchor. */
    int32_t a[3]={0,1000,984}, b[3]={0,-1001,-984};
    if (rb_neural_override(a,128,1) || !rb_neural_override(b,128,0)) return 3;
    ++a[1];
    if (!rb_neural_override(a,128,1) || rb_neural_override(a,128,0) ||
        rb_neural_override(a,0,1) || rb_neural_override(a,513,1)) return 3;
    --a[2];
    if (rb_neural_override(a,128,1)) return 3;
#endif
    uint8_t x[1026][INPUT];
    int32_t scores[OUTPUT];
    for (unsigned i=0;i<1026;++i) {
        int action, v, expect[OUTPUT];
        for (unsigned j=0;j<INPUT;++j) {
            if (scanf("%d",&v)!=1 || v<0 || v>127) return 2;
            x[i][j]=(uint8_t)v;
        }
        if (scanf("%d",&action)!=1) return 2;
        for (unsigned j=0;j<OUTPUT;++j) if (scanf("%d",&expect[j])!=1) return 2;
#ifdef V8
        if (scanf("%d",&v)!=1 || rb_neural_route(x[i])!=(unsigned)v) return 4;
#endif
        for (unsigned scalar=0;scalar<=1;++scalar) {
            if (infer(x[i],scores,scalar,i)!=(unsigned)action) return 1;
            for (unsigned j=0;j<OUTPUT;++j) if (scores[j]!=expect[j]) return 1;
        }
    }
    for (unsigned scalar=0;scalar<=1;++scalar) {
        volatile unsigned sum=0;
        clock_t t=clock();
        for (unsigned i=0;i<20000;++i) sum+=infer(x[i%1026],scores,scalar,i);
        printf("%.1f\n",1e9*(clock()-t)/CLOCKS_PER_SEC/20000.);
    }
    return 0;
}
""")
        defines = ["-DV9"] if v9 else ["-DV8"] if v8 else ["-DV7"] if v7 else ["-DV6"] if v6 else []
        subprocess.run(["cc", "-O2", *defines, src, build/"librubycore.a", "-lm", "-pthread", "-o", exe], check=True)
        t = subprocess.run([exe], input="\n".join(text), text=True, capture_output=True, check=True)
    return dict(zip(("auto", "scalar"), map(float, t.stdout.split()), strict=True))
