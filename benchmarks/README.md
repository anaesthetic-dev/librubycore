# Running benchmarks

For a short overview, see [performance and footprint](../docs/BENCHMARKS.md).
The four shared workloads are `numeric_while`, `numeric`, `calls` and
`records`. They cover a limited set of operations. Record the engine,
JIT mode and measurement window with each result.

[Native loops](#native-loop-comparison-on-linux) ·
[Objects and iterators](#objects-and-iterators-on-linux) ·
[Optcarrot](#optcarrot-on-github-actions) ·
[GitHub Actions](#compare-speed-on-github-actions) ·
[Standard libraries](#standard-bulk-operations)

## LuaJIT with and without tracing on Linux

Use 64-bit Linux, Python 3 and a local LuaJIT 2.1 executable with FFI.
The driver reads the four primary pairs from `workloads.json` and invokes
each engine sequentially. Give it an unused output filename.

```sh
nice -n 10 cmake -S . -B build/phase3-tools -DCMAKE_BUILD_TYPE=Release -DRB_BUILD_TOOLS=ON
nice -n 10 cmake --build build/phase3-tools --target ruby-steady -j2
nice -n 10 python3 -B benchmarks/luajit-baseline.py --core build/phase3-tools/ruby-steady --out build/phase3-tools/luajit.json
```

Use `--baseline PATH` to include a second `ruby-steady` binary and
`--luajit PATH` to override the LuaJIT executable. The default is eight
rounds. The JSON retains executable and fixture fingerprints, each ordered
window and per-call medians for thread CPU and monotonic elapsed time.
Each process performs two checked warmups. The Lua driver uses the same
setup/body split in both modes. For `-jon` it changes only the fixture's mode
assertion in memory before wrapping the body. It checks the requested mode
before and after timing. A tracing-enabled run may still execute interpreted
code. Keep these short cross-engine comparisons separate from the verified
Linux A/A and A/B workflow below.

## JIT counter overhead on Linux

Build two Release trees with the same compiler and flags. This driver clears
native execution settings for every child. The counter and native loop drivers
require Python 3 and Linux `/proc/<pid>/smaps_rollup`.

```sh
nice -n 10 cmake -S . -B build/ref -DCMAKE_BUILD_TYPE=Release -DRB_BUILD_TOOLS=ON
nice -n 10 cmake -S . -B build/jit -DCMAKE_BUILD_TYPE=Release -DRB_BUILD_TOOLS=ON -DRB_ENABLE_JIT=ON
nice -n 10 cmake --build build/ref --target ruby-core ruby-steady -j2
nice -n 10 cmake --build build/jit --target ruby-core ruby-steady -j2
nice -n 10 python3 -B benchmarks/jit-profile.py --reference build/ref --candidate build/jit --out build/jit/counters.json
RB_JIT_PROFILE=1 nice -n 10 build/jit/ruby-core benchmarks/lua_compare/numeric_while.rb
```

Each of six rounds runs all three modes serially. Order rotates and reverses.
The driver checks the checksum, the number of VM instructions with idle and
active hooks, and that the table lost no events. Counts include both warmups.
The steady driver inserts a wrapper line before the body, so reported line
numbers inside that body can differ from direct CLI execution.
The table lists only surviving sites with at least 64 hits. Diagnostic output
goes to stderr after timing. `heap_peak` is the state's peak requested bytes.

Startup covers 32 fresh `ruby-core --stats` processes per build, including
launch and exit. Three separate runs per mode sample the sum of private
clean and dirty pages every 5 ms. The JSON retains each sampled peak.
A sample can miss a short-lived peak.
Keep the raw JSON outside version control and choose a new filename each run.

## Native loop comparison on Linux

Use Linux x86-64 and LuaJIT 2.1 with FFI. Include both emitters for a comparison.
The normal JIT build includes only the direct emitter. Use `--direct-only`
with that build.

```sh
nice -n 10 cmake -S . -B build/ref -DCMAKE_BUILD_TYPE=Release -DRB_BUILD_TOOLS=ON -DRB_ENABLE_JIT=OFF
nice -n 10 cmake -S . -B build/both -DCMAKE_BUILD_TYPE=Release -DRB_BUILD_TOOLS=ON -DRB_ENABLE_JIT=ON -DRB_JIT_TEMPLATES=ON
nice -n 10 cmake --build build/ref --target ruby-core ruby-steady -j2
nice -n 10 cmake --build build/both --target ruby-core ruby-steady -j2
nice -n 10 python3 -B benchmarks/jit-loop.py --reference build/ref --candidate build/both --scale-calls --out build/both/loops.json
```

Pass `--previous PATH` to include an earlier Release build's direct emitter in the same rotation and `--scale-calls` to also bracket first-call break-even points on recursive `numeric` and `calls` (and `records`).

## Objects and iterators on Linux

Use [jit-objects.py](jit-objects.py) to compare object workloads (`--suite objects`, default: 15 cases covering `ivars`, constructors, field access, method dispatch, inheritance, `super`, 1–8-way polymorphism, GC turnover and object graph traversal) or iterator workloads (`--suite iterators`: `integer_times`, `range_each`, `array_each`, `array_map` and `enumerable_find`) separately from the four-workload primary mean.

```sh
nice -n 10 python3 -B benchmarks/jit-objects.py --candidate build/both --previous build/phase45-tools --rounds 10 --out build/both/objects.json
nice -n 10 python3 -B benchmarks/jit-objects.py --suite iterators --candidate build/both --previous build/phase45-tools --rounds 10 --out build/both/iterators.json
```

Each round rotates and reverses idle, direct, optional previous direct, LuaJIT `-joff` and LuaJIT `-jon`. Every run checks the language-independent checksum, and candidate idle and direct runs must agree on the exact VM step count. A separate profile run captures native diagnostics outside timing.

The default 12 rounds rotate and reverse the order of the engines. Every run
checks the result. All Core modes must agree on the VM step count. The
reference binary has no hooks. The other Core runs use one candidate binary
with native execution off, direct or copy. The LuaJIT modes use the same
fixtures and clocks as the dual-mode comparison above. CPU and elapsed
windows exclude profiling, process startup, parsing and two checked warmups.

The driver also runs the first call of `numeric_while` in fresh processes at
several trip counts. Only the outer iteration limit changes. A plain CLI run
provides a checksum for each shorter case. Passing `--cold` to `ruby-steady`
skips both warmups, so this window includes any compilation triggered in the
first call. Use adjacent measurements to bracket the break-even point. The
optional reference build adds 32 startup pairs measured with `--stats`.

Three separate runs collect private resident memory per mode. Three further
runs per emitter collect native diagnostics with `RB_JIT_PROFILE=1`. The
diagnostics include the two warmups. The table and additional metadata,
published bytes, executable page commitment, stack scratch and shared template
inventory have separate fields. `compile_ns` is thread CPU for all compilation
attempts, including rejected loops. Keep the JSON file for raw measurements.

## Loop specialization and cache pressure

Use [jit-specialize.py](jit-specialize.py) with the same Release build. It
sets a 4,096-byte code limit and runs one engine at a time. The optional
`--previous` build supplies the Phase 4.4 direct emitter. Use
`--direct-only` when the candidate omits templates.

```sh
nice -n 10 python3 -B benchmarks/jit-specialize.py --candidate build/both \
  --previous build/phase44-tools --out build/both/specialization.json
```

The four [additional workloads](jit/) have independent checksums and stay
outside the primary LuaJIT comparison. Each call performs about 250,000 loop
iterations. The warmed window measures five calls after two checked warmups.
A second window times the first call in a fresh state, including any JIT
compilation and page replacement. Source compilation and setup happen before
both windows. The default 12 rounds rotate and reverse engine order. Three
separate profile runs per native mode and window check page commitment and
the expected compilation events.

| Workload | Behavior checked |
|---|---|
| `cold_arm` | An unvisited raise and one late change to the sum per call. A side exit resumes the new arm. |
| `phase_change` | Two long runs through different arms. The second version handles both. |
| `divisors` | Five divisors at one method site. A single replacement makes the loop reusable. |
| `one_page` | A 90-trip loop publishes first. A 250,000-trip loop must either share the packed 4 KiB arena page with zero evictions or displace it within the same page budget. |

The driver also runs the existing `numeric_while` workload. To isolate
the two optimizations, build otherwise identical candidates with
`-DCMAKE_C_FLAGS=-DRB_JIT_MERGE_GUARDS=0` and
`-DCMAKE_C_FLAGS=-DRB_JIT_REUSE_REGS=0`. Pass their build directories
as `--no-merge` and `--no-reuse`. The latter disables adjacent result
forwarding while retaining loop-carried registers. The profile fields
`guard_tests`, `combined`, `forwarded` and `skipped` count static decisions
across published bodies. `side_exits`, `mismatches`, `backoffs`, `ranked`,
`evicted` and `recompiled` count runtime events. `retired` includes pages
released for replacement, invalidation and collection. Use `committed`
for actual page bytes and `code_bytes` for resident instruction bytes.

### Reproduce the differential corpus

The optional [generator](jit-corpus.py) writes distinct single-line Ruby programs with a fixed seed.

| Suite | Cases | Coverage |
| --- | ---: | --- |
| `loops` (default) | 10,000 | Integer expressions, products after joins, changing divisors and nested branches |
| `calls` | 10,000 | Recursive blocks, callbacks, enclosing blocks, rollback, guarded readers, dispatch and fields |
| `iterators` | 5,000 | Times, ranges, array iteration, find predicates, Ruby Array extensions, aliasing, redefinition and GC in forwarded calls |
| `real` | 5,000 | Small Hash operations, cached String hashes, scalar replacement, aliases, singleton methods, Fibers and generational write barriers |
| `allocating` | 2,000 | Array growth across warmup, inlined field arithmetic, receiver class and shape changes, Float fallback and recovery |
| `decisions` | 2,000 | Reordered `case` arms, subclasses, changes to `===`, mixed Float arithmetic and keyword defaults with absent, false and nil values |
| `nested` | 2,000 | Polymorphic recursive AST evaluation, self-tail recursion (chains, subclasses, shapes, body-local reset, backtraces), Hash `key?`+`[]` reuse, polymorphic `+`/`== nil` overrides and optional-default constructors |
| `adaptive` | 2,000 | Short zero-trip loop prefixes ending in unquickened sends (`to_s`) and `A → B → A` phased loops switching between zero-trip and native backedge arms |
| `leaves` | 2,000 | Generic `SF_OP_LEAF` (`to_s`, `respond_to?`, `<<`/`>>`, `succ`, `<=>`, `empty?`, `frozen?`, `Float == nil`, `Fixnum + Float`), singleton overrides, adversarial `alias_method` contracts and early `OP_RETURN` in nested calls |
| `orm` | 2,000 | Four groups of 500 programs covering polymorphic constructors and `super`, keywords and defaults, prepends and singleton aliases, redefinition and errors |

The [C test driver](../tests/jit_native.c) runs each program in fresh states under the interpreter and every native backend included in the build. The ordinary CTest suite needs only C.

```sh
nice -n 10 cmake --build build/both --target jit-native-test -j2
for suite in loops calls iterators real allocating decisions nested adaptive leaves orm; do
  nice -n 10 python3 -B benchmarks/jit-corpus.py --suite "$suite" --seed 0x4747 --out "build/both/$suite.txt" || exit 1
  nice -n 10 build/both/jit-native-test --corpus < "build/both/$suite.txt" || exit 1
done
```

The generator rejects duplicate source lines and prints the SHA-256 digest. A saved line can be replayed by itself through the same driver. The driver compares the integer result, exact VM step count and invocation serial. It also checks version and page bounds. `native_cases` counts programs that completed at least one native backedge, call transaction, iterator batch or native method or block instruction. Some programs legitimately stay interpreted. This tests agreement with the C executor on these operations. It cannot detect a language bug shared by both executors.

### Check incremental collection in allocating regions

On Linux x86-64, build with `RB_ENABLE_JIT=ON`, `RB_BUILD_TOOLS=ON`, `RB_BUILD_TESTS=ON` and `RB_ENABLE_LTO=OFF` to include the test-only poll trace. Use a fresh JSON output path. Supply an installed CRuby 4.0.10 for the independent result check.

```sh
nice -n 10 cmake --build build/both --target jit-native-test ruby-core ruby-steady -j2
nice -n 10 ctest --test-dir build/both -R '^jit-native-test$' --output-on-failure -j2
nice -n 10 python3 -B benchmarks/jit-real.py --candidate build/both --cruby "$(command -v ruby)" --rounds 1 --out build/both/real-check.json
```

The default real suite runs six [Ruby programs](real/) sequentially. The Actions comparison adds `records` for a fixed group of seven. Select `--workloads model_hydrate model_hydrate_hard` for the ORM pair. The larger input uses 40 subclasses and 3,200 records and reports separately from the seven-workload mean.

For each timed sample the driver requires equal VM step counts in `idle` and `direct`, with at most the interpreter's collection count and GC work. The coverage estimate includes warmups. The separate one-call cold and ten-call warm checks in Actions compare checksums and VM steps and log GC counters.

### Compare CRuby engines on Linux

Point `--cruby` at the actual Ruby executable. Use a CRuby build with both engines available for this example. To measure only the interpreter, omit `--cruby-modes`.

```sh
nice -n 10 python3 -B benchmarks/jit-real.py --candidate build/direct --reference build/plain \
  --previous build/previous --cruby "$CRUBY" --cruby-modes interpreter yjit zjit \
  --workloads ast_eval middleware_stack model_hydrate json_tree event_fiber gc_churn records \
  --private-memory --rounds 10 --out build/direct/real-engines.json
```

Each CRuby process runs with gems disabled. The driver checks the actual active engines through `RubyVM` before timing. A missing requested JIT fails the comparison even when the executable accepts the flag. The JSON identifies the interpreter as `cruby` in timing rows, records each engine's `RUBY_DESCRIPTION` and checks hashes of the executable and mapped `libruby.so` files before and after the run. Warm runs use two warmups followed by two or three measured calls. Thread CPU and wall time exclude startup, source compilation and setup. Engine activation alone says nothing about how much Ruby code was compiled.

The optional `private_peak_kib` map samples each mode once in a separate process with profiling off. It sums private clean and dirty pages from `/proc/PID/smaps_rollup` roughly every 5 ms, including startup. These are sampled process peaks and can miss short spikes. The existing `rss_kib` field comes from the separate Core diagnostics run. Use the runtime counters for JIT cache accounting.

### Compare adaptive execution

Save the previous `ruby-steady` in a separate directory before rebuilding. Pass that directory to `--previous` to include its direct backend in the rotation. The shared `records` case is opt-in. The following two runs compare the first invocation and the warmed workload separately.

```sh
nice -n 10 python3 -B benchmarks/jit-real.py --candidate build/both --previous build/before --workloads records gc_churn --cold --rounds 8 --out build/both/first.json
nice -n 10 python3 -B benchmarks/jit-real.py --candidate build/both --previous build/before --workloads records gc_churn --rounds 8 --out build/both/warm.json
```

The cold window includes JIT compilation during the first invocation. Source parsing and Proc setup happen before timing in both modes. The JSON includes binary and input hashes, each timing round and separate diagnostic runs. Compare `body_side_exits` only across versions that distinguish `body_finishes` and `body_polls`. The `sf_resumes` counter records the first productive window after a pause. Use [the recovery criterion](../docs/history/PLAN.md#adaptive-jit-research-hypothesis) to assess timing.

## Optcarrot on GitHub Actions

The [Optcarrot workflow](../.github/workflows/optcarrot.yml) runs on pushes to
`phase-4`. Native CI and Phase 4 qualification still run on this branch.
The separate Phase 3 speed workflow skips it. The job checks out the pinned
[Optcarrot library](https://github.com/mame/optcarrot/tree/c215378a27b2dce8d8e5d98a3ed75e0354c5a840/lib)
and generates a small silent NROM cartridge in a temporary directory.
It requires neither SDL2 nor an external game. The job summary links source
diagnostics to the upstream revision. Download the `optcarrot` artifact for
raw timings, checksums, JIT counters and individual Core API checks.

The driver runs two experiments, alternating engine order over five rounds.

* **Full NES** runs the upstream `NES` in `--headless` mode for 60 frames.
  Wall time includes process launch, loading, reset, emulation, verification
  and disposal. The last 256 × 240 pixels and all CPU RAM give checksum
  `738376415`. Only engines that finish get a time. Cartridge contents,
  startup and timing differ from the upstream game benchmarks.
* **Isolated CPU** runs eight fixed clock budgets with no interrupts, input,
  PPU or APU. [The fixture builder](optcarrot/prepare.rb) imports the original
  `CPU#run`, dispatch table and methods used by the cartridge. It supplies
  a minimal bus, reset state and inert devices. The same generated Ruby runs
  on every engine. Upstream `CPU.new` independently checks the final registers,
  flags, clocks and 2 KiB of RAM (checksum `47235604`). Report thread CPU
  milliseconds after two warmups. Reset and checksum work are timed.
  The driver checks VM step parity and collects native coverage separately.

The full NES uses `ruby-std` in idle and direct modes. The isolated CPU
continues to use `ruby-core` for historical comparability. The workflow
requires all headless sources to compile and all nine Standard API probes
to succeed. It checks the full checksum independently for each mode before
timing and after every run. A crash, timeout, missing API or mismatch fails
the job. The Core-only API report is informational.

For an A/B run, pass `--baseline build/previous --baseline-std build/previous-std`
with matching Core and Standard Release builds. Actions builds revision
`44c605f` on the same runner and reverses engine order on alternate rounds.
The change is the median of the per-round candidate/baseline ratios minus one.
A win means a shorter elapsed time for the full NES or less thread CPU time
for the isolated CPU. The isolated CPU check requires equal VM steps in
idle and direct within each revision. The full NES checks pixels and RAM.

Actions uses `--phase-probe` for two separate diagnostics. The Standard
direct preflight records native VM steps, helper calls, exits and committed
pages under `nes_jit`. The percentage includes work delegated to helpers.
After timing, a second driver measures loading, construction and reset, all
60 frames, then checksum and disposal with the monotonic clock inside Ruby.
Each engine runs up to three times and must reproduce the full checksum.
The artifact stores these samples in `nes_phases_ms`. Their medians exclude
process startup and shutdown. Use `nes_wall_ms` for end-to-end comparisons.

On Linux x86-64, setting `RB_STEADY_SAMPLE_US=500` adds a separate Standard
idle run after all timings. It checks the same 60-frame checksum, resolves
instruction pointers with `addr2line` and stores the full symbol histogram
under `nes_profile` in the JSON artifact. Unresolved samples count toward
the total. Build the `ruby-std-sample` target with tooling enabled for this run.

The optional `--dispatch-probe` measures five temporary CPU variants after
the official timings. Each introduces the same opcode case and table read.
`splat` retains the packed send, `indexed` passes individual table elements,
`literal` passes known symbols to send, and `direct` calls the named handler.
`inner` also specializes the sends inside each handler with a copy per opcode.
The latter changes call-site locality as well as dispatch. Every variant
must match the CPU checksum. Compare variants within this diagnostic only.
They use knowledge of the fixture and cannot replace the general benchmark.

To reproduce on a Linux x86-64 runner with Git, Python 3.9+ and CRuby 4.1,
use an empty checkout destination and the same commands as Actions.

```sh
ref=$(python3 -B benchmarks/optcarrot.py --revision)
git clone --filter=blob:none --no-checkout https://github.com/mame/optcarrot.git build/optcarrot
git -C build/optcarrot sparse-checkout set lib
git -C build/optcarrot checkout --detach "$ref"
nice -n 10 cmake -S . -B build/nes -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DRB_ENABLE_JIT=ON -DRB_JIT_TEMPLATES=OFF -DRB_BUILD_TOOLS=ON
nice -n 10 cmake --build build/nes --target ruby-core rubyc ruby-steady -j2
nice -n 10 cmake -S . -B build/nes-std -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DRB_ENABLE_JIT=ON -DRB_JIT_TEMPLATES=OFF -DRB_GEM_PROFILE=standard -DRB_BUILD_TESTS=OFF -DRB_BUILD_TOOLS=ON
nice -n 10 cmake --build build/nes-std --target ruby-std ruby-std-sample -j2
nice -n 10 python3 -B benchmarks/optcarrot.py --source build/optcarrot \
  --build build/nes --std-build build/nes-std --require-full --phase-probe --out build/optcarrot.json
```

## Compare speed on GitHub Actions

Pushes to `phase-4` or `bench/**` run the [Phase 4 JIT workflow](../.github/workflows/jit-bench.yml). The same workflow accepts a manual candidate and baseline. The default baseline is `2bf7eac` (4.8.7). A full run uses five independent jobs.

1. Debian with GCC 14 measures Release stripped CLIs against 450,000 B for `plain` and 600,000 B for `direct` and `dual`.
2. Ubuntu 24.04 runs the active GC poll trace, Release LTO CTests, CRT boot checks and all 42,000 differential programs in both JIT builds.
3. The compiler matrix exercises 13 configurations with `-Wall -Wextra -Werror`, including strict C11 and call caches of 0, 1, 2, 4, 8 and 16 entries.
4. Standalone Clang UBSan runs the native JIT with the nested and ORM corpora. A separate job step combines ASan, UBSan and leak detection.
5. One Ubuntu runner builds the baseline, the candidate, the candidate with `RB_JIT_ORM_OPS=0` and the plain interpreter. It measures them sequentially, compares CRuby 4.1 in interpreter, YJIT and ZJIT modes, then compares LuaJIT 2.1 with tracing off and on. The artifact includes `orm-steps.log`, `orm-ab.json`, `orm-hard.json`, `real.json`, size reports, private memory samples, SIGPROF profiles and per-site JIT diagnostics.

For Phase 3 steady/CLI comparisons, open **Actions → Compare speed → Run workflow** after
[the workflow](../.github/workflows/benchmark.yml) reaches the default branch.
Select a revision containing the workflow and its benchmark scripts. That
revision supplies the same workloads and checksums to all builds. A push to
a branch such as `bench/phase-3` runs `steady` followed by `interpreters`
on the same host with the same candidate binary.
Ordinary pushes and pull requests keep the existing Native CI workflow.

Manual runs default to `9b858f1` (A) and the selected commit (B). The baseline
and candidate fields also accept branch names, tags and commit IDs available
in the repository. Leave candidate blank to use the selected commit.
Regular updates to an existing `bench/**` branch compare the previous remote
tip to the new tip. New branches and force pushes use `9b858f1` as A.
Both builds use GCC Release on one Ubuntu x86-64 runner. Measurements run
sequentially on one CPU.

| Mode | What it measures |
| --- | --- |
| `steady` (default) | Warm VM after two warmups. Both revisions need the Linux `ruby-steady` target. |
| `cli` | Entire process including startup, compilation and exit. Use this to compare with `main` at `44d9ccf`. |
| `steady-verified`, `cli-verified` | Run the [guarded protocol](#linux-validate-aa-before-comparing-versions) per workload. A rejected A/A skips A/B. A first passing A/B triggers a second window. |
| `mruby` | Candidate against [mruby 4.1.1](https://github.com/mruby/mruby/tree/350774d833c2f44dd3af5b128180e070443ee165) using warm elapsed time. This ignores the baseline input. |
| `interpreters` | Candidate, mruby 4.1.1 and CRuby 3.4.1 with JIT disabled. This ignores the baseline input. |

Choose `all` for the mode's supported workloads, `primary` for the four above,
or a space-separated list such as `numeric_while calls`. For a first look at
the block optimizations, run `steady` with `numeric calls`. Use
`steady-verified` for a targeted follow-up.

The job summary reports medians per invocation. Quick comparisons use four
pairs in AB, BA, BA, AB order. Negative paired changes favor B. A maximum
wall/CPU ratio above 1.15 suggests contention. The downloadable artifact keeps
the summary, raw samples, revision IDs, compiler commands and host details
for 14 days. Build failures, bad checksums and malformed measurements fail
the job. Timing differences and inconclusive windows are informational.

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
python3 -B benchmarks/compare-mruby.py --steady build/tools/ruby-steady --cruby ruby \
  --rounds 6 --target-ms 500 --out out/interpreters.json
```

The three-engine run uses each permutation once per six rounds. Each process
checks two warmups before timing the same Ruby body. Each engine calibrates
its own batch length. The table compares median elapsed milliseconds per
invocation, excluding startup, compilation and setup. A Core/reference ratio
above 1 means Ruby Core took longer. The artifact includes engine versions,
binary hashes, batch lengths, calibration and individual samples.
For contention checks, Core reports thread CPU time for the timed body.
The two references use process CPU and elapsed time including startup.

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

## Standard bulk operations

[Standard bulk comparison](../.github/workflows/gem-bulk.yml) builds `1b652dc` and the candidate in separate checkouts on one runner. Both builds need `-DRB_GEM_PROFILE=standard -DRB_ENABLE_JIT=ON -DRB_BUILD_TOOLS=ON`, Release, and the `ruby-steady` and `ruby-steady-profile` targets.

```sh
nice -n 10 python3 -B benchmarks/gem-bulk.py build/baseline/build/bulk build/bulk --out gem-bulk.json
```

The JSON contains five paired CPU totals per case and separate allocation and heap observations. In each pair the baseline comes first in the saved arrays even when it ran second. See [measurements and limitations](../docs/history/BENCHMARKS.md#standard-bulk-operations).
