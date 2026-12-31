"""CI for split decisions, C kernels, masked proposals and bounded repair."""
import json
from pathlib import Path
import sys
import tempfile

from lab import measure
from plan import DIGITS
from plan_live import trace, sensitivity
from plan_verify import verify
import split
import wide

build, fixture = map(Path, sys.argv[1:3])
model = json.loads((fixture/"split_models.json").read_text())
print("V6 combined ns", verify(build, fixture, True))
assert split.options([0]*64) == [0]
assert split.options([127]*64) == list(range(16))
assert split.robust([.03]*7+[-.05],7)
assert not split.robust([.03]*6+[-.05]*2,7)
assert not split.robust([.03]*4+[.005]*4,7)
tied = {k:[([[0]*n]*m,[0]*m) for n,m in zip(d,d[1:])] for k,d in split.SHAPE.items()}
assert split.predict(tied,[64]*64) == 0

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    path = root/"case.rb"
    for goal in (7,20):
        wide.collect(build,root,goal,fixture/"split_models.json",split.program,split.qualify)
    rows = [row for label in ("train","validation","test") for row in wide.records(root,20,label)]
    assert sorted(r["index"] for r in rows) == list(range(20))
    seen = 0
    for row in rows:
        width = len(row["x"])
        base = trace(build,path,row,"0"*width)
        assert base["path"] == row["path"]
        assert [s["x"] for s in base["sites"]] == row["x"]
        assert row["costs"]["0"*width] == [0.]*4
        assert all(DIGITS.index(a) in split.options(x) for plan in row["costs"]
                   for a,x in zip(plan,row["x"],strict=True))
        if "confirmed" in row:
            c = row["confirmed"]
            assert row["split"]=="train" and split.robust(c["gains"],7)
            assert [j for j,a in enumerate(c["before"]) if a!=c["after"][j]] == [c["site"]]
        chosen = trace(build,path,row,"model",model)
        for s in chosen["sites"]:
            assert s["action"] == split.predict(model,s["x"])
            if s["action"]==16:
                assert not any(s["x"][48:]+s["optimizer"])
            alt = next((a for a in s["legal"] if a!=s["action"]),None)
            if alt is not None:
                sensitivity(s,model,alt)
        full = trace(build,path,row,"all")
        for s in full["sites"]:
            assert s["action"] == split.mask(s["x"])
            seen |= s["action"]
        m, log = measure(build,path,row["checksum"],row["count"],"v6-model")
        assert not log and m["vm_steps"]==row["steps"] and m["nn_visits"]==len(chosen["sites"])
        assert m["nn_reviews"]==len(chosen["reviews"]) and m["nn_revisions"]==chosen["revisions"]
        static = trace(build,path,row,"static",model)
        assert not static["reviews"] and not static["revisions"]
    assert seen == 15
    # On a fresh visit an unavailable transformation is clipped, never labelled.
    nested = split.program(9)
    wide.trace(build,path,nested,"v6-")
    assert any(x[13] > 32 and 0 < x[8] <= 80 for x in nested["x"])
    m = wide.timed(build,path,nested,"v6-"+"f"*len(nested["x"]))
    assert m["nn_clipped"] and not wide.matches(m,nested,"f"*len(nested["x"]))
    # A shape/type transition forces three consecutive failed guards. One
    # rebuild at the next backedge must suffice even when the loop runs on.
    phases = split.program(154)
    wide.trace(build,path,phases,"v6-")
    info = trace(build,path,phases,"all")
    assert len(info["reviews"])==info["revisions"]==1, info["reviews"]
    assert info["reviews"][0]["exits"]==3
    print("V6 guarded recovery, resume and legality passed")
