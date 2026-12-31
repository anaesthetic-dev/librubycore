"""CI checks on the live runtime, the replay order and a resumed collection."""
from pathlib import Path
import sys
import tempfile

from wide import ACTIONS, FEATURES, LIVES, collect, predict, records, timed
from wide_live import compare
from wide_ablate import MODES
from wide_oracle import compare as oracle

# Cut 14,000 had a 151/151 tie between facts and soon. Masked actions
# must be ignored even when their score is higher than both.
x=[0]*FEATURES
layers=[([[0]*FEATURES],[0]),([[0]],[0]),([[0]]*6,[92,-1201,120,151,152,151])]
assert predict(layers,x)==5
x[37]=8
assert predict(layers,x)==3
x[11]=48
x[3]=16
assert predict(layers,x)==4
layers[-1][1][4]=151
assert predict(layers,x)==4

build=Path(sys.argv[1])
with tempfile.TemporaryDirectory() as tmp:
    root=Path(tmp)
    for end in (7,20):
        collect(build,root,end,None)
    rows=sorted((r for label in ("train","validation","test") for r in records(root,20,label)),
                key=lambda r:r["index"])
    assert [r["index"] for r in rows]==list(range(20))
    assert set(r["lifetime"] for r in rows)==set(LIVES)
    assert any(len(r["x"])>2 and r["edges"] for r in rows)
    seen=set()
    for r in rows:
        assert all(len(x)==FEATURES and max(x)<=127 for x in r["x"])
        assert r["costs"]["0"*len(r["x"])]==[0.]*4
        assert all(len(samples)==4 for samples in r["costs"].values())
        scored=oracle(r)
        assert scored and scored["optimistic"]<=scored["rule"]
        path=root/"test.rb"
        result=compare(build,r,path)
        assert all(sum(h)>0 for h in result["counts"].values())
        if r["index"]<4:
            compare(build,r,path,MODES,rounds=2)
        for plan in r["costs"]:
            seen.update(plan)
        for a,name in enumerate(ACTIONS):
            plan=str(a)*len(r["x"])
            m=timed(build,path,r,"wide-"+plan)
            assert m["nn_"+name]==min(len(plan),m["nn_visits"]) or a==0
            assert sum(m["nn_"+key] for key in ACTIONS)==m["nn_visits"]
    assert seen==set("012345")
    print("Validated 20 programs and all six compiler decisions")
