"""CI exercises real V5 codegen, abstention, negative cases and debug fidelity."""
from collections import Counter
import json
from pathlib import Path
import sys
import tempfile

from lab import measure
from plan import DIGITS, options, predict, program, qualify
from plan_live import intervention, sensitivity, trace
from plan_verify import verify
import wide

build, fixture = map(Path, sys.argv[1:3])
model = json.loads((fixture/"plan_models.json").read_text())["plan"]
print("V5 ns/decision", verify(build, fixture))
assert options([0]*48) == [0, 2, 8, 10]
assert 16 not in options([127]*48)
assert predict([([[0]*48], [0]), ([[0]], [0]), ([[0]]*17, [0]*17)], [0]*48) == 0

stress = """class Sample
  def initialize
    @cut=3
  end
  def mutate
    @extra=1
  end
  def bias(x)
    @cut+x
  end
  def pair(x,b)
    copy=x
    b=copy+b+x
    [b,x].length + b
  end
end
# measure
s=Sample.new
t=0
i=0
while i<280
  t+=s.bias(i)
  t+=s.pair(i,3)
  t+=[i,t].length
  i+=1
end
t
"""
cases = [
    stress,
    stress.replace("t+=s.bias(i)", "t+=s.bias(i)\n  if i==170; s.mutate; end"),
    stress.replace("t+=s.bias(i)", "if i==170; eval('class Sample; def bias(x); x+7; end; end'); end\n  t+=s.bias(i)"),
    stress.replace("t+=[i,t].length", "a=[i,t]; b=a; b.push(3); t+=a.length"),
    stress.replace("t+=[i,t].length", "a=[i,t]; if i%2==0; a=[1]; end; t+=a.length"),
    stress.replace("i<280", "i<5200").replace("t+=s.pair(i,3)", "t+=s.pair(i,3)+i.to_s.bytesize"),
    stress.replace("t+=s.bias(i)", "x=i; if i==170; x=4611686018427387903; end; t+=s.bias(x)%17"),
]

with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    path = root/"case.rb"
    seen = Counter()
    for num, source in enumerate(cases):
        print("guard case", num)
        row = dict(source=source, count=1)
        wide.trace(build, path, row, "v5-")
        for c in DIGITS:
            wide.timed(build, path, row, "v5-"+c*32)
        if (fixture/"split.h").exists():
            for c in (*DIGITS,"all","model","static"):
                wide.timed(build,path,row,"v6-"+(c*32 if len(c)==1 else c))
        if (fixture/"residual.h").exists():
            for mode in ("v7-model","v7-shadow","v7-"+"1"*32):
                wide.timed(build,path,row,mode)
        info = trace(build, path, row, "all")
        if num in (3, 4):
            assert not any(op["kind"] == "virtual" for s in info["sites"] if s["x"][11]
                           for op in s["ops"])
    for goal in (7, 20):
        wide.collect(build, root, goal, None, program, qualify)
    rows = [r for label in ("train", "validation", "test") for r in wide.records(root, 20, label)]
    assert sorted(r["index"] for r in rows) == list(range(20))
    for r in rows:
        base = trace(build, path, r, "0"*len(r["x"]))
        full = trace(build, path, r, "all")
        chosen = trace(build, path, r, "model", model)
        assert base["path"] == r["path"]
        assert r["costs"]["0"*len(r["x"])] == [0.]*4
        assert any("w" in p for p in r["costs"]) or all(16 not in options(x) for x in r["x"])
        m, stderr = measure(build, path, r["checksum"], r["count"], "v5-model")
        assert "v5_" not in stderr and m["vm_steps"] == r["steps"]
        assert m["nn_visits"] == len(chosen["sites"])
        for site in full["sites"]:
            seen["reads"] += site.get("forwarded", 0)
            for op in site["ops"]:
                assert op["source"]
                seen[op["kind"]] += 1
                if op["kind"] == "inlined":
                    assert "obj.bias(i)" in op["source"]
                if op["kind"] == "virtual" and site["x"][11]:
                    seen["loop_array"] += 1
        site = chosen["sites"][0]
        alt = 2 if site["action"] == 0 else 0
        sensitivity(site, model, alt)
        if chosen["path"] == base["path"]:
            t = intervention(build, path, r, chosen, 0, alt, model, rounds=2)
            if t:
                seen["identical" if t.get("identical") else "paired"] += 1
    assert all(seen[key] for key in ("reads", "guard_removed", "loop_array", "inlined", "paired")), seen
    print("V5 diagnostics", seen)
