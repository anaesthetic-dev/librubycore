"""Compare Standard bulk operations with the same inputs on one machine."""
import argparse
import json
import os
from pathlib import Path
import re
from statistics import median
import subprocess
from tempfile import TemporaryDirectory

CASES = {
    "copy": ("Array.new(a)", 4096, 7),
    "new": ("Array.new(4096, 7)", 4096, 7),
    "fill": ("a.fill(7)", 4096, 7),
    "plus": ("a + a", 8192, 7),
    "repeat": ("a * 3", 12288, 7),
    "slice": ("a.slice(512, 3072)", 3072, 7),
    "bytes": ("s.bytes", 4096, 65),
}


def run(build, source, checksum, iterations, tool="ruby-steady", profile=False):
    result = subprocess.run(
        [build / tool, source, "# timed", str(checksum), str(iterations)],
        env=dict(os.environ, RB_JIT="idle", RB_JIT_PROFILE=str(int(profile))),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=90,
    )
    if result.returncode:
        raise RuntimeError(f"{source.name} in {build}: {result.stdout}")
    return dict(re.findall(r"\b(\w+)=([0-9.]+)", result.stdout))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--out", type=Path, default=Path("gem-bulk.json"))
    args = parser.parse_args()
    builds = [args.baseline, args.candidate]
    iterations = 200
    data = {"iterations": iterations, "cases": {}}
    print("| Case | Baseline CPU ms | Candidate CPU ms | Paired speedup | Allocator events | Peak heap B |")
    print("|---|---:|---:|---:|---:|---:|")
    with TemporaryDirectory() as tmp:
        for name, (expression, size, value) in CASES.items():
            source = Path(tmp) / (name + ".rb")
            source.write_text("a = Array.new(4096, 7)\ns = 'A' * 4096\n# timed\n"
                              f"r = {expression}\nr.length + r[0] + r[{size - 1}]\n")
            params = (source, size + 2 * value, iterations)
            times = [[], []]
            for trial in range(5):
                for i in (trial % 2, 1 - trial % 2):
                    times[i].append(float(run(builds[i], *params)["cpu_ms"]))
            events = [int(run(b, *params, "ruby-steady-profile")["allocator_positive"]) for b in builds]
            peaks = [int(run(b, *params, profile=True)["heap_peak"]) for b in builds]
            speedup = median(a / b for a, b in zip(*times))
            data["cases"][name] = dict(cpu_ms=times, allocator_positive=events,
                                       heap_peak=peaks, paired_speedup=speedup)
            print(f"| {name} | {median(times[0]):.3f} | {median(times[1]):.3f} | "
                  f"{speedup:.2f}× | {events[0]} → {events[1]} | {peaks[0]} → {peaks[1]} |")
    args.out.write_text(json.dumps(data, indent=2) + "\n")


if __name__ == "__main__":
    main()
