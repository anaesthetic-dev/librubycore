"""End-to-end V9 gates, serial batches, nested ownership and resumption."""
import json
from pathlib import Path
import sys
import tempfile

from group import batch, GROUPS, groups, predict, prepare, program, qualify
from group_live import timed
from lab import measure
from plan_verify import verify
from wide import collect, records

build,fixture = map(Path,sys.argv[1:3])
model = json.loads((fixture/"group_models.json").read_text())["group"]
print("V9 inference ns",verify(build,fixture,v9=True))

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    path = root/"sample.rb"
    for goal in (7,20):
        collect(build,root,goal,fixture/"group_models.json",program,qualify)
    rows = [r for split in ("train","validation","test") for r in records(root,20,split)]
    assert sorted(r["index"] for r in rows)==list(range(20))
    seen = set()
    for r in rows:
        assert ("times" in r)==(r["split"]=="train")
        if r["split"]!="train":
            assert not ({"extra","confirmed"} & r.keys())
        path.write_text(r["source"])
        m,log = measure(build,path,r["checksum"],r["count"],"v9-log-model")
        g, = groups(log)
        assert g["x"]==r["x"] and predict(model,g["x"])==(g["choice"],g["scores"])
        assert m["vm_steps"]==r["steps"] and m[GROUPS[g["choice"]]]==1
        modes = [f"v9-{i}" for i in range(5)]
        for i,s in enumerate(batch(build,path,r,modes)):
            action = 0 if i==1 and not g["x"][1] else i
            assert s[GROUPS[action]]==1 and sum(s[k] for k in GROUPS)==1
            if action:
                seen.add(action)
        if r["split"]=="validation":
            timed(build,path,r)
    assert seen=={1,2,3,4}
    # The first method is reached both directly and through the second.
    # Changing depth under the same loop owner must not wake a delayed body.
    r = dict(count=1,index=0,source="""class Example
  def one(x)
    v=[x,x+1]; a=v[1]+v[0]; b=a*2; c=b+3; d=c*2; (a+b+c+d)%137
  end
  def two(x)
    v=[x,x+1]; a=one(v[0]); b=a+3; c=b*2; d=c+7; (a+b+c+d)%131
  end
end
# measure
obj=Example.new
i=0
t=0
while i<110
  t+=obj.one(i)+obj.two(i)
  i+=1
end
t
""")
    prepare(build,path,r)
    one,first = batch(build,path,r,["v9-1","v9-reuse-1"])
    assert one["nn_group1"]==1 and one["nn_members"]>=2 and one["nn_wakes"]==0,one
    assert not first["nn_changes"] and first["code_bytes"]==one["code_bytes"]
    r["count"]=3
    prepare(build,path,r)
    reuse,second = batch(build,path,r,["v9-1","v9-reuse-1"])
    assert reuse["nn_wakes"]>0 and reuse["native"]>0
    assert second["nn_changes"]==1 and second["nn_wakes"]>0,second
    r["count"]=1
    r["source"] = r["source"].replace("i<110","i<900")
    prepare(build,path,r)
    masked, = batch(build,path,r,["v9-1"])
    assert masked["nn_group0"]==1 and not masked["nn_members"]
    # A misleading distance must not permanently suppress compilation.
    r["source"] = r["source"].replace("i<900","i<110")
    r["source"] = r["source"].replace("i=0","i=0; j=0").replace("i+=1","j+=1; i=j/8")
    prepare(build,path,r)
    retry, = batch(build,path,r,["v9-reuse-1"])
    assert retry["nn_group1"]==1 and retry["native"]>0 and not retry["nn_changes"]
    print("V9 group schedules, wakeups, bounded retries and shadow checks passed")
