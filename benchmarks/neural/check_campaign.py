"""Check a resumed two-site pilot on a real neural build."""
import sys
from pathlib import Path

from lab import records

rows = list(records(Path(sys.argv[1])))
assert [r["index"] for r in rows] == list(range(20))
pairs = 0
for row in rows:
    assert row["status"] == "ok", (row["index"],row["status"])
    n = len(row["nodes"])
    pairs += n == 2
    assert len(row["screen"]) == 3**n
    expected = 6 if row["split"] == "train" and n == 2 else 3**n
    assert len(row["joint_ratios"]) == expected
    assert row["ratios"]["base"] == 1
    assert row["joint_ratios"][",".join(["base"]*n)] == 1
    for k, samples in enumerate(row["rounds"]):
        if k % 2:
            assert list(samples) == list(reversed(row["rounds"][k-1]))
        for plan, sample in samples.items():
            actions = plan.split(",")
            assert sample["nn_matched"] == (1 << (n-actions.count("base")))-1
            assert sample["vm_steps"] == row["idle"]["vm_steps"]
            assert sample["checksum"] == row["checksum"]
            for action in ("keep","pause"):
                assert bool(sample["nn_"+action]) == (action in actions)
assert pairs > 0
print(f"Validated {len(rows)} programs including {pairs} two-site graphs")
