"""Cross-check the exact integer forward pass linked into the VM."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile


def verify(build, vectors):
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp)/"check.c"
        source.write_text(r"""
#include <stdio.h>
#include <stdint.h>
#include <time.h>
extern unsigned rb_neural_predict(const uint8_t x[12]);
int main(void) {
    uint8_t x[12];
    unsigned q, expected, n=0;
    while (scanf("%u",&expected)==1) {
        for (int i=0;i<12;++i) {
            if (scanf("%u",&q)!=1 || q>127) return 2;
            x[i]=(uint8_t)q;
        }
        if (rb_neural_predict(x)!=expected) return 1;
        ++n;
    }
    if (n!=1026) return 3;
    clock_t start=clock();
    volatile unsigned sum=0;
    for (unsigned i=0;i<100000;++i) {
        x[0]=(uint8_t)(i&127u);
        sum+=rb_neural_predict(x);
    }
    printf("vectors=%u cpu_ns_per_forward=%.1f sum=%u\n",n,
        1e9*(clock()-start)/CLOCKS_PER_SEC/100000.,sum);
    return 0;
}
""")
        exe = Path(tmp)/"verify"
        subprocess.run(["cc","-O2",source,build/"librubycore.a","-lm","-pthread","-o",exe],
                       check=True)
        x,y = json.loads(vectors.read_text())
        data = "".join(" ".join(map(str,[a]+b))+"\n" for a,b in zip(y,x))
        subprocess.run([exe],input=data,text=True,check=True)


if __name__ == "__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("build",type=Path)
    parser.add_argument("vectors",type=Path)
    args=parser.parse_args()
    verify(args.build,args.vectors)
