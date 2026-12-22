# Benchmark contract

This is tooling; it does not change the runtime, preload, C ABI, or Windows
experiments. The primary corpus is **numeric_while, numeric, calls, records**.
It covers a small piece of the language, not CRuby compatibility. Track
language semantics, standard library/gem coverage, and C API and binary ABI
compatibility separately. Similarly, benchmarks against LuaJIT with JIT off
do not predict performance against its native compilation mode.

## Shared inputs and portable smoke test

[workloads.json](workloads.json) is the input contract: filenames, checksums,
one line prefix for the warm body's start, and the default order. Ruby and Lua
files are fingerprinted separately. The Windows comparison scripts use the
same manifest without depending on Python. Their argument names, default
workloads, native clocks, timing formats and multi-arm orders are unchanged.

The additional [leaves workload](leaves.rb) measures short numeric, collection
and string operations in one loop. The steady driver starts at `checksum = 0`.
The expected result is 9,701,606. Use `--workloads leaves` to run it separately.
It has no paired Lua source and stays outside the primary corpus.

On Linux (examples use installed CMake and Ninja):

```sh
cmake --preset tools
cmake --build --preset tools --target ruby-core ruby-steady
python3 -B benchmarks/test_benchmark_contract.py
python3 -B benchmarks/benchmark_contract.py \
  --cli build/tools/ruby-core --steady build/tools/ruby-steady
```

On Windows, with the same tools preset and Python 3.9+ for the portable checks:

```powershell
cmake --preset tools
cmake --build --preset tools --target ruby-core ruby-steady
python -B benchmarks/test_benchmark_contract.py
python -B benchmarks/benchmark_contract.py --cli build/tools/ruby-core.exe --steady build/tools/ruby-steady.exe
.\benchmarks\compare-cli.ps1 -Baseline build/tools/ruby-core.exe -Candidate build/tools/ruby-core.exe -Workload numeric_while
.\benchmarks\compare-steady.ps1 -Baseline build/tools/ruby-steady.exe -Candidate build/tools/ruby-steady.exe -Workload numeric_while -Pairs 4
```

The portable check invokes each actual CLI and uninstrumented warmed driver.
It verifies the checksum, body marker, exit and stderr, a single complete
timing record and the two warmups. The optional --out writes a new JSON file
(schema 1); stdout is JSON by default. Shared metrics are in milliseconds or
integer counts. Windows then has thread_cycles, Linux has its resource
counters. An absent metric is not zero. Smoke durations are only diagnostic.
A different clock or missing optional metric is not grounds for comparing
values across systems. Do not run timing gates in shared CI.

The older reference drivers and Windows assembly probes remain independent.
There is no LuaJIT, CRuby, or mruby download and no peer timing result in this
check. When an external `mruby` executable is installed locally,
[steady-reference-mruby.rb](steady-reference-mruby.rb) and
[compare-mruby.py](compare-mruby.py) run an optional steady-state comparison
against `ruby-steady` using the same [workloads.json](workloads.json) manifest
and `reference-wall` record check:

```sh
python3 -B benchmarks/compare-mruby.py --steady build/tools/ruby-steady --out out/mruby-compare.json
```

## Linux: validate A/A before comparing versions

Keep using [linux-perf.py](linux-perf.py) for the Linux profiler and to inspect
historical runs. If that runner is local/untracked in your checkout, keep it:
the guarded entry point **calls that same runner**. It verifies that the
existing workload table and pair order still match the manifest; it does
not have a second sampler.

```sh
# Use permitted CPUs and a fresh output directory each time.
python3 -B benchmarks/verified_linux.py steady --tools build/tools \
  --workloads numeric_while --runner-cpu 0 --child-cpu 1 \
  --out out/verified-steady-aa

# Only after an accepted A/A for those exact inputs:
python3 -B benchmarks/verified_linux.py steady --tools build/tools \
  --workloads numeric_while --runner-cpu 0 --child-cpu 1 \
  --out out/verified-steady-ab --candidate build/experiment/ruby-steady \
  --baseline-summary out/verified-steady-aa/steady-summary.json
```

For full-process timing use cli and pass --cli build/tools/ruby-core (the
candidate must then also be a CLI). The summary, sample CSV, batches and
metadata retain the runner's formats. A sibling <mode>-identity.json binds
a particular summary to the workload order and bytes, original executable,
Linux boot/affinity/ASLR settings, and tool and contract bytes. Do not mix
an unguarded/historical summary, a different mode or a different checkout's
changed workloads with the new A/B. Run targeted A/A windows if another
workload is too noisy. Old files can still be read as historical evidence;
they are not certified by adding a missing identity file.

The runner uses AB/BA/BA/AB twice for eight pairs. Each warm arm must hit at
least 1.5 seconds of CPU in the batch; excessive wall/CPU ratios are flagged.
The verifier accepts only the runner's baseline status, with eight valid
pairs and a reproducible paired CPU median within ±1%. The check is same-host
and same-policy, not an isolation guarantee. Record compiler/version and
effective build flags independently for both binaries. Repeat a candidate
gain in a separate clean window; do not interpret a same-binary A/B as an
optimization, a noisy A/A as an accepted baseline, or a single workload as
overall performance.
