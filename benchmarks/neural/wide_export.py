"""Export two QAT students alongside the frozen 316-byte reference."""
import argparse
import json
from pathlib import Path
import random
import subprocess
import tempfile

from lab import save
from wide import ACTIONS, FEATURES, predict

SHAPES = {"small":(FEATURES,64,32,len(ACTIONS)), "big":(FEATURES,128,64,len(ACTIONS))}


def export(root,legacy,models,shapes=SHAPES,macro="RB_NN_WIDE",name_out="wide", *, extra=(), shared=0):
    lines = [legacy.read_text(),f"#define {macro} 1"]
    sizes = {}
    for name,dims in shapes.items():
        layers = models[name]
        assert len(layers)==3
        sizes[name]=0
        for j,(n,m) in enumerate(zip(dims,dims[1:]),1):
            w,b=layers[j-1]
            assert len(w)==len(b)==m and all(len(v)==n for v in w)
            flat=[t for v in w for t in v]
            assert max(map(abs,flat))<=127 and max(map(abs,b))<=2**20
            if j<=shared:
                sizes[name]+=n*m+4*m
                continue
            lines.extend([f"static const int8_t {name}_w{j}[] = {{{','.join(map(str,flat))}}};",
                          f"static const int32_t {name}_b{j}[] = {{{','.join(map(str,b))}}};"])
            sizes[name]+=n*m+4*m
    lines.extend(extra)
    save(root/f"{name_out}_models.json" if name_out!="wide" else root/"models.json",models)
    tmp=root/f"{name_out}.tmp"
    tmp.write_text("\n".join(lines)+"\n")
    tmp.replace(root/f"{name_out}.h")
    return sizes


def verify(build,root):
    models=json.loads((root/"models.json").read_text())
    rng=random.Random(467)
    rows=[[0]*FEATURES,[127]*FEATURES]+[[rng.randrange(128) for _ in range(FEATURES)] for _ in range(1024)]
    data="".join(" ".join(map(str,[predict(models[k],x) for k in SHAPES]+x))+"\n" for x in rows)
    with tempfile.TemporaryDirectory() as tmp:
        exe=Path(tmp)/"verify"
        code=Path(tmp)/"verify.c"
        code.write_text(r"""
#include <stdint.h>
#include <stdio.h>
#include <time.h>
extern unsigned rb_neural_wide(const uint8_t *, unsigned);
int main(void) {
    uint8_t x[1026][48];
    for (unsigned i=0; i<1026; ++i) {
        unsigned a[2],v;
        if (scanf("%u%u",&a[0],&a[1])!=2) return 2;
        for (unsigned j=0; j<48; ++j) {
            if (scanf("%u",&v)!=1 || v>127) return 2;
            x[i][j]=(uint8_t)v;
        }
        for (unsigned k=0;k<2;++k)
            if (rb_neural_wide(x[i],k)!=a[k] || rb_neural_wide(x[i],k+2)!=a[k]) return 1;
    }
    for (unsigned k=0;k<4;++k) {
        volatile unsigned sum=0;
        clock_t start=clock();
        for (unsigned i=0;i<20000;++i) sum+=rb_neural_wide(x[i%1026],k);
        printf("%.1f\n",1e9*(clock()-start)/CLOCKS_PER_SEC/20000.);
    }
    return 0;
}
""")
        subprocess.run(["cc","-O2",code,build/"librubycore.a","-lm","-pthread","-o",exe],check=True)
        t=subprocess.run([exe],input=data,text=True,capture_output=True,check=True)
    return dict(zip((*SHAPES,"scalar_small","scalar_big"),map(float,t.stdout.split()),strict=True))


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("folder",type=Path)
    cli.add_argument("--build",type=Path)
    args=cli.parse_args()
    if args.build:
        print("1026 vectors per model",verify(args.build,args.folder))
    else:
        rng=random.Random(47)
        def layer(n,m):
            return ([[rng.randint(-127,127) for _ in range(n)] for _ in range(m)],
                    [rng.randint(-4096,4096) for _ in range(m)])
        print(export(args.folder,args.folder/"policy.h",
                     {k:[layer(n,m) for n,m in zip(d,d[1:])] for k,d in SHAPES.items()}))
