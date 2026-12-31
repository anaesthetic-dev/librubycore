"""V8 live parity and forced consultation, without training dependencies in CI."""
from collections import Counter
import json
from pathlib import Path
import sys
import tempfile

from fused import CONSULT, LEAF, features, options, qualify, route, scores
from fused_live import trace
from lab import measure
from plan import logits, program
from plan_verify import verify
from wide import collect, records


build,fixture = map(Path,sys.argv[1:3])
model = json.loads((fixture/"fused_models.json").read_text())
plan = json.loads((fixture/"plan_models.json").read_text())["plan"]
print("V8 inference ns",verify(build,fixture,v8=True))
v = [0]*64
for action in (1,4,16,17,18):
    assert route([[LEAF,action,0,0]],v)==CONSULT
assert route([[0,0,0,0]],v)==CONSULT
v[55] = 80
assert route([[LEAF,16,0,0]],v)==16
v[55] = 81
assert route([[LEAF,16,0,0]],v)==CONSULT
assert features([0]*64,1)==features([0]*48+[127]*7+[0]*9,1)

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for end in (7,40):
        collect(build,root,end,fixture/"fused_models.json",program,qualify)
    rows = [r for split in ("train","validation","test") for r in records(root,40,split)]
    assert sorted(r["index"] for r in rows)==list(range(40))
    path = root/"sample.rb"
    counts = Counter()
    for row in rows:
        if row["split"]!="train":
            assert "repeat" not in row and "confirmed" not in row
        if row["split"]=="test":
            assert not row["trials"]
        routed = trace(build,path,row,model)
        shadow = trace(build,path,row,model,"shadow")
        full = trace(build,path,row,model,"full")
        assert routed["path"]==shadow["path"]
        for a,b in zip(routed["sites"],shadow["sites"],strict=True):
            assert b["consulted"] and a["action"]==b["action"] and a["x"]==b["x"]
            assert a["direct"]!=bool(a["consulted"])
            assert a["action"] in options(a["x"])
            counts["direct" if a["direct"] else "consult"] += 1
            counts["deferred"] += a["action"]==16
            counts["nested"] += a["x"][58]>32
        for a in full["sites"]:
            assert a["consulted"] and a["action"]==a["full"]
            assert scores(model,a["x"])[:16]==logits(plan,a["x"][:48])[:16]
        first = routed["sites"][0]
        assert first["x"]==features(row["x"][0],row["horizon"][0])
        for mode,info in (("model",routed),("full",full),("shadow",shadow)):
            m,log = measure(build,path,row["checksum"],row["count"],"v8-"+mode)
            assert not log and m["vm_steps"]==row["steps"]
            assert m["nn_infers"]==sum(s["consulted"] for s in info["sites"])
            assert m["nn_direct"]==sum(s["direct"] for s in info["sites"])
    assert all(counts[k] for k in ("direct","consult","deferred","nested")),counts
    # Baseline jit-native-test asserts one analysis retry. This synthetic
    # router defers the caller instead. Its next loop entry must wake it.
    path.write_text("""def later(x)
  if x>0; a=[x,x*2,x*3,x*4]; a[0]+a[1]+a[2]+a[3]; else; 0; end
end
def drive(x,n); i=0; t=0; while i<n; t=t+later(x); i=i+1; end; t; end
# measure
drive(0,450)
drive(1,1200)
""")
    control,_ = measure(build,path,12000,1,"idle")
    for mode in ("v8-model","v8-shadow"):
        m,_ = measure(build,path,12000,1,mode)
        assert m["vm_steps"]==control["vm_steps"] and m["native"]>0
        assert m["nn_watch"]==m["nn_wakes"]==1 and m["nn_direct"]==2
    print("V8 routes, legal actions, shadow parity and recovery",counts)
