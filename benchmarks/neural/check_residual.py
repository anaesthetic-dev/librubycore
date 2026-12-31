"""Check V7 anchor fidelity, suspend/resume, admissibility and integer parity."""
from collections import Counter
import json
from pathlib import Path
import sys
import tempfile

from lab import measure
from plan import logits, options
from plan_live import trace as v5_trace
from plan_verify import verify
from residual import flip, override, program, qualify
from residual_live import trace
from wide import collect, records, timed

build, fixture = map(Path,sys.argv[1:3])
student = json.loads((fixture/"residual_models.json").read_text())["res"]
anchor = json.loads((fixture/"plan_models.json").read_text())["plan"]
print("V7 additional policy ns",verify(build,fixture,v7=True))
assert not override([0,1000,984],128,True)
assert not override([0,1001,983],128,True)
assert override([0,1001,984],128,True)
assert override([0,-1001,-984],128,False)
assert not override([0,-1001,-984],128,True)
assert not override([0,1001,984],513,True)

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for end in (7,40):
        collect(build,root,end,fixture/"residual_models.json",program,qualify)
    rows = [r for split in ("train","validation","test") for r in records(root,40,split)]
    assert sorted(r["index"] for r in rows)==list(range(40))
    have = Counter()
    path = root/"sample.rb"
    for r in rows:
        if r["split"]!="train":
            assert "repeat" not in r and "confirmed" not in r
        if r["split"]=="test":
            assert not r["trials"]
        for t in r["trials"]:
            assert r["horizon"][t["site"]] and len(t["pairs"])==4
            assert all(len(a)==4 for a in t["pairs"])
        orig = v5_trace(build,path,dict(r,x=[x[:48] for x in r["x"]]),"model",anchor)
        shadow = trace(build,path,r,student,"shadow")
        assert orig["path"]==shadow["path"]==r["path"]
        for a,b,x in zip(orig["sites"],shadow["sites"],r["x"],strict=True):
            assert a["x"]==b["x"][:48] and b["x"]==x
            assert (a["key"],a["action"])==(b["key"],b["action"])
            compile_mask = max((i for i in options(x) if i<16),key=logits(anchor,x[:48]).__getitem__)
            assert b["compile"]==compile_mask
            have["nested"] += int(x[58]>32 and b["h"]>0)
            have["unknown"] += int(b["h"]==0)
        chosen = trace(build,path,r,student)
        for site in chosen["sites"]:
            assert site["action"] in (16,site["compile"])
            if not site["h"]:
                assert site["action"]==site["anchor"] and site["scores"]==[0,0,0]
        baseline = timed(build,path,r,"v5-model")
        for mode in ("v7-shadow","v7-"+flip(len(r["x"]),-1)):
            ref = timed(build,path,r,mode)
            assert ref["nn_changes"]==0
            if mode=="v7-shadow":
                assert ref["nn_proposals"]==sum(override(s["scores"],s["h"],s["x"][52])
                                                 for s in shadow["sites"])
            for metric in ("nn_visits","nn_watch","nn_wakes","code_bytes","native","exits"):
                assert ref[metric]==baseline[metric],(r["index"],mode,metric)
        m,log = measure(build,path,r["checksum"],r["count"],"v7-model")
        assert not log and m["nn_changes"]==chosen["bits"].count("1") and m["vm_steps"]==r["steps"]
        for i,h in enumerate(r["horizon"]):
            m = timed(build,path,r,"v7-"+flip(len(r["x"]),i))
            assert m["nn_changes"]==int(bool(h)) and m["nn_clipped"]==int(not h)
            if h:
                have["compile" if r["anchor"][i]==16 else "wait"] += 1
    assert all(have[k] for k in ("compile","wait","unknown","nested")),have
    print("V7 anchor, decisions and deterministic recovery",have)
