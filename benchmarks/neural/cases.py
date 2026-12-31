"""Deterministic programs. Family separation is fixed before any measurements."""
import random

# The generated code has no access to IO, eval, process controls or user data.
FAMILIES = {
    "array": "v=[x,b,x+1]; v[0]+v[1]+v.length",
    "hash": "h={:x=>x,:b=>b}; h[:x]+h[:b]",
    "field": "@a=x; @b=b; @a+@b+@a-@a",
    "text": "s='prefix'+x.to_s; s.bytesize+b",
    "nil": "y=x%3==0 ? nil : x; v=[y,b]; (v[0] || 5)+v[1]",
    "branch": "if x%2==0; @z=x+b; @z+1; else; [x,b].length+x; end",
    "helper": "v=[x,b]; part(v[0])+part(v[1])",
    "dynamic": "k=x%3==0 ? :a : :b; h={:a=>b,:b=>x}; h[k]+1",
    "nested": "part(part(x)+b)+part(x)",
    "phase": "if x<@cut; x+b+@cut; else; [x.to_s,b].length+b; end",
    "optional": "v=[x,b]; part(v[1])+v[0]+@cut",
    "late_exit": "z=(x+b)*3+@cut; z=(z+7)%317; z+x.to_s.bytesize",
    "rare": "if x%71==0; @a=(b+x).to_s.bytesize; else; @a=x+3; end; @a+b",
    "coercion": "v=x%3==0 ? x.to_s : x; Integer===v ? v+b : v.bytesize",
    "rotate": "v=[x,b,x+1]; v.push(v[0]); v.pop+v[1]",
    "call_tree": "q=part(x); q+part(q+x)+part(q+b)",
    "reader": "a=@cut+@a; b+=@b; @z=(a+b+x)%257; @z+a+b",
    "stages": "v=x<@cut ? [x,b] : [b,x]; v[0]+v[1]+part(v[0])",
    "mask": "v=[x,b]; ((v[0] & 255) << 1)+(v[1] & 127)",
    "mixed": "v={:n=>x.to_s}; v[:n].bytesize+part(b)",
}
NAMES = tuple(FAMILIES)


def lifetime(index):
    return ("short", "medium", "long", "reused")[(index // len(NAMES) + index % len(NAMES)) % 4]


def program(index, seed, family=None, *, admission=False):
    rng = random.Random((seed << 32) + index)
    name = family or NAMES[index % len(NAMES)]
    split = ("validation" if name in ("nested", "phase", "mask", "rotate") else
             "test" if name in ("mixed", "optional", "stages", "coercion") else "train")
    n = rng.randrange(900, 2200)
    if admission:
        # Balance cold lifetimes across families and reuse a subset eight times.
        length = lifetime(index)
        if length == "short":
            n = rng.randrange(81,125)
        elif length == "medium":
            n = rng.randrange(125,900)
        elif length == "reused":
            n = rng.randrange(81,2200)
    a, b = rng.randrange(2, 23), rng.randrange(1, 97)
    expr = FAMILIES[name]
    for _ in range(rng.randrange(1, 5)):
        expr = f"({expr})+{rng.randrange(1, 128)}"
    return split, name, f"""class Sample
  def initialize
    @cut={rng.randrange(80, n)}
    @a=1
    @b=2
    @z=0
  end
  def part(x)
    @z=x+{b}
    (@z*{a}+@cut)%{rng.randrange(70, 256)}
  end
  def visit(x,b)
    {expr}
  end
end
# measure
obj=Sample.new
i=0
t=0
while i<{n}
  t=(t+obj.visit(i,{b}))%1000003
  i+=1
end
t
"""
