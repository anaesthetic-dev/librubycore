"""Check resumed joint replay, fresh confirmations and neural routing."""
from pathlib import Path
import statistics
import sys
import tempfile

from lab import ADAPTIVE, ADMISSION, PREFIX, measure, records

rows = list(records(Path(sys.argv[1])))
assert [r["index"] for r in rows] == list(range(20))
pairs = 0
assert {r["lifetime"] for r in rows} == {"short","medium","long","reused"}
for row in rows:
    assert row["status"] == "ok", (row["index"],row["status"])
    n = len(row["nodes"])
    pairs += n == 2
    base = ",".join(["base"]*n)
    assert len(row["screen"]) == len(row["joint_ratios"]) == 3**n
    assert row["ratios"]["base"] == 1
    assert row["joint_ratios"][base] == 1
    samples = row["rounds"]
    assert len(samples) == 8
    for k, block in enumerate(samples):
        if k % 2:
            assert list(block) == list(reversed(samples[k-1]))
        for plan, sample in block.items():
            actions = plan.split(",")
            assert sample["nn_matched"] == (1 << (n-actions.count("base")))-1
            assert sample["vm_steps"] == row["idle"]["vm_steps"]
            assert sample["checksum"] == row["checksum"]
            assert not sample["nn_keep"] and not sample["nn_pause"]
            for action in ADMISSION[1:]:
                assert bool(sample["nn_"+action]) == (action in actions)
    proposal = ",".join(row["proposal"])
    assert row["discovery"][proposal] == min(row["discovery"].values())
    valid = True
    for field, half in (("discovery",samples[:4]),("joint_ratios",samples[4:])):
        for plan, ratio in row[field].items():
            assert ratio == statistics.median(r[plan]["cpu_ms"]/r[base]["cpu_ms"] for r in half)
        wins = sum(r[proposal]["cpu_ms"] < r[base]["cpu_ms"] for r in half)
        valid &= row[field][proposal] < .97 and wins >= 3
    assert ",".join(row["joint_winner"]) == (proposal if valid else base)
assert pairs > 0
if ADAPTIVE:
    def has(key, row):
        return any(sample[key] for sample in row["rounds"][0].values())
    assert any(has("nn_lean_emits", r) for r in rows)
    assert any(has("nn_wakes", r) for r in rows if r["lifetime"]=="reused")
    assert all(not has("nn_wakes", r) for r in rows if r["lifetime"]!="reused")
    assert all(len(r["fixed_samples"]) in (0,8) for r in rows)
if len(sys.argv) == 3:
    # The CI fixture opts into both feedback and admission for corpus tests.
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)/"sample.rb"
        for row in rows:
            path.write_text(row["source"])
            m, _ = measure(Path(sys.argv[2]),path,row["checksum"],row["count"],PREFIX+"model")
            assert m["vm_steps"] == row["idle"]["vm_steps"]
            assert sum(m["nn_"+a] for a in ADMISSION) > 0
            assert not m["nn_keep"] and not m["nn_pause"]
print(f"Validated {len(rows)} programs including {pairs} two-site graphs")
