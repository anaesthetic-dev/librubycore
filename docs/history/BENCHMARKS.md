# Measurements and evidence boundaries

> Historical record. Commands, limits and results apply to the revisions discussed here.
> See the [current documentation](../README.md) for the supported build and runtime.

## Standard bulk operations

[Actions run 52753938460](https://github.com/anaesthetic-dev/librubycore/actions/runs/52753938460) compared Standard `1b652dc` and `4ba8b03` on one Ubuntu 24.04 x64 runner. Both Release builds included direct JIT support and ran with compilation disabled to isolate the gem and handle costs. [Reproduction and JSON format](../../benchmarks/README.md#standard-bulk-operations).

Each cell reports median thread CPU milliseconds for **200 calls** after two warmups. Five sequential pairs alternated execution order. Speedup is the median of the five baseline/candidate ratios. Each invocation checked the output length plus both endpoint values. Setup created an Array of 4,096 sevens and a 4,096-byte ASCII String outside the measured body.

| Expression | Baseline ms | Candidate ms | Paired speedup | Allocator events, both | Peak heap bytes, both |
|---|---:|---:|---:|---:|---:|
| `Array.new(a)` | 25.518 | 2.467 | 10.36× | 400 | 511,712 |
| `Array.new(4096, 7)` | 13.527 | 1.048 | 12.90× | 400 | 511,759 |
| `a.fill(7)` | 11.154 | 0.693 | 16.14× | 0 | 216,461 |
| `a + a` | 50.672 | 4.943 | 10.22× | 400 | 544,208 |
| `a * 3` | 76.992 | 4.535 | 16.99× | 400 | 609,642 |
| `a.slice(512, 3072)` | 19.397 | 1.914 | 10.17× | 400 | 511,753 |
| `s.bytes` | 33.620 | 0.991 | 33.75× | 400 | 511,697 |

Separate diagnostic runs recorded positive allocator events during the measured interval with `ruby-steady-profile` and the lifetime state heap peak with `RB_JIT_PROFILE=1` on `ruby-steady`. Both figures matched between revisions for every case. Allocator events include resizing and do not measure Ruby object count. The peak includes setup and excludes external process memory. These cases isolate large callback-free operations. They do not predict whole-application speedups or the cost of Ruby blocks.

### Profile budgets

Debian GCC 14 Release results from [the baseline](https://github.com/anaesthetic-dev/librubycore/actions/runs/52751137491/job/163268107469) and [the candidate](https://github.com/anaesthetic-dev/librubycore/actions/runs/52753938596/job/163277935883). Only Standard without JIT grew, by 4,096 bytes. Boot requests were unchanged. The CLI reports requested bytes, while the separate Windows boot test measures allocator-inclusive memory with limits of 192,000 bytes for Core and 256,000 bytes for Standard.

| Profile | Baseline stripped B | Candidate stripped B | CLI limit B | Boot requested B |
|---|---:|---:|---:|---:|
| Core plain | 445,320 | 445,320 | 450,000 | 97,931 |
| Core direct | 588,712 | 588,712 | 600,000 | 97,955 |
| Core dual | 588,712 | 588,712 | 600,000 | 97,955 |
| Standard plain | 642,216 | 646,312 | 1,000,000 | 175,428 |
| Standard direct | 789,736 | 789,736 | 1,250,000 | 175,452 |

## Linux x64 measurements

Build the Release CLI and the tools in separate directories. The Python runner
uses CPUs 0 and 1 by default. Use `--runner-cpu` and `--child-cpu` to choose
two available CPUs when affinity is restricted.

```sh
cmake --preset release -B build/linux-release
cmake --build build/linux-release --target ruby-core
cmake --preset tools -B build/linux-tools
cmake --build build/linux-tools --target ruby-steady ruby-steady-profile ruby-steady-sample
python3 benchmarks/linux-perf.py cli --tools build/linux-tools --cli build/linux-release/ruby-core --out out/linux-aa
python3 benchmarks/linux-perf.py steady --tools build/linux-tools --out out/linux-aa
python3 benchmarks/linux-perf.py profile --tools build/linux-tools --out out/linux-profile
```

The `cli` window includes launch, compilation, execution and exit. The
`steady` window measures repeated calls in a warmed VM. Both retain raw
samples and paired summaries, including contention flags. For A/B timing,
pass `--candidate` and the matching A/A `--baseline-summary` JSON in a new
output directory. Repeat an inconclusive or biased A/A window before using
it as a reference. Use `--workloads` to select individual workloads.

The `profile` run records deterministic event counts and takes two independent
SIGPROF samples of each workload. It uses GNU `readelf` and `addr2line` to
resolve sampled instruction pointers to source lines and inline frames.
Compare candidate timings with the uninstrumented drivers.

### Optcarrot compatibility and CPU baseline

#### Full NES startup and rendering

The [driver](../../benchmarks/README.md#optcarrot-on-github-actions) uses
the pinned Optcarrot library in headless mode and a generated NROM
cartridge. The full run includes process start, library loading,
construction, reset, 60 frames, verification, disposal and process exit.
Frames/s divides 60 by the median elapsed seconds for all of that work.
The isolated CPU fixture uses thread CPU time after two warmups.

Each comparison builds `44c605f` again on the candidate's runner. Engine
order reverses on alternate rounds. The tables report median times and
the median of the five paired time ratios minus one. Use the pairs within
each run to account for differences between hosted runners.

[Actions run 52846849396](https://github.com/anaesthetic-dev/librubycore/actions/runs/52846849396)
compared `d688126` with `44c605f` on Ubuntu 24.04 x86-64. All nine Standard
API checks passed. All engines reproduced the 60-frame pixel and CPU RAM
checksum `738376415` and the isolated CPU checksum `47235604`.

| Workload | Mode | 44c605f ms | d688126 ms | Paired change | Wins |
| --- | --- | ---: | ---: | ---: | ---: |
| Full NES, 60 frames | Standard idle | 3,563.59 | 2,363.67 | −33.66% | 5/5 |
| Full NES, 60 frames | Standard direct | 3,827.34 | 2,468.46 | −35.34% | 5/5 |
| Isolated CPU, eight slices | Core idle | 30.78 | 30.73 | −0.45% | 4/5 |
| Isolated CPU, eight slices | Core direct | 22.71 | 20.16 | −11.38% | 5/5 |

| Engine on the same runner | Full NES wall ms | Frames/s | Isolated CPU ms |
| --- | ---: | ---: | ---: |
| CRuby 4.1.0 interpreter | 1,644.21 | 36.49 | 30.45 |
| CRuby 4.1.0 YJIT | 707.66 | 84.79 | 15.41 |
| CRuby 4.1.0 ZJIT | 691.02 | 86.83 | 20.69 |
| librubycore idle | 2,363.67 | 25.38 | 30.73 |
| librubycore direct | 2,468.46 | 24.31 | 20.16 |

The isolated CPU in direct mode took 3.26% less CPU time than ZJIT in
the median pair and won all five pairs. It ran 99.52% of VM steps
natively and matched idle at 5,061,726 timed steps. The full NES took
4.45% longer in direct than idle and 51.45% longer than the CRuby
interpreter by paired wall time.

The separate `--phase-probe` ran three times per engine after the timed
runs. Each column shows a median in milliseconds measured inside Ruby.
Each phase excludes process launch and exit. The separate medians need
not add up to the end-to-end measurement.

| Engine | Require | Construct/reset | 60 frames | Checksum/dispose |
| --- | ---: | ---: | ---: | ---: |
| 44c605f idle | 1,366.43 | 383.31 | 1,722.32 | 1.71 |
| d688126 idle | 376.80 | 299.91 | 1,585.69 | 1.71 |
| 44c605f direct | 1,366.04 | 385.12 | 1,951.22 | 1.86 |
| d688126 direct | 377.42 | 301.30 | 1,702.41 | 1.87 |
| CRuby interpreter | 254.80 | 150.48 | 1,217.71 | 2.63 |
| YJIT | 192.08 | 127.08 | 370.81 | 2.32 |
| ZJIT | 193.16 | 120.30 | 359.70 | 3.12 |

The paired frame phase improved by 7.9% in idle and 12.9% in direct.
Rendering and emulation now take most of the time. In the full idle
profile, 2,378 SIGPROF samples put 50.6% in `vm_run_loop`, 8.7% in
`rb_quick_push_ruby_plain` and 4.6% in `rb_fast_send_site`.

The direct preflight attributed 36.23% of 379,370,427 VM steps to native
regions, including work inside helpers. It recorded 12,788,649 helper
calls, 54,665 B of generated code and 61,440 B of committed pages,
excluding metadata. The preceding build `868e0b9` recorded 12.61%,
20,415,387 calls and 40,960 B of pages. Guarded native reads now handle
the PPU's large instance variable table. The paired wall time captures
the cost of entering native code and calling helpers. Full-process step
counts can vary between launches. The deterministic differential tests
check step counts separately.

[Native CI](https://github.com/anaesthetic-dev/librubycore/actions/runs/52846849407)
passed all 12 active jobs. [JIT qualification](https://github.com/anaesthetic-dev/librubycore/actions/runs/52846849408)
passed the active GC poll checks, all Release tests (15 plain, 18 direct,
18 dual), the 13-mode compiler matrix, sanitizers and the 42,000-program
differential corpus on both JIT builds.
The [Debian GCC 14 size checks](https://github.com/anaesthetic-dev/librubycore/actions/runs/52846849408/job/163594943663)
measured stripped Core binaries of 445,320 B (plain), 592,808 B (direct)
and 596,904 B (dual). Standard measured 662,728 B (plain) and 810,224 B
(direct). The executable sizes exclude the pages generated at runtime.

**Intermediate measurements.**
The [first pass](https://github.com/anaesthetic-dev/librubycore/actions/runs/52844105179)
sealed generated readers and specialized integer bit access. Full wall time
fell by 13.45% in idle and 14.37% in direct. With frame reuse for range
mapping, the [second pass](https://github.com/anaesthetic-dev/librubycore/actions/runs/52844959948)
reduced those times by 33.09% and 33.64% against the same baseline.
Loading accounted for most of the savings. A
[further experiment](https://github.com/anaesthetic-dev/librubycore/actions/runs/52846072481)
extended the cache of rejected call sites and fused instance variable
reads with forward branches. The isolated idle CPU lost all five pairs
(+4.37%), so the next build kept the cache and removed the fusion.

#### Paired Optcarrot qualification

[Actions run 52841365293](https://github.com/anaesthetic-dev/librubycore/actions/runs/52841365293)
built `9918513` and `44c605f` on one Ubuntu 24.04 x86-64 runner.
The [driver](../../benchmarks/README.md#optcarrot-on-github-actions) ran
the same pinned Optcarrot library and generated cartridge for both
revisions. All nine Standard API checks passed. All engines matched
`738376415` for the full NES and `47235604` for the isolated CPU.

| Workload | Mode | 9918513 ms | 44c605f ms | Paired change | Wins |
| --- | --- | ---: | ---: | ---: | ---: |
| Full NES, 60 frames | Standard idle | 4,047.71 | 2,457.85 | −40.56% | 5/5 |
| Full NES, 60 frames | Standard direct | 4,193.91 | 2,556.40 | −39.40% | 5/5 |
| Isolated CPU, eight slices | Core idle | 65.27 | 21.31 | −67.36% | 5/5 |
| Isolated CPU, eight slices | Core direct | 69.40 | 14.35 | −79.33% | 5/5 |

The times are medians. Percentage changes use the median of five paired
ratios, with engine order reversed on alternating rounds. Full NES wall
time includes startup, loading, reset, rendering, checksum and shutdown.
The isolated test measures thread CPU time after two warmups.

| Engine on the same runner | Full NES wall ms | Frames/s | Isolated CPU ms |
| --- | ---: | ---: | ---: |
| CRuby 4.1.0 interpreter | 1,379.98 | 43.48 | 30.88 |
| CRuby 4.1.0 YJIT | 496.20 | 120.92 | 13.62 |
| CRuby 4.1.0 ZJIT | 502.71 | 119.35 | 17.70 |
| librubycore idle | 2,457.85 | 24.41 | 21.31 |
| librubycore direct | 2,556.40 | 23.47 | 14.35 |

On the isolated CPU, direct beat the interpreter and ZJIT in five pairs
each and trailed YJIT in all five. Native regions accounted for 99.52% of
VM steps including warmups, up from 0.99%. This measures bytecode work
credited to the JIT, including its helpers. It does not measure CPU time
or full-machine coverage. The timed step count fell from 5,458,807 to
5,061,726 and agreed between idle and direct within each revision.
Generated code grew from 6,976 B on two pages to 11,534 B on three pages
(12,288 B committed). These figures exclude JIT metadata.

On the full NES, direct took 5.59% longer than idle by paired ratio,
and idle still took 1.76 times the CRuby interpreter's wall time.
A separate Standard idle run collected 2,385 SIGPROF samples.
`vm_run_loop` had 40.0%, `push_code` 7.5% and
`rb_quick_push_ruby_plain` 5.2%. Inlining shifts samples into the
caller. Measure the full-machine call paths before estimating any
additional speedup.

For the same revision, [Native CI](https://github.com/anaesthetic-dev/librubycore/actions/runs/52841365530)
passed all 12 active jobs. [JIT qualification](https://github.com/anaesthetic-dev/librubycore/actions/runs/52841365319)
passed the 13-mode compile matrix, sanitizers, Release tests and the
42,000-program differential corpus on direct and dual.
The [Debian GCC 14 size checks](https://github.com/anaesthetic-dev/librubycore/actions/runs/52841365319/job/163577811673)
measured stripped Core binaries of 445,320 B (plain), 588,712 B (direct)
and 596,904 B (dual). Standard measured 662,696 B (plain) and 810,216 B
(direct). Release builds use `-Oz` for the bytecode compiler, image code
and x86-64 emitter when supported. VM dispatch and native helper code
keep their existing optimization settings.

#### Measured dispatch changes

The [dispatch-only comparison](https://github.com/anaesthetic-dev/librubycore/actions/runs/52760787869)
tested `087ace2` against `9918513`. In idle mode, a single borrowed splat
and cached Symbol dispatch cut isolated CPU time by 46.39% and full NES
wall time by 4.25% (5/5 wins in both). Across 5,628 separate full-machine
SIGPROF samples, `rb_table_get` accounted for 14.9%, `rb_intern` for 7.1%
and `rb_table_set` for 6.6%. The next change added checked slot hints for
objects that outgrow their shapes and a weak cache for repeated names.

With the [slot and name changes](https://github.com/anaesthetic-dev/librubycore/actions/runs/52839192744)
in `333a605`, idle won 5/5 pairs against the original revision, saving
34.92% on the full machine and 59.08% in isolation. Only 1.04% of isolated
CPU instructions ran in native regions. An instruction trace showed that
the loop in `CPU#run` exited at the `ENTER` of a bare `begin` on every
native entry. Once the compiler reused its empty region as the post-test
loop, the next guard stalled at a method returning a seeded constant.
[Handling both cases](https://github.com/anaesthetic-dev/librubycore/actions/runs/52840573793)
in `467930b` brought isolated coverage to 99.52% and cut direct CPU time
by 75.30% against `9918513`. Each comparison used its own runner. Compare
paired ratios within a run and avoid subtracting times across runners.

#### Original full Standard run

[Actions run 52757199775](https://github.com/anaesthetic-dev/librubycore/actions/runs/52757199775)
tested `883e5cd` on Ubuntu 24.04 x86-64 against CRuby 4.1.0. The
[driver](../../benchmarks/README.md#optcarrot-on-github-actions) uses the
unmodified headless library at the pinned revision and a generated cartridge.
All nine Standard API probes passed and every headless source compiled.
All five modes agreed on both checksums, `738376415` for the full NES
and `47235604` for the isolated CPU.

| Engine | 60 frames, wall ms | Frames/s including startup | Isolated CPU, thread ms |
| --- | ---: | ---: | ---: |
| CRuby interpreter | 1,843.69 | 32.54 | 36.41 |
| CRuby YJIT | 799.54 | 75.04 | 18.36 |
| CRuby ZJIT | 797.09 | 75.27 | 26.69 |
| idle | 6,638.42 | 9.04 | 114.11 |
| direct | 6,964.50 | 8.62 | 120.17 |

Medians over five rounds. Full runs launch Standard in a new process.
The isolated column uses Core after two warmups. Idle took 3.60 times
CRuby interpreter wall time in the full test and 3.13 times its thread
CPU time in isolation. Direct took 4.9% longer than idle for the full run.
The isolated test reported 0.99% native coverage over 5,458,807 steps
and 6,976 generated bytes on two pages. This run preceded the changes
above.

The controlled dispatch experiment started with the inner
[`CPU#run`](https://github.com/mame/optcarrot/blob/c215378a27b2dce8d8e5d98a3ed75e0354c5a840/lib/optcarrot/cpu.rb#L940)
call `send(*DISPATCH[@opcode])`. At this revision the compiler
packed positional splats into an Array. The VM copied the elements into
a rooted argument window and dispatched `send`, which requested another
call for the actual selector. Packed sites skipped ordinary quickening.
Read and write handlers issued further dynamic sends.

#### Dynamic dispatch diagnostic

[Actions run 52758442177](https://github.com/anaesthetic-dev/librubycore/actions/runs/52758442177)
measured `9918513` on another runner. The unmodified CPU took 37.30 ms
on CRuby and 126.38 ms on Core idle. The table below compares five
temporary CPU copies with the same added opcode branch and table read.
Each passed the original checksum. Values are median thread milliseconds
over five rounds without JIT.

| Handler invocation | CRuby | Core idle |
| --- | ---: | ---: |
| Splatted send | 39.90 | 132.62 |
| Send with indexed arguments | 40.55 | 109.82 |
| Send with literal symbols | 38.98 | 108.94 |
| Named handler call | 34.84 | 87.43 |
| Named call and specialized inner handlers | 29.09 | 50.89 |

The gap narrowed from 92.72 to 21.80 ms. Avoiding packed argument
construction helped Core even with extra indexed reads. Replacing those
reads with literals made little further difference. Specializing the
inner sends saved the most time, though copying handlers per opcode also
changes call-site locality. These are fixture-specific counterfactuals.
The results motivate guarded Symbol dispatch and a direct Array argument
path. They do not predict a speedup for the whole NES.

#### Historical Core-only baseline

[Actions run 52712772803](https://github.com/anaesthetic-dev/librubycore/actions/runs/52712772803)
tested `3d43dc2` against [Optcarrot 0.9.0](https://github.com/mame/optcarrot/tree/c215378a27b2dce8d8e5d98a3ed75e0354c5a840)
on Ubuntu 24.04 x86-64 with CRuby 4.1.0 and Core Release LTO. The
[benchmark contract](../../benchmarks/README.md#optcarrot-on-github-actions)
describes the generated cartridge and separate timing windows. Values are
medians of five rounds on this runner.

| Engine | Full NES, 60 frames, wall ms | Isolated CPU, eight clock budgets, thread ms |
| --- | ---: | ---: |
| CRuby interpreter | 1,890.39 | 35.00 |
| CRuby YJIT | 630.41 | 14.63 |
| CRuby ZJIT | 627.98 | 21.19 |
| Core idle | blocked | 85.18 |
| Core direct | blocked | 87.96 |

All three CRuby modes produced full-frame and RAM checksum `738376415`.
Core stops at the parallel assignment in
[`NES#initialize`](https://github.com/mame/optcarrot/blob/c215378a27b2dce8d8e5d98a3ed75e0354c5a840/lib/optcarrot/nes.rb#L12)
before loading the cartridge. Of 12 source files with syntax errors, seven
first stop at multiple assignment. Other first failures involve `%w`, a
splat inside an Array literal, and unary `!` or `~`. The independent runtime
probes also fail on `File.binread`, `File.basename`, `File.extname`, bound
methods, `Integer#[]`, `String#bytes`, `Array#fill`, `Array#*` and `Array#slice!`.
These checks identify early blockers and do not exhaust the library's API use.

All five modes produced CPU checksum `47235604` against the upstream CPU.
Core executed 5,458,807 VM steps per invocation in both modes. Direct used
6,976 bytes of generated code in 8,192 committed bytes and executed 0.99%
of steps natively. It took 3.3% longer than idle by median and lost all
five pairs. The dispatch loop combines nested post-test loops with
`send(*DISPATCH[@opcode])` and further dynamic sends in instruction handlers.
Per-site profiles are needed to attribute the performance gap.

### Phase 4.8.8 polymorphic constructors and keyword dispatch

[Actions run 52709434844](https://github.com/anaesthetic-dev/librubycore/actions/runs/52709434844) compared `ba2cb5b` with Phase 4.8.7 (`2bf7eac`) on an AMD EPYC 9V74, Ubuntu 24.04, GCC 13.3 Release LTO. The table reports median thread CPU milliseconds per call over ten rounds. Each process ran two warmups. The CRuby 4.1.0 columns use the interpreter, YJIT and ZJIT on the same host. Native coverage estimates the fraction of VM steps executed in compiled regions, including warmups.

| Workload | 4.8.7 | Idle | Direct | CRuby | YJIT | ZJIT | Change from 4.8.7 | Wins | Native |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `ast_eval` | 2.230 | 2.987 | 2.354 | 4.561 | 2.501 | 2.039 | +5.5% | 0/10 | 95.8% |
| `middleware_stack` | 5.486 | 5.155 | 5.235 | 7.118 | 6.790 | 6.849 | −4.6% | 10/10 | 9.9% |
| `model_hydrate` | 3.279 | 2.714 | 2.515 | 4.045 | 3.711 | 3.579 | −23.3% | 10/10 | 76.5% |
| `json_tree` | 1.381 | 1.797 | 1.247 | 2.758 | 1.856 | 1.625 | −9.7% | 10/10 | 86.5% |
| `event_fiber` | 7.684 | 7.534 | 7.865 | 9.126 | 7.975 | 7.228 | +2.4% | 2/10 | 33.0% |
| `gc_churn` | 12.491 | 13.116 | 12.732 | 21.451 | 19.302 | 18.659 | +1.9% | 0/10 | 74.9% |
| `records` | 12.887 | 14.652 | 13.264 | 45.482 | 28.249 | 18.949 | +2.9% | 0/10 | 50.6% |

Across these seven workloads, the geometric mean of direct CPU time ratios was **0.960× 4.8.7**, 0.898× idle, 0.915× plain, 0.554× CRuby, 0.721× YJIT and 0.819× ZJIT. Direct beat ZJIT in five workloads. The largest regression against 4.8.7 was `ast_eval`. The separate non-LTO SIGPROF build attributed 36.5% of 4,597 samples there to `sf_call_ruby`.

#### ORM scaling and attribution

The separate `model_hydrate_hard` workload runs 3,200 records through 40 subclasses with prepended and included methods, keyword `super`, nested objects, late fields and singleton overrides. Direct took **12.390 ms**, down from 20.626 ms in 4.8.7 (−39.9%, 10/10 wins). Idle took 14.775 ms, CRuby 14.905 ms, YJIT 12.487 ms and ZJIT 12.281 ms. The two JIT comparisons were within 1% on this runner. The native step estimate rose from 16.2% to 92.8% on this workload and from 0.7% to 76.5% on the original model.

A second ten-round comparison held the runtime revision fixed and switched `RB_JIT_ORM_OPS` off in B0. This isolates the native ORM paths from the changes shared with the interpreter.

| Workload | B0 (ms) | Enabled (ms) | Change | Wins | Native loop trips, B0 → enabled |
| --- | ---: | ---: | ---: | ---: | ---: |
| `model_hydrate` | 2.795 | 2.515 | −10.0% | 10/10 | 0 → 7,409 |
| `model_hydrate_hard` | 15.707 | 12.393 | −21.1% | 10/10 | 0 → 11,908 |

Across the original seven, enabling ORM paths on the same revision gave 0.964× B0. The earlier [nested-call credit experiment](https://github.com/anaesthetic-dev/librubycore/actions/runs/52706983660/job/163119687874) on `f9380d7` measured 0.999× for 16 versus 4 units across eight workloads. We kept 4. That intermediate revision failed qualification. Only its controlled credit comparison is used here.

#### Correctness and memory

Cold calls and ten timed calls after two warmups returned the same checksums, VM steps and collection counts in idle and direct modes. The ten-call diagnostic records a small difference in GC work. The ordinary timed samples also passed the driver's GC work bound.

| Workload | Checksum | Cold steps | Warm steps (10) | Collections (cold / warm) | Warm GC units (idle / direct) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `model_hydrate` | 436,785 | 289,944 | 2,899,005 | 8 / 88 | 420,517 / 420,565 |
| `model_hydrate_hard` | 514,050 | 1,745,195 | 17,451,130 | 48 / 482 | 2,127,186 / 2,127,116 |

| Workload | Committed RX | Metadata | Counters | Total JIT | Private peak, idle / direct / ZJIT |
| --- | ---: | ---: | ---: | ---: | ---: |
| `model_hydrate` | 65,536 B | 94,136 B | 16,392 B | 176,064 B | 2,176 / 2,356 / 14,664 KiB |
| `model_hydrate_hard` | 122,880 B | 94,592 B | 16,392 B | 233,864 B | 2,900 / 3,100 / 16,444 KiB |

The JIT totals sum the profiler's resident allocations, excluding temporary compilation scratch. Private process peaks come from separate, unprofiled samples. The on-demand call edge table occupies 45,056 B on Linux x86-64 and is included in metadata.

The Debian GCC 14.2 stripped CLIs measured **441,160 B plain** and **588,680 B direct and dual**. Marking compiler paths cold and optimizing the x86-64 code writer for size helped bring the JIT builds down from [609,160 B in the first qualification](https://github.com/anaesthetic-dev/librubycore/actions/runs/52706983660/job/163119687846). On Ubuntu the builds measured 465,400 B plain and 616,952 B direct and dual, compared with 625,144 B for 4.8.7 direct. Usable CRT boot heap was 129,024 B plain and 129,040 B direct and dual. Each build released every tracked block on close.

[Native CI](https://github.com/anaesthetic-dev/librubycore/actions/runs/52709434856) passed all eight scheduled checks on Linux x64, Linux ARM64 and Windows x64. [Qualification](https://github.com/anaesthetic-dev/librubycore/actions/runs/52709434844/job/163128026658) passed 16/16 Release CTests for plain, 19/19 each for direct and dual, the four non-LTO checks with poll tracing and all 42,000 programs in both JIT builds. The GC pressure test requires 16 recoveries and a maximum step of 256 units. All 13 compiler configurations passed. Standalone Clang UBSan passed the nested and ORM corpora with native execution enabled. The combined ASan, UBSan and leak checks also passed.

#### Shared LuaJIT workloads

Against LuaJIT 2.1.1703358377 with tracing enabled, the four primary workloads took 0.798× CPU and 0.799× wall time by geometric mean over 12 rounds. Their CPU ratios were 0.909× for `numeric_while`, 0.310× for `numeric`, 0.696× for `calls` and **2.072× for `records`**. With tracing disabled the CPU mean was 0.279×. The ten-round object and iterator suites measured 0.876× and 0.667× with tracing enabled. Relative to 4.8.7 the CPU means were 1.003× for primary workloads, 1.008× for objects and 0.997× for iterators.

### Phase 4.8.7 generic `SF_OP_LEAF` with effect contract and early `OP_RETURN` (GitHub Actions Linux x86-64)

Commit [`2bf7eac`](https://github.com/anaesthetic-dev/librubycore/actions/runs/52687789460) adds `rb_leaf_meta()` compact effect/return contracts (`READ_ONLY`, `MAY_ALLOC`, `MUTATES`, `INVALIDATE`, `HAS_QUICKEN`) across the registered leaf builtins in `src/rb_leaf.inc`, generic `SF_OP_LEAF` safepoint dispatch (`RB_JIT_LEAF_OPS=1`) through `sf_leaf_call -> rb_leaf_call` with serial-parity guarding and automatic v2 upgrade when a mixed site later quickens, `Float == nil` leaf handling, early `OP_RETURN` in safepoint bodies and nested `SF_OP_CALL_RUBY`, and a 2,000-program `leaves` differential corpus (total **40,000** programs).

#### Same-commit `SF_OP_LEAF` A/B (`B` vs `B0`, `2bf7eac` on AMD EPYC 7763, 10 rounds)

Two Release LTO binaries built from the same commit (`B`: `RB_JIT_LEAF_OPS=1`, `625,144 B`; `B0`: `RB_JIT_LEAF_OPS=0`, `616,952 B`) rotated across 10 rounds:

| Workload | Idle (ms) | `B0` (ms) | `B` (ms) | Delta (`B` vs `B0`) | Wins | `B / idle` | Native (`B0 → B`) | Code bytes (`B0 → B`) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `ast_eval` | 3.816 | 2.936 | 2.894 | −1.43% | 5/10 | 0.758× | 85.5% → 85.5% | 8,408 → 8,450 |
| `middleware_stack` | 7.688 | 7.886 | 7.758 | **−1.62%** | 10/10 | 1.009× | 2.5% → **8.5%** | 884 → 2,538 |
| `model_hydrate` | 4.213 | 4.378 | 4.346 | −0.73% | 7/10 | 1.032× | 0.7% → 0.7% | 4,851 → 4,851 |
| `json_tree` | 2.480 | 2.135 | 1.962 | **−8.11%** | 10/10 | 0.791× | 54.4% → **61.7%** | 6,748 → 11,085 |
| `event_fiber` | 9.472 | 9.601 | 9.507 | −0.98% | 6/10 | 1.004× | 0.6% → **33.0%** | 4,741 → 6,262 |
| `gc_churn` | 18.520 | 19.853 | 16.954 | **−14.60%** | 10/10 | **0.915×** | 5.7% → **74.5%** | 7,841 → 8,397 |
| `records` | 20.304 | 19.441 | 19.238 | −1.04% | 7/10 | 0.947× | 50.6% → 50.6% | 6,936 → 6,936 |

Same-commit geometric mean: **`B / B0 = 0.958×` (`−4.2%`)** across all seven workloads, improving **`B / idle`** to **`0.917×` (`−8.3%`)**. On `gc_churn`, `gc_churn.rb:108` now executes **93,855** completed native backedges with **0 side exits** and **0 pauses** (beating `idle` for the first time, `−8.46%` below interpretation). On `json_tree`, `build_doc` compiles natively (`3,680 B`), `json_tree.rb:69` drops to `0` side exits, and `transform_node` side exits fall from `8,357` to `2,985`. On `event_fiber`, `EventSource#stream` runs `60` steps/entry up to `OP_YIELD` and `h2` (`Float == nil`) compiles natively (`1,122 B`). On `middleware_stack`, early `OP_RETURN` compiles `AuthMiddleware#call` (`1,654 B`, `3,937` entries).

#### Real dynamic Ruby workloads (`2bf7eac` vs `f6561b7` & CRuby 4.1.0, AMD EPYC 7763, 10 rounds)

| Workload | `f6561b7` | Idle | Direct | Delta / Wins | CRuby 4.1 | YJIT 4.1 | ZJIT 4.1 | Direct / ZJIT | Native | Direct RSS | ZJIT RSS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `ast_eval` | 2.914 | 3.794 | 2.907 | −0.25% (6/10) | 5.549 | 3.195 | 2.567 | 1.133× | 85.5% | 1,452 | 13,200 |
| `middleware_stack` | 7.904 | 7.697 | 7.767 | −1.73% (9/10) | 9.633 | 9.002 | 8.980 | 0.865× | 8.5% | 1,516 | 16,536 |
| `model_hydrate` | 4.403 | 4.225 | 4.355 | −1.10% (9/10) | 5.170 | 4.670 | 4.434 | 0.982× | 0.7% | 2,292 | 14,696 |
| `json_tree` | 2.142 | 2.482 | 1.971 | **−8.00%** (10/10) | 3.355 | 2.244 | 1.951 | 1.010× | 61.7% | 1,428 | 15,152 |
| `event_fiber` | 9.854 | 9.427 | 9.526 | **−3.33%** (10/10) | 11.049 | 9.646 | 8.665 | 1.099× | 33.0% | 1,336 | 24,476 |
| `gc_churn` | 19.901 | 18.405 | 17.043 | **−14.36%** (10/10) | 26.693 | 25.166 | 23.971 | 0.711× | 74.5% | 2,696 | 13,772 |
| `records` | 19.229 | 20.320 | 19.425 | +1.02% (2/10) | 61.851 | 39.577 | 26.129 | 0.743× | 50.6% | 1,428 | 13,436 |

Geometric means across all seven workloads (`six-dynamic` excludes `records`):
- `direct / f6561b7`: **0.959×** (`0.951×` six-dynamic)
- `direct / idle`: **0.922×** (`0.916×` six-dynamic); `direct / plain`: **0.909×** (`0.903×` six-dynamic)
- `direct / CRuby 4.1.0`: **0.622×** (**7/7** wins; `0.697×` six-dynamic)
- `direct / YJIT 4.1.0`: **0.801×** (**7/7** wins; `0.869×` six-dynamic)
- `direct / ZJIT 4.1.0`: **0.922×** (4/7 wins + `1.010×` tie on `json_tree`; `0.955×` six-dynamic)
- Median private peak RSS: **1,452 KiB** (`direct`) vs **14,696 KiB** (`ZJIT 4.1.0`, **10.1× less RAM**), `14,264 KiB` (`YJIT 4.1.0`) and `13,068 KiB` (`CRuby 4.1.0`).
- LuaJIT 2.1 controls on the same EPYC 7763 host: primary **0.967×** `-jon` (beating `-jon` on `numeric_while`, `numeric`, `calls`), objects **0.980×** `-jon` (`0.171×` `-joff`, `0.999×` `f6561b7`), iterators **0.745×** `-jon` (`0.252×` `-joff`, `1.000×` `f6561b7`).

#### High-sample SIGPROF (`5,523–6,170` samples/workload), ELF size and qualification (`2bf7eac`)

- **Binary budget (Ubuntu 24.04 GCC 13.3.0 Release LTO):** stripped `direct`/`dual` **`625,144 B`** (`+4,096 B` ELF page boundary over `f6561b7` `621,048 B`; `.text` `515,286 B` `+2,704 B`, `.rodata` `33,770 B` `−650 B`, net `+2,054 B`, inside the `640,000 B` Ubuntu Actions ceiling), `plain` `461,304 B`, CRT boot heap `129,040 B` usable (`0` live blocks). Unstripped `.text`/`.rodata` subsystem groups: `core_other` `216,660 B`, `jit` `107,076 B`, `vm` `89,671 B`, `dispatch_frame` `35,810 B`, `hash_keys` `35,463 B`, `gc_alloc` `31,275 B`, `compiler` `9,592 B`.
- **Updated SIGPROF hotspots (`5,523–6,170` samples/workload) guiding Phase 4.8.8:**
  - `gc_churn` (`5,523` samples): `vm_run_loop` dropped from `32.3%` to **13.5%**; `gc_minor` is now #1 (**17.1%**), followed by `rb_string_alloc` 8.2%, `[JIT RX]` 7.8%, `sf_class_new` 6.4%, `sf_leaf_call` 3.7%, `sf_call_ruby` 3.0%.
  - `ast_eval` (`5,675` samples): `sf_call_ruby` **31.8%**, `[JIT RX]` 13.7%, `rb_hash_probe_quick` 8.3%, `sf_class_new` 6.7%, `vm_run_loop` 3.6%.
  - `records` (`6,053` samples): `vm_run_loop` **30.9%**, `[JIT RX]` 12.9%, `execute_safepoint` 8.8%, `rb_quick_push_ruby_blk` 8.0%, `rb_fast_push_sblock` 4.7%, `rb_jit_body`+`rb_jit_body_ready` 7.8% (`OP_YIELD` exits at `records.rb:5`).
  - `json_tree` (`5,791` samples): `vm_run_loop` 20.9%, `execute_safepoint` 7.0%, `gc_minor` 6.6%, `[JIT RX]` 6.5%, `rb_string_alloc` 6.4%, `rb_string_add_quick` 5.2%.
  - `event_fiber` (`5,978` samples): `vm_run_loop` dropped from `26.0%` to **19.4%**, `[libc]` 5.0%, `rb_fast_send_site` 4.2%, `push_builtin_fast` 4.2%, `[JIT RX]` 2.5%.
  - `model_hydrate` (`5,654` samples): `vm_run_loop` **31.9%**, `rb_fast_send_site` 5.6%, `gc_minor` 4.9% (blocked by `OP_SUPER` and polymorphic `RB_Q_CLASS_NEW` at `model_hydrate.rb:66`).
  - `middleware_stack` (`6,170` samples): `vm_run_loop` 20.7%, `[libc]` 7.3%, `gc_minor` 6.4%, `rb_fast_push_kw` 4.2%, `rb_hash_new` 4.2% (exits on `OP_ARG_CONVERT` at line 53 and keyword/rest middleware dispatch).
- **Qualification (`52687789460` & `52687789458`):** **8/8** Native CI (Linux x64/ARM64/wide/general/ASan + Windows MSVC/GCC/Clang-ASan), **40,000/40,000** differential corpus on both `direct` and `dual` (`leaves` sha256 `f6033d69ff64edf42e754506da4850e86d20c3da911236e5a157b7fcd639eab6`), 12-mode `-Werror` matrix, standalone Clang UBSan, and Clang ASan+UBSan+LSan (`0` leaks) all green.

### Phase 4.8.6 diagnostic telemetry, zero-trip loop profitability and multi-send rebuild (GitHub Actions Linux x86-64)

Commit [`f6561b7`](https://github.com/anaesthetic-dev/librubycore/actions/runs/52662351092) adds diagnostic-only per-site JIT telemetry (`RB_JIT_DIAG=1` on `ruby-steady-sample`, 0 B in Release), adaptive pausing for short zero-trip loop side-exit prefixes (`RB_JIT_LOOP_FEEDBACK=1`, `< 32` steps, `trips == 0`, `nested == 0`), multi-send cold-branch rebuild (`RB_JIT_RETRY_MULTI = 255` in `rb_jit_sf_meta.retry_send`) with resume accounting (`sf_resumes`), high-sample SIGPROF attribution separating `[JIT RX]` anonymous executable pages from `[libc]`, ELF section/`nm` subsystem reporting, and a 2,000-program `adaptive` differential corpus (total **38,000** programs).

#### Same-commit adaptive policy A/B (`B` vs `B0`, `f6561b7` on AMD EPYC 9V45, 10 rounds)

Two Release LTO binaries built from the same commit (`B`: `RB_JIT_LOOP_FEEDBACK=1`, `B0`: `RB_JIT_LOOP_FEEDBACK=0`, identical `621,048 B` stripped CLI) rotated across 10 rounds:

| Workload | `B0` (ms) | `B` (ms) | Delta | Wins | Loop entries (`B0 → B`) | Side exits (`B0 → B`) | `sf_pauses` (`B0 → B`) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `ast_eval` | 1.608 | 1.590 | −1.13% | 6/10 | 2,180 → 2,180 | 219 → 219 | 3 → 3 |
| `middleware_stack` | 4.242 | 4.264 | +0.51% | 3/10 | 0 → 0 | 0 → 0 | 0 → 0 |
| `model_hydrate` | 2.574 | 2.523 | −1.98% | 10/10 | 27 → 27 | 0 → 0 | 49 → 49 |
| `json_tree` | 1.176 | 1.161 | −1.28% | 7/10 | 6 → 6 | 17,416 → 17,416 | 37 → 37 |
| `event_fiber` | 6.034 | 5.953 | −1.34% | 9/10 | **19,934 → 624** | **19,136 → 603** | **36 → 75** |
| `gc_churn` | 10.280 | 10.103 | −1.72% | 9/10 | 3,020 → 3,020 | 2,397 → 2,397 | 187 → 187 |
| `records` | 10.356 | 10.327 | −0.28% | 5/10 | 0 → 0 | 17,408 → 17,408 | 1,151 → 1,151 |

Same-commit geometric mean: `B / B0 = 0.990×` (`−1.04%`). On `event_fiber`, loop entries fell **−96.9%** (`19,934 → 624`) and zero-trip side exits fell **−96.8%** (`19,136 → 603`, winning 9/10 rounds), with zero counter changes on any productive workload.

#### Real dynamic Ruby workloads (`f6561b7` vs `e10a206` & CRuby 4.1.0, AMD EPYC 9V45, 10 rounds)

| Workload | `e10a206` | Idle | Direct | Delta / Wins | CRuby 4.1 | YJIT 4.1 | ZJIT 4.1 | Direct / ZJIT | Native | Direct RSS | ZJIT RSS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `ast_eval` | 1.671 | 2.033 | 1.568 | **−6.19%** (10/10) | 3.426 | 1.910 | 1.562 | 1.004× | 85.5% | 1,444 | 12,680 |
| `middleware_stack` | 4.193 | 4.181 | 4.232 | +0.92% (1/10) | 5.548 | 5.465 | 5.517 | 0.767× | 2.5% | 1,512 | 16,520 |
| `model_hydrate` | 2.571 | 2.483 | 2.553 | −0.70% (7/10) | 3.246 | 3.076 | 2.915 | 0.876× | 0.7% | 2,360 | 14,660 |
| `json_tree` | 1.148 | 1.377 | 1.141 | −0.62% (6/10) | 2.170 | 1.552 | 1.395 | 0.818× | 54.4% | 1,424 | 13,700 |
| `event_fiber` | 5.970 | 5.817 | 5.914 | −0.94% (6/10) | 7.835 | 6.995 | 6.370 | 0.928× | 0.6% | 1,336 | 24,484 |
| `gc_churn` | 10.184 | 9.539 | 10.108 | −0.75% (8/10) | 16.247 | 15.060 | 14.216 | 0.711× | 5.7% | 2,696 | 13,680 |
| `records` | 10.278 | 11.067 | 10.352 | +0.71% (4/10) | 34.192 | 22.061 | 14.450 | 0.716× | 50.6% | 1,424 | 13,440 |

Geometric means across all seven workloads (`six-dynamic` excludes `records`):
- `direct / e10a206`: **0.989×** (`0.986×` six-dynamic)
- `direct / idle`: **0.944×** (`0.946×` six-dynamic); `direct / plain`: **0.943×** (`0.944×` six-dynamic)
- `direct / CRuby 4.1.0`: **0.574×** (7/7 wins; `0.639×` six-dynamic)
- `direct / YJIT 4.1.0`: **0.723×** (7/7 wins; `0.777×` six-dynamic)
- `direct / ZJIT 4.1.0`: **0.825×** (6/7 wins + virtual tie `1.004×` on `ast_eval`; `0.845×` six-dynamic)
- Median private peak RSS: **1,444 KiB** (`direct`) vs **13,700 KiB** (`ZJIT 4.1.0`, **9.5× less RAM**), `12,688 KiB` (`YJIT 4.1.0`) and `13,476 KiB` (`CRuby 4.1.0`).

`RB_JIT_RETRY_MULTI` automatically rebuilt `ast_eval.rb:112` to version 2 (`1,491 B`) after its colder arm quickened, cutting `ast_eval` side exits by **−85.9%** (`1,554 → 219`, `1,505 → 170` at line 112), raising native steps from `83.5%` to `85.5%`, and cutting CPU **−6.19%** (10/10 wins, matching ZJIT 4.1.0 at `1.004×`). LuaJIT 2.1 controls remained flat/slightly faster: primary `0.839×` `-jon`, objects `0.860×` `-jon` (`1.002×` `e10a206`), iterators `0.691×` `-jon` (`0.994×` `e10a206`).

#### High-sample SIGPROF (`2,795–3,574` samples/workload), `RB_JIT_DIAG` and ELF size breakdown (`f6561b7`)

- **Binary budget (Ubuntu 24.04 GCC 13.3.0 Release LTO):** stripped `direct`/`dual` **`621,048 B`** (`+0 B` vs `e10a206`; `.text` `512,582 B` `+176 B`, `.rodata` `34,420 B` `+0 B`), `plain` `461,304 B`, CRT boot heap `129,040 B` usable (`0` live blocks). Unstripped `.text`/`.rodata` subsystem groups: `core_other` `216,236 B`, `jit` `104,647 B` (legacy `jit_compile_loop` `10,976 B`, `jit_compile_call` `7,487 B`, `call_analyze` `5,050 B`, `rb_jit_iter` `3,087 B` = `~26.6 KiB` consolidation headroom for Phase 4.8.10), `vm` `89,671 B`, `dispatch_frame` `35,618 B`, `hash_keys` `35,463 B`, `gc_alloc` `31,291 B`, `compiler` `9,592 B`.
- **Key per-workload bottlenecks identified by SIGPROF + `RB_JIT_DIAG` for Phases 4.8.7–4.8.9:**
  - `ast_eval` (`3,057` samples): `sf_call_ruby` **32.8%** (`175,956` call entries, `1,648,048` reg slots copied), `[JIT RX]` 10.2%, `rb_hash_probe_quick` 8.3%, `sf_class_new` 6.1%, `vm_run_loop` 4.0%, `[libc]` 3.3%.
  - `records` (`3,037` samples): `vm_run_loop` 29.5%, `rb_quick_push_ruby_blk` 8.5%, `[JIT RX]` 8.1%, `execute_safepoint` 7.8%, `gc_minor` 6.5%, `rb_fast_push_sblock` 6.3%, `rb_string_alloc` 5.8%, `rb_jit_body`+`rb_jit_body_ready` 5.9% — `records.rb:5` exits `17,408` times at `OP_YIELD` (`1,088` pauses), while `records.rb:21` & `:29` finish `255,739` native block entries (`783,436` helper calls).
  - `json_tree` (`3,071` samples): `vm_run_loop` 21.5%, `gc_minor` 8.9%, `rb_string_alloc` 7.7%, `execute_safepoint` 7.1%, `[JIT RX]` 3.9% — `json_tree.rb:29` exits `8,357` times at `OP_SEND` (line 43), `:52` exits `2,529` times at `OP_PROC`, `:57`/`:69` exit `6,530` times at `RB_Q_SEND_RUBY`.
  - `gc_churn` (`2,795` samples): `vm_run_loop` 32.3%, `gc_minor` 17.5%, `rb_string_alloc` 10.9%, `rb_gc_step` 4.0% — `gc_churn.rb:108` exits `2,366` times at `OP_SEND` (`Integer#to_s`, line 109), `:105` rejects on nested `OP_LOOP_ENTER`.
  - `middleware_stack` (`2,988` samples): `vm_run_loop` 20.9%, `gc_minor` 8.9%, `[libc]` 6.5% — hot bodies blocked by unquickened `OP_SEND` (`waits=19`, lines 35/120/124/130/144), `OP_RETURN` (line 46) and `OP_ARG_CONVERT` (line 98).
  - `model_hydrate` (`2,939` samples): `vm_run_loop` 27.6%, `rb_fast_send_site` 5.9%, `gc_minor` 5.7% — blocked by `OP_SUPER` (lines 46–49), unquickened `OP_SEND` (line 77) and polymorphic `RB_Q_CLASS_NEW` (line 66).
  - `event_fiber` (`3,574` samples): `vm_run_loop` 26.0%, `rb_fast_send_site` 4.9%, `[libc]` 4.3% — `event_fiber.rb:6` exits at `OP_SEND` (line 13), `:84` rejects on `OP_ENTER`, `:67`/`:41`/`:79` wait on unquickened `OP_SEND`.
- **Qualification (`52662351092` & `52662351094`):** **8/8** Native CI (Linux x64/ARM64/wide/general/ASan + Windows MSVC/GCC/Clang-ASan), **38,000/38,000** differential corpus on both `direct` and `dual` (`adaptive` sha256 `5710772e4c69ae7c4ee24fd56f8cb7cf60c8b7397aac86745668ee2dd28215cd`), 12-mode `-Werror` matrix, standalone Clang UBSan, and Clang ASan+UBSan+LSan (`0` leaks) all green.

### Phase 4.8 keyword calls, fast builtins, subclass inline shapes and JIT overhead removal (GitHub Actions Linux x86-64)

Two consecutive verified Release LTO optimization rounds on `phase-4-experimental` ran end-to-end on GitHub Actions `ubuntu-24.04` 4-vCPU runners (GCC 13.3.0 Release LTO, CRuby 4.1.0 with `+YJIT` and `+ZJIT`, LuaJIT 2.1.1703358377) via [`.github/workflows/jit-bench.yml`](../../.github/workflows/jit-bench.yml):

1. **Keyword calls, `super`, Enumerator leaves and minor GC shape tracing ([`2f16c19`](https://github.com/anaesthetic-dev/librubycore/actions/runs/52639061336), vs `06d4445` on AMD EPYC 9V45):** Added `RB_SIMPLE_KW_FLAG` / `rb_fast_push_kw`, inline `OP_KEY_DEFAULT`, zero-`rb_env` `OP_SUPER`, fast `rb_hash_copy`, `B_ENUM_NEXT`/`B_ENUM_FEED`/`B_STOP_RESULT` leaves, `RB_SHAPE_OLD_NAMES` + `shape_mark_epoch` minor GC tracing and refined `sf_feedback`. Across all seven real workloads (10 rounds), `direct` dropped **−14.1%** (`0.859×` `06d4445`, winning 10/10 on `middleware_stack` −26.9%, `json_tree` −21.9%, `model_hydrate` −21.7%, and `event_fiber` −21.5%), reaching `0.601×` CRuby 4.1.0, `0.753×` YJIT 4.1.0 (7/7 wins) and `0.860×` ZJIT 4.1.0 (`0.896×` on the six dynamic workloads excluding `records`). Local Debian GCC 14 stripped Release LTO `direct` CLI measured `592,784 B` (`617,088 B` on Ubuntu 24.04 GCC 13).
2. **Fast builtin dispatch, inline Fiber trampoline, subclass inline shapes, `sf_call_ruby` tuning and short-string keys ([`e10a206`](https://github.com/anaesthetic-dev/librubycore/actions/runs/52652852066), vs `2f16c19` on AMD EPYC 9V74):** Added `push_builtin_fast`, out-of-line `vm_run_builtin` (eliminating `rb_run` round trips on Fiber switches and plain builtin returns), `B_FIBER_ALIVE` leaf, `RB_CODE_INITIAL_IVAR` for `super`/send constructors with adaptive `instance_bytes` growth and a 256-entry `shape_trans_cache` at the tail of `rb_state`, 256-entry `sf_edges` with `ctx->shape_writes` / `ctx->slow_flags`, inline rejected-body skip in `VM_NATIVE_BODY`, `LOOP_EXIT_COST` in `sf_feedback`, inline `RB_STR_HASHED` lookup and 1–4 byte `rb_eql_string_fast`, plus ISO C11 integer-ID dispatch in `src/rb_math.c` (bringing cross-platform [`Native CI`](https://github.com/anaesthetic-dev/librubycore/actions/runs/52652852082) to **8/8 green** including Windows MSVC `/MD`).

#### CPU time and controls (`e10a206` vs `2f16c19`, CRuby 4.1.0)

Ten rotating rounds on `ubuntu-24.04` (AMD EPYC 9V74, GCC 13.3.0 Release LTO), two warmups per process, two measured calls for `gc_churn` and `records`, three for the remaining five workloads. All runs passed checksum and VM-step parity checks. Note that Actions runners vary between EPYC generations across runs; compare ratios within each same-host rotation.

| Run (Host) | Baseline | CPU / prev | CPU / idle | CPU / plain | CPU / CRuby | CPU / YJIT | CPU / ZJIT | Six / ZJIT | Wall / prev | Wall / ZJIT |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `2f16c19` (EPYC 9V45) | `06d4445` | 0.859× | 0.954× | 0.968× | 0.601× | 0.753× | 0.860× | 0.896× | 0.859× | 0.861× |
| `e10a206` (EPYC 9V74) | `2f16c19` | 0.951× | 0.942× | 0.931× | 0.580× | 0.772× | 0.873× | 0.907× | 0.951× | 0.873× |

Each row below gives median thread CPU milliseconds per invocation in the `e10a206` (`52652852066`) rotation, paired wins out of ten against `2f16c19` (`previous`), and sampled private RSS peaks (`KiB`).

| Workload | `2f16c19` | Idle | Direct | Wins | CRuby 4.1 | YJIT 4.1 | ZJIT 4.1 | Direct / ZJIT | Native | Direct RSS | ZJIT RSS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `ast_eval` | 2.397 | 2.927 | 2.319 | 9/10 | 4.897 | 2.480 | 2.055 | 1.129× | 83.5% | 1,444 | 11,968 |
| `middleware_stack` | 5.594 | 5.441 | 5.495 | 9/10 | 7.087 | 6.904 | 6.946 | 0.791× | 2.5% | 1,512 | 16,532 |
| `model_hydrate` | 3.844 | 3.167 | 3.266 | 10/10 | 4.118 | 3.733 | 3.571 | 0.915× | 0.7% | 2,244 | 14,676 |
| `json_tree` | 1.464 | 1.794 | 1.480 | 2/10 | 2.835 | 1.866 | 1.686 | 0.877× | 54.4% | 1,408 | 15,096 |
| `event_fiber` | 8.962 | 7.528 | 7.784 | 10/10 | 9.350 | 7.918 | 7.358 | 1.058× | 12.3% | 1,336 | 24,480 |
| `gc_churn` | 13.797 | 12.971 | 13.530 | 10/10 | 21.489 | 19.378 | 18.442 | 0.734× | 5.7% | 2,696 | 13,688 |
| `records` | 12.823 | 14.488 | 12.994 | 1/10 | 46.782 | 28.135 | 18.718 | 0.694× | 50.6% | 1,428 | 13,420 |

`e10a206` wins **7/7** workloads against CRuby 4.1.0 (`0.580×`), **7/7** against YJIT 4.1.0 (`0.772×`), and **5/7** against ZJIT 4.1.0 (`0.873×` overall; `0.907×` excluding `records`), while cutting `model_hydrate` by **−15.0%** (10/10 wins, private RSS down from `3,116` to `2,244 KiB`, `shape_transition` eliminated from SIGPROF), `event_fiber` by **−13.1%** (10/10 wins, `prepare_call` down from `11.9%` to `3.0%`), `ast_eval` by **−3.3%** (9/10 wins), `gc_churn` by **−1.9%** (10/10 wins) and `middleware_stack` by **−1.8%** (9/10 wins). Two minor regressions appeared vs `2f16c19`: `records` (+1.3%, 1/10 wins) and `json_tree` (+1.0%, 2/10 wins), both still far ahead of ZJIT (`0.694×` and `0.877×`). Median private peak RSS across the seven workloads was **1,444 KiB** for `direct` vs **14,676 KiB** for ZJIT 4.1.0 (**10.2× less RAM**), `14,156 KiB` for YJIT 4.1.0 and `13,180 KiB` for CRuby 4.1.0.

#### LuaJIT 2.1 controls (`e10a206`, `52652852066`)

| Suite | Workloads | Rounds | CPU / `2f16c19` | CPU / idle | CPU / LuaJIT `-joff` | CPU / LuaJIT `-jon` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Primary | 4 | 10 | 1.009× | 0.254× | 0.328× | 0.802× |
| Objects | 15 | 10 | 1.003× | 0.177× | 0.157× | 0.879× |
| Iterators | 5 | 10 | 1.005× | 0.144× | 0.227× | 0.666× |

On primary, median CPU measured `3.019 ms` on `numeric_while` (`3.287 ms` `-jon`), `4.929 ms` on `numeric` (`15.077 ms`), `1.884 ms` on `calls` (`2.692 ms`) and `12.959 ms` on `records` (`6.596 ms`). On objects, `object_gc` measured `4.408 ms` vs `4.655 ms` `-jon` and `poly_8` `0.475 ms` vs `1.858 ms` `-jon`.

#### Footprint and qualification (`e10a206`, `52652852066` & `52652852082`)

On `ubuntu-24.04` (hardened GCC 13.3.0, which adds ~24–28 KiB over Debian GCC 14.2), stripped Release LTO CLIs measured `461,304 B` (`plain`) and `621,048 B` (`direct` and `dual`, `+3,960 B` vs `2f16c19`'s `617,088 B`). Published CRT boot heap measured `124,435 B` requested / `129,024 B` usable (`plain`) and `124,459 B` requested / `129,040 B` usable (`direct` and `dual`), closing with `0` live blocks across all three profiles.

- **Tests:** `devboth` 4/4, `plain` 16/16, `direct` 19/19, `dual` 19/19, and cross-platform [`Native CI`](https://github.com/anaesthetic-dev/librubycore/actions/runs/52652852082) **8/8** (Linux x64/ARM64/wide/general/ASan, Windows x64 MSVC/GCC/Clang-ASan).
- **Differential corpus:** **36,000 / 36,000** programs (`loops` 10k, `calls` 10k, `iterators` 5k, `real` 5k, `allocating` 2k, `decisions` 2k, `nested` 2k) passed with 0 mismatches on both `direct` and `dual`.
- **Matrix & sanitizers:** 13/13 `-Wall -Wextra -Werror` compile configurations (including strict `-std=c11`, `NO_FAST_FIXNUM`, `NO_SHAPES`, `FORCE_WIDE` and call caches `0/1/2/4/8/16`), standalone Clang UBSan (`4/4` + 2,000 `nested` native corpus), and Clang ASan+UBSan (`detect_leaks=1`, `4/4`, `0` leaks).

### Phase 4.8 native-to-native calls, tail self-recursion and dynamic fast paths (Linux x86-64)

The clearest gain is in `ast_eval`, which moves from **0.0%** to **83.8%** native steps (`8,362 B` of native code across three 4 KiB pages, 10 compiled bodies, `235,861` body hits and `14,615` inlined single-ivar getter calls) and cuts median thread CPU roughly in half (`10.301 → 5.177 ms` in the 4.1.0 rotation, `10.454 → 4.948 ms` in the 4.0.10 rotation; 10/10 wins in both). Both the [runtime specializations and native call/tail-recursion paths](../ARCHITECTURE.md#native-to-native-calls-tail-self-recursion-and-runtime-fast-paths) contribute: `idle` alone improves from `10.301` to `5.945 ms` via guard-free `== nil`/`!= nil`, optional-default inline constructors and polymorphic `+`, and `direct` cuts a further 12.9% via `SF_OP_CALL_RUBY`, `SF_OP_TAIL_SELF` and `SF_OP_HASH_CACHED`.

#### CPU time and controls

Two [engine rotations](../../benchmarks/README.md#compare-cruby-engines-on-linux) ran sequentially on the two-core Linux x86-64 host (Intel Celeron G1840, GCC 14.2.0 Release LTO). `previous` is the earlier Phase 4.8 build (`ea01a33`). `idle` runs the candidate with native compilation disabled; `plain` is the rebuilt JIT-off interpreter from the same revision. Each rotation ran ten rounds with two warmups per process, two measured calls for `gc_churn` and `records`, and three for the remaining five workloads. All runs passed checksum and VM-step parity checks.

Ratios divide `direct` time by the named control. Aggregates are geometric means of per-program ratios of medians. `Six / ZJIT` excludes `records`.

| CRuby | CPU / previous | CPU / idle | CPU / plain | CPU / CRuby | CPU / YJIT | CPU / ZJIT | Six / ZJIT | Wall / previous | Wall / ZJIT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4.0.10 | 0.908× | 0.956× | 0.953× | 0.769× | 0.954× | 0.853× | 0.985× | 0.887× | 0.818× |
| 4.1.0 | 0.909× | 0.958× | 0.956× | 0.812× | 1.005× | 1.149× | 1.248× | 0.874× | 1.056× |

Each row below gives median thread CPU milliseconds per invocation in the 4.1.0 rotation. Wins count faster CPU times in ten pairs against `ea01a33`.

| Workload | Previous | Idle | Direct | CRuby | YJIT | ZJIT | Wins | Native |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `ast_eval` | 10.301 | 5.945 | 5.177 | 8.650 | 5.171 | 4.294 | 10/10 | 83.8% |
| `middleware_stack` | 17.099 | 16.412 | 16.227 | 14.968 | 14.475 | 14.564 | 9/10 | 2.5% |
| `model_hydrate` | 10.117 | 10.016 | 9.886 | 8.001 | 7.397 | 7.238 | 7/10 | 8.6% |
| `json_tree` | 3.621 | 4.749 | 3.854 | 5.258 | 3.727 | 3.125 | 0/10 | 55.1% |
| `event_fiber` | 21.174 | 19.963 | 20.844 | 14.133 | 13.060 | 11.183 | 6/10 | 18.4% |
| `gc_churn` | 37.327 | 34.863 | 37.237 | 46.481 | 43.438 | 41.565 | 4/10 | 5.7% |
| `records` | 30.556 | 33.222 | 32.080 | 95.637 | 65.950 | 45.850 | 1/10 | 53.7% |

In the 4.1.0 rotation, `direct` ties YJIT 4.1.0 overall (`1.005×` across all seven workloads; `5.177` vs `5.171 ms` on `ast_eval`) and trims the ZJIT 4.1.0 gap from `1.261×` to `1.149×` (`1.402× → 1.248×` on the six dynamic workloads excluding `records`). In the 4.0.10 rotation, `direct` beats CRuby (`0.769×`), YJIT (`0.954×`), and ZJIT both overall (`0.853×`) and on the six dynamic workloads (`0.985×`), with `ast_eval` at `4.948 ms` against `5.596 ms` YJIT and `6.517 ms` ZJIT. Overall `direct` won 37/70 pairs in 4.1.0 and 32/70 in 4.0.10.

Two honest regressions appeared against `ea01a33`: `json_tree` moved from `3.621` to `3.854 ms` (+6.4%, 0/10 wins in both rotations) despite native coverage rising from 49.6% to 55.1%, because short recursive `SF_OP_CALL_RUBY` calls currently pay the C-helper dispatch boundary on every node; and `records` moved from `30.556` to `32.080 ms` (+5.0%, 1/10 wins in 4.1.0 and 0/10 in 4.0.10) while remaining well ahead of CRuby (`95.637 ms`), YJIT (`65.950 ms`) and ZJIT (`45.850 ms`). `middleware_stack` (9/10 in 4.1.0, 7/10 in 4.0.10) and `model_hydrate` (7/10 in both; native 0.7% → 8.6%) both improved.

The median of seven sampled private process peaks stayed at **1,404 KiB** for `direct` in both rotations (vs `1,408 KiB` previously), compared with `13,160 KiB` for CRuby 4.1.0, `14,556 KiB` for YJIT 4.1.0 and `14,992 KiB` for ZJIT 4.1.0 (`11,480 KiB` for ZJIT 4.0.10).

#### LuaJIT and previous controls

The [primary](../../benchmarks/jit-loop.py) and [object and iterator](../../benchmarks/jit-objects.py) suites ran sequentially against `ea01a33` (`previous`) and OpenResty LuaJIT 2.1.

| Suite | Workloads | Rounds | CPU / previous | CPU / idle | CPU / LuaJIT `-joff` | CPU / LuaJIT `-jon` | Wall / `-jon` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Primary | 4 | 14 | 1.014× | 0.276× | 0.360× | 0.919× | 0.967× |
| Objects | 15 | 10 | 0.998× | 0.218× | 0.224× | 1.138× | 1.133× |
| Iterators | 5 | 10 | 0.994× | 0.162× | 0.298× | 0.779× | 0.842× |

On primary, median CPU measured `6.272 ms` on `numeric_while` (`6.770 ms` `-jon`), `10.861 ms` on `numeric` (`24.277 ms`), `4.727 ms` on `calls` (`7.585 ms`) and `31.807 ms` on `records` (`11.506 ms`, vs `30.406 ms` previous — accounting for the `1.014×` primary ratio). On objects, `object_gc` measured `9.462 ms` vs `9.581 ms` previous and `9.708 ms` `-jon`. On iterators, `enumerable_find` measured `0.467 ms` and `array_map` `0.814 ms`.

#### Storage and correctness

Fixed per-state JIT storage is `64,568 B` (`16,392 B` counters + `48,176 B` metadata/context including `tail[16]` and `unwind[16]`, staying within the 64 KiB `rb_jit_cache` ceiling); the 2-way 128-entry `sf_edges` table (`8,192 B`) allocates lazily only when nested native calls run (`0 B` on non-nested workloads). Outlining cold x86-64 emitter helpers (`emit`/`sf_emit`) kept both JIT Release LTO binaries well below the 600,000 B ceiling.

| Release LTO | Stripped CLI (B) | Unstripped CLI (B) | `.text` / `.rodata` (B) | Usable CRT boot heap (B) | CTests |
| --- | ---: | ---: | ---: | ---: | ---: |
| Plain | 428,880 | 450,496 | 351,481 / 26,500 | 128,512 | 16/16 |
| Direct | 588,688 | 615,296 | 487,291 / 34,452 | 128,528 | 19/19 |
| Direct and templates | 588,688 | 615,296 | 488,699 / 35,572 | 128,528 | 19/19 |

All three profiles closed with zero live CRT blocks and passed all 16 GC pressure recovery injections (`max_step=256`). The non-LTO dual build passed all Core and JIT CTests with active GC poll tracing, including GC polls mid-recursion, exact Ruby backtraces across `SF_OP_TAIL_SELF` and nested `SF_OP_CALL_RUBY`, body-local `RB_NIL` reset on tail re-entry, shape/subclass guards, `Fiber.yield` + redefinition inside nested calls, and tight `heap_limit` deferred JIT release and OOM propagation.

The [differential corpus](../../benchmarks/README.md#reproduce-the-differential-corpus) at seed `0x4747` passed **36,000** distinct programs in both the direct-only and dual-backend Release LTO builds (`loops` 10,000, `calls` 10,000, `iterators` 5,000, `real` 5,000, `allocating` 2,000, `decisions` 2,000 and `nested` 2,000). The new `nested` suite (`sha256=fb8c1d0b4f0a9bb9dd6e0879b0fa9d79f5fdcb9d28d11408fff32674a9439b01`) exercised native execution in `1,924/2,000` direct runs (`5,169` compilations, `300` recompilations, `119,743` inlined calls, `0` aborts) and fell back to interpretation in `copy`. Native coverage in `real` rose from `1,864` to `2,000/5,000`.

The 12-configuration `-Wall -Wextra -Werror` compile matrix passed (`default`, `c11_switch`, `no_fast_fixnum`, `force_wide`, `profile_lookup`, `noshapes` and call caches `0, 1, 2, 4, 8, 16`). Standalone UBSan passed 4/4 Core and JIT CTests plus all 2,000 `nested` corpus programs with active native JIT (`1,924/2,000` native, zero errors). ASan plus UBSan (`detect_leaks=1`) passed 4/4 Core and JIT CTests with zero leaks and zero errors.

### Phase 4.8 class tests and keyword defaults (Linux x86-64)

The clearest gain is in `json_tree`. The new [class tests and keyword defaults](../ARCHITECTURE.md#class-tests-keyword-defaults-and-mixed-arithmetic) let the JIT reach numeric operations in a recursive tree walk. An early version exited on `Float + Integer` when adding a node's depth. Allowing an exactly convertible Fixnum there and counting saved builtin dispatches in the scheduling heuristic raised native coverage to **49.6%** from zero on the previous build. The diagnostic run emitted 3,525 bytes on one 4 KiB page. It still took 19,305 side exits across warmup and timed invocations. Recursive calls and conversion to text still return to the VM.

#### CPU time and controls

Two [engine rotations](../../benchmarks/README.md#compare-cruby-engines-on-linux) ran separately on the same two-core Linux host with GCC 14.2.0 Release LTO. The previous binary is the first Phase 4.8 build (`c508b33`). Idle runs the candidate with native compilation disabled. Plain uses the unchanged interpreter build. Each rotation used ten rounds, two warmups per process and two measured calls for `gc_churn` and `records`, three for each other program. All results passed the checksum checks.

Ratios divide direct time by the named control. Each aggregate is a geometric mean of per-program ratios of medians. The six-program comparison excludes `records`. Host load was high throughout, with one-minute load averages above ten on two CPUs. Compare within each rotation. Wall time includes scheduling delays.

| CRuby | CPU / previous | CPU / idle | CPU / plain | CPU / CRuby | CPU / YJIT | CPU / ZJIT | Six / ZJIT | Wall / previous | Wall / ZJIT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4.0.10 | 0.955× | 0.984× | 0.953× | 0.842× | 1.055× | 0.916× | 1.093× | 0.985× | 1.063× |
| 4.1.0 | 0.950× | 0.969× | 0.983× | 0.938× | 1.146× | 1.261× | 1.402× | 1.077× | 1.345× |

Each row below gives median CPU milliseconds per invocation in the 4.1.0 rotation. Wins count faster CPU times in ten pairs against the previous build. The native column estimates the fraction of VM steps executed in generated code in a separate diagnostic run.

| Workload | Previous | Idle | Direct | CRuby | YJIT | ZJIT | Wins | Native |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `ast_eval` | 12.774 | 11.723 | 12.722 | 10.307 | 6.510 | 4.911 | 4/10 | 0.0% |
| `middleware_stack` | 23.835 | 22.214 | 22.651 | 19.417 | 19.171 | 19.286 | 6/10 | 2.5% |
| `model_hydrate` | 13.155 | 12.560 | 12.971 | 10.343 | 9.396 | 10.064 | 6/10 | 0.7% |
| `json_tree` | 5.953 | 5.802 | 4.533 | 6.111 | 4.337 | 4.018 | 9/10 | 49.6% |
| `event_fiber` | 26.575 | 25.987 | 25.209 | 17.618 | 16.145 | 15.228 | 6/10 | 12.0% |
| `gc_churn` | 55.121 | 55.988 | 57.178 | 57.077 | 54.853 | 55.214 | 3/10 | 0.4% |
| `records` | 36.864 | 40.603 | 36.796 | 110.588 | 76.688 | 55.171 | 4/10 | 50.6% |

`json_tree` won 9/10 CPU pairs in the 4.1.0 rotation and 10/10 in the 4.0.10 rotation. In the latter, direct took 4.772 ms against 6.345 ms previously, 4.486 ms for YJIT and 5.353 ms for ZJIT. Removing `json_tree` gives CPU ratios to the previous build of 0.986× with 4.1.0 and 0.993× with 4.0.10. The other workloads show little consistent change. Overall, direct won 38/70 and 44/70 pairs respectively.

`middleware_stack` compiled 884 bytes and spent 2.5% of VM steps in native code. It remains sensitive to the cost of forwarding calls and building keyword packets. `ast_eval` still emitted no code. Its environment lookup reaches a short successful Hash probe or a recursive call, and the successful path alone falls below the current admission threshold.

The median of seven sampled private process peaks was 1,408 KiB for direct and 15,192 KiB for ZJIT in the 4.1.0 run. With 4.0.10 those numbers were 1,412 KiB and 11,192 KiB. These samples cover the entire process, including runtime libraries and program data. The two runtimes differ in feature coverage.

#### LuaJIT and previous controls

The [primary](../../benchmarks/jit-loop.py) and [object and iterator](../../benchmarks/jit-objects.py) drivers ran sequentially on the same machine against `c508b33` (`previous`) and OpenResty LuaJIT 2.1. Each aggregate is a geometric mean of per-workload ratios of medians; the final column uses elapsed time.

| Suite | Workloads | Rounds | CPU / previous | CPU / idle | CPU / LuaJIT `-joff` | CPU / LuaJIT `-jon` | Wall / `-jon` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Primary | 4 | 14 | 1.003× | 0.274× | 0.362× | 0.899× | 0.832× |
| Objects | 15 | 10 | 1.002× | 0.214× | 0.234× | 1.153× | 1.299× |
| Iterators | 5 | 10 | 1.006× | 0.164× | 0.304× | 0.805× | 0.815× |

All three suites stayed flat in aggregate relative to `c508b33`. On primary, median CPU measured `6.950 ms` on `numeric_while` (`7.004 ms` `-jon`), `11.534 ms` on `numeric` (`27.447 ms`), `5.015 ms` on `calls` (`8.414 ms`) and `36.311 ms` on `records` (`13.826 ms`, `2.626×`). On objects, `object_gc` held at `10.912 ms` vs `10.714 ms` previous, `19.525 ms` idle and `10.826 ms` `-jon`.

#### Storage and correctness

Class-test analysis uses compiler-stack scratch only, and `builtin_sends` occupies existing four-byte padding in `rb_jit_sf_ctx`, leaving fixed per-state JIT storage unchanged at 62,192 bytes (`rb_code` and `rb_jit_loop` unchanged).

| Release LTO | Stripped CLI (B) | Unstripped CLI (B) | `.text` / `.rodata` (B) | Usable CRT boot heap (B) | CTests |
| --- | ---: | ---: | ---: | ---: | ---: |
| Plain | 428,880 | — | — | 126,840 | 16/16 |
| Direct | 580,496 | 606,440 | 486,523 / 33,364 | 126,872 | 19/19 |
| Direct and templates | 584,592 | 610,568 | 487,611 / 34,452 | 126,872 | 19/19 |

All three profiles closed with zero live CRT blocks and passed all 16 GC pressure recovery injections with `max_step=256`. The non-LTO dual build passed all four Core and JIT tests with active GC poll tracing (including missing-keyword Fiber suspension and exception unwinding without replay, and hot `===` redefinition).

The [differential corpus](../../benchmarks/README.md#reproduce-the-differential-corpus) at seed `0x4747` passed 34,000 distinct programs in both the direct-only Release build and the dual-backend Release build (`loops` 10,000, `calls` 10,000, `iterators` 5,000, `real` 5,000, `allocating` 2,000 and `decisions` 2,000). The new `decisions` suite (`sha256=8875ee1b8382bd54c21d5e3c149844f8ae0aba6cf10385bcf8926564805ce6f5`) exercised native execution in 2,000/2,000 direct runs (`3,820` compilations, `0` guards, `0` aborts) and fell back to the interpreter in the template backend. Native coverage in the existing `real` suite (`sha256=3cfc52253e1461ada242197599b1528ba2d8dcda706938c8d7bc43da19b28849`) rose from 864 to 1,864 of 5,000 programs.

The clean 12-configuration `-Wall -Wextra -Werror` matrix passed (`default`, `c11_switch`, `no_fast_fixnum`, `force_wide`, `profile_lookup`, `noshapes` and call caches `0, 1, 2, 4, 8, 16`). Four Core and JIT CTests passed under standalone UBSan and under ASan plus UBSan (`detect_leaks=1`, zero leaks and zero errors), and standalone UBSan also passed all 2,000 `decisions` programs with native execution enabled (`2,000/2,000` native).

### Phase 4.8 allocating loops and CRuby engines (Linux x86-64)

This experiment asks whether late specialization by the interpreter can rescue an already compiled loop. In `object_gc` the first 256 stores grow a ring. The JIT sees an ordinary `[]=` send at backedge 64. Once that same send becomes an in-bounds store, a side exit can request the second version. The new version reaches the reader after the write. The [guards and recovery rules](../ARCHITECTURE.md#adaptive-execution-fact-propagation-and-scalar-replacement) preserve the committed write on a reader miss.

#### Isolating the two changes

A development build with both backends, LTO off and the direct backend selected ran eight alternating, rotating rounds. Each process warmed twice and timed four invocations. Only `rb_jit.c` changed between controls. The controls disabled `sf_reader` admission, the side-exit rebuild condition in `execute_safepoint`, or both. The combined build matched the ordinary development binary byte for byte. Values are median thread CPU milliseconds per invocation.

| Workload | Neither | Recompile only | Reader only | Both |
| --- | ---: | ---: | ---: | ---: |
| `object_gc` | 18.303 | 18.079 | 18.227 | 9.041 |
| Invoice lines | 13.991 | 13.779 | 3.792 | 3.772 |
| Event histogram | 16.277 | 15.967 | 6.215 | 6.253 |

The two extra exploratory cases stay outside all suite means. Invoice lines cycled through four objects and pushed 140,000 results of `@price * @qty + @fee`. The histogram cycled through five events, retained a ring of 128 objects and updated three counters via a field reader for 160,000 iterations. Both reached the reader with the first version. In `object_gc`, the combined version reduced side exits from 18,240 to 33 and inlined 598,250 reads over six invocations. Recompilation alone could not reach a complete backedge. These controls share the same entry and backoff policy.

#### Seven workload comparison

Two independent runs followed the [engine comparison protocol](../../benchmarks/README.md#compare-cruby-engines-on-linux). Each rotated and reversed the order over ten rounds on an Intel Celeron G1840 with GCC 14.2.0 Release LTO builds. Each program ran in a new process with two warmups. We measured two calls for `records` and `gc_churn`, three for the others. Each process checked its result. The Core builds share a prelude. The candidate is `c508b33` on `phase-4-experimental`. The `previous` binary comes from Phase 4.7 at `5281444`. The `ruby-steady` SHA-256 prefixes are `9c72a42ec240` for that baseline and `471b54b4d92e` for this candidate.

CRuby ran from the Linux amd64 binaries in the official Ruby slim-trixie images with gems disabled. We extracted the Ruby layer and selected its matching shared library. The driver checked the active engine in every process and verified runtime file hashes before and after each comparison.

| Version | Ruby revision | amd64 manifest SHA-256 | Loaded library SHA-256 |
| --- | --- | --- | --- |
| 4.0.10 | `a704b7cd95` | `471f41c096504186ddc206c79e79969a60a159cc716279c5efc735e705812d79` | `670ff538010be0676ab1e1edacbc79ac550f8cd064e83f7604236ddb1cf76c4e` |
| 4.1.0 | `149c31e378` | `34634ae92babf107b7f68fb70640ad23c9c8fd01f88f256a362d30c364da08b3` | `827ec1ef1ca66c6a3b2acd62882b14a556504d52d12da18d4ad303eda26ecacd` |

All ratios divide Core direct time by the comparison time. Lower is faster. Each aggregate is a geometric mean of per-workload ratios of median CPU time. The last two columns exclude `records` and show the six workloads under `benchmarks/real`.

| CRuby in rotation | vs 4.7 | vs idle | vs plain | vs CRuby interpreter | vs YJIT | vs ZJIT | Six vs interpreter | Six vs ZJIT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4.0.10 | 0.991× | 1.009× | 1.032× | 0.893× | 1.120× | 0.994× | 1.070× | 1.178× |
| 4.1.0 | 0.987× | 1.000× | 1.022× | 0.913× | 1.142× | 1.306× | 1.082× | 1.451× |

Median thread CPU milliseconds per invocation in the 4.1.0 run follow. The final column estimates Core's native step share with profiling enabled in a separate run.

| Workload | 4.7 | Idle | Direct | CRuby | YJIT | ZJIT | Direct / ZJIT | Native |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `ast_eval` | 9.995 | 9.325 | 9.571 | 8.108 | 4.813 | 3.880 | 2.467× | 0.0% |
| `middleware_stack` | 15.484 | 15.602 | 15.499 | 13.748 | 13.380 | 13.511 | 1.147× | 0.0% |
| `model_hydrate` | 8.991 | 8.825 | 8.900 | 7.312 | 6.750 | 6.452 | 1.379× | 0.1% |
| `json_tree` | 4.748 | 4.580 | 4.689 | 4.929 | 3.357 | 2.937 | 1.597× | 0.0% |
| `event_fiber` | 18.869 | 18.675 | 18.931 | 13.152 | 11.844 | 10.216 | 1.853× | 12.0% |
| `gc_churn` | 31.605 | 29.551 | 30.593 | 42.406 | 39.428 | 37.915 | 0.807× | 0.4% |
| `records` | 29.412 | 32.747 | 29.589 | 89.517 | 61.503 | 42.659 | 0.694× | 50.6% |

Direct won 36 of 70 CPU pairs against Phase 4.7 in each rotation. The small differences in aggregate time do not establish a general speedup. Compilation attempts across the seven diagnostic runs fell from 262 to 148. `ast_eval`, `middleware_stack` and `json_tree` still emitted zero bytes. In the 4.1.0 run `gc_churn` beat ZJIT but remained slower than idle, with just 0.4% native steps.

Direct beat ZJIT on two workloads in both rotations. With 4.0.10, `records` measured 29.767 vs 82.694 ms and `gc_churn` measured 30.195 vs 45.437 ms. Their weight explains why parity with 4.0.10 across seven workloads does not extend to the six dynamic programs. Across all seven the wall-time ratios to ZJIT were 0.996× with 4.0.10 and 1.303× with 4.1.0.

Each memory entry is the median of seven sampled private process peaks in KiB, from separate runs without profiling.

| CRuby in rotation | Plain | Idle | Direct | CRuby interpreter | YJIT | ZJIT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 4.0.10 | 1,208 | 1,284 | 1,408 | 10,248 | 10,788 | 11,168 |
| 4.1.0 | 1,208 | 1,272 | 1,408 | 13,432 | 14,360 | 15,096 |

The samples include startup, runtime libraries' private pages, heap and generated code. Sampling can miss short peaks. CRuby and Core have different feature sets. These figures cannot isolate the memory cost of a compiler.

#### LuaJIT and Phase 4.7 controls

The [primary](../../benchmarks/jit-loop.py) and [object and iterator](../../benchmarks/jit-objects.py) drivers ran sequentially on the same machine. Each row gives geometric means of ratios of median times against the named control. The last column uses elapsed time.

| Suite | Workloads | Rounds | CPU / 4.7 | CPU / idle | CPU / LuaJIT `-joff` | CPU / LuaJIT `-jon` | Wall / `-jon` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Primary | 4 | 14 | 0.989× | 0.267× | 0.356× | 0.910× | 0.909× |
| Objects | 15 | 10 | 0.942× | 0.214× | 0.222× | 1.137× | 1.144× |
| Iterators | 5 | 10 | 0.987× | 0.156× | 0.294× | 0.786× | 0.884× |

`object_gc` accounts for nearly the entire gain on objects. Without it the other 14 workloads averaged 1.000× Phase 4.7. The allocating loop measured **9.176 ms** vs 22.268 ms on 4.7, 16.623 ms on idle and 9.301 ms on LuaJIT `-jon`. Direct won 10/10 pairs against 4.7 and idle, and 8/10 against `-jon`. Its separate diagnostic run recorded one recompilation, 498,537 inlined reader calls and 33 side exits across two warmups and three measured invocations. The live code occupied 925 bytes on one 4 KiB page.

Other allocating loops still need work. `object_new`, `object_init` and `object_init_5` took 8.079, 11.775 and 13.326 ms on direct vs 7.157, 11.093 and 12.569 ms on idle. The primary `records` case took 29.578 ms vs 29.228 ms on 4.7 and 11.045 ms on LuaJIT `-jon`. The primary mean hides this 2.68× gap.

#### Storage and correctness

The native cache is allocated on first use. Its fixed size on Linux x86-64 went from 62,160 to 62,192 bytes including the 16,392-byte site table. Each allocating region uses eight metadata bytes. With one such region on one page, accounted storage is 66,296 bytes, excluding temporary compiler scratch. Cache capacity remains 1,024 sites allocated together. The sizes of `rb_code` and `rb_jit_loop` are unchanged.

| Release LTO | Stripped CLI (B) | Usable CRT boot heap (B) | CTests |
| --- | ---: | ---: | ---: |
| Plain | 428,880 | 126,840 | 16/16 |
| Direct | 576,400 | 126,872 | 19/19 |
| Direct and templates | 580,496 | 126,872 | 19/19 |

All three closed with zero live CRT blocks and passed all 16 recovery injections with `max_step=256`. The non-LTO native tests also compared active GC polls on the allocating reader path under one-page and four-page limits. The [differential corpus](../../benchmarks/README.md#reproduce-the-differential-corpus) at seed `0x4747` passed 32,000 distinct programs in the direct-only build and again with both backends. The 2,000 new cases exercised native execution in all 2,000 direct runs and fell back to the interpreter under the template backend. The direct run recorded 560 recompilations. The generated file's SHA-256 is `6488f65658c1dc93b1be9c9b7c00c459d0582d6bed71062b9becced71f7c6747`.

The `-Wall -Wextra -Werror` checks passed in 12 configurations covering default, C11 switch dispatch, disabled Fixnum specialization, forced wide encoding, VM and lookup profiling, disabled ivar shapes, and call caches of size 0, 1, 2, 4, 8 and 16. Four Core and JIT CTests passed under standalone UBSan and under ASan plus UBSan with leak detection. ASan disables the fast allocator required for native execution. Standalone UBSan also ran all 2,000 allocating programs with native execution enabled.

### Phase 4.7 real dynamic Ruby, adaptive JIT and generational GC (Linux x86-64)

Phase 4.7 (`phase-4-experimental`) adds the six real dynamic Ruby workloads (`benchmarks/real/*.rb`), scalable shapes (4,096 descriptors, 10 inline fields), packed 4 KiB W^X RX arena pages, adaptive retry/backoff with post-invalidation re-warming, compact `rb_jit_fact` type/constant/effect propagation, inline `Hash#small[2]` and `Array#push`/`[]=` x86-64 specialization, bounded local scalar replacement with cold materialization, hot real-Ruby runtime paths (cached core selectors, fast `Integer#to_s`, `Symbol#==`, cached 32-bit String hashes, singleton-leaf invalidation avoidance), and a non-moving generational collector over the existing 32 KiB slabs. All Release LTO measurements ran sequentially on an Intel Celeron G1840 with GCC 14.2.0 (`-O3 -flto`), CRuby 4.0.10 (`--disable-yjit`), OpenResty LuaJIT 2.1.1737090214, and the Phase 4.6 Release binary (`3548f44`) as `previous`.

#### Real dynamic Ruby workloads vs Phase 4.6 and CRuby 4.0.10

The [real workload driver](../../benchmarks/jit-real.py) ran 10 rotating and reversed rounds across five modes: Phase 4.6 direct (`previous`), Phase 4.7 interpreter without JIT (`reference`), Phase 4.7 `idle` and `direct` from one executable, and CRuby 4.0.10 (`--disable-yjit`). Every Core mode and CRuby matched exact checksums; `idle` and `direct` matched exact VM steps on every workload.

Median thread CPU in milliseconds per call (`CLOCK_THREAD_CPUTIME_ID`), paired wins (`direct` < control), peak private RSS (`direct`) and separate diagnostic counters:

| Workload | 4.6 direct | 4.7 ref | 4.7 idle | 4.7 direct | CRuby 4.0.10 | Direct / 4.6 | Direct / CRuby | Native % | Code B | RSS KiB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `ast_eval` | 33.794 | 11.861 | 11.722 | 14.047 | 10.306 | 0.416× (10/10) | 1.363× (0/10) | 0.0% | 0 | 1,404 |
| `middleware_stack` | 33.726 | 18.202 | 19.640 | 20.386 | 21.352 | 0.604× (10/10) | 0.955× (5/10) | 0.0% | 0 | 1,472 |
| `model_hydrate` | 19.541 | 14.875 | 13.323 | 13.018 | 11.596 | 0.666× (10/10) | 1.123× (3/10) | 0.1% | 3,548 | 3,056 |
| `json_tree` | 14.897 | 6.065 | 5.738 | 6.614 | 8.290 | 0.444× (10/10) | 0.798× (10/10) | 0.0% | 0 | 1,348 |
| `event_fiber` | 38.024 | 27.409 | 29.356 | 29.852 | 20.614 | 0.785× (10/10) | 1.448× (0/10) | 18.4% | 4,958 | 1,300 |
| `gc_churn` | 137.684 | 60.762 | 61.059 | 67.304 | 109.587 | 0.489× (10/10) | 0.614× (10/10) | 0.4% | 6,034 | 2,636 |
| `records` | 43.614 | 38.462 | 39.482 | 34.541 | 148.484 | 0.792× (10/10) | 0.233× (10/10) | 53.7% | 6,005 | 1,384 |
| **Geomean (7)** | — | — | — | — | — | **0.582×** | **0.816×** | — | — | — |

Across the seven workloads, Phase 4.7 `direct` is **1.72× faster** than Phase 4.6 (`0.582×`, winning 70/70 pairs) and **1.23× faster** than CRuby 4.0.10 `--disable-yjit` (`0.816×`). Generational GC cut `gc_churn` by 2.05× (`137.684 → 67.304 ms`, `0.614×` CRuby) by promoting its persistent 3,968-node tree into `gc.old`; singleton-leaf invalidation avoidance (`RB_CLASS_SINGLETON_LEAF`) removed 77 JIT retirements on `model_hydrate` (`19.541 → 13.018 ms`). Honestly noting the remaining JIT gap: `direct / idle` measured `1.046×` across the seven workloads (`direct / reference = 1.046×`). `records` wins 10/10 pairs over `idle` (`−12.5%`, `34.541 vs 39.482 ms`) and `model_hydrate` wins 6/10 (`−2.3%`), whereas uncompiled workloads (`ast_eval`, `middleware_stack`, `json_tree`, `0 B` native code) and `gc_churn` (`0.4%` native) still pay minor site-profiling overhead when `RB_JIT=direct` is enabled.

#### Primary LuaJIT comparison (14 rounds)

The [primary comparison](../../benchmarks/README.md#native-loop-comparison-on-linux) ran 14 rotating and reversed rounds comparing Phase 4.7 `reference` (no-JIT interpreter), `idle`, `direct`, and LuaJIT `-joff` / `-jon`. Median thread CPU and wall elapsed time in milliseconds per call:

| Workload | 4.7 ref | 4.7 idle | 4.7 direct | LuaJIT `-joff` | LuaJIT `-jon` | Direct / `-jon` CPU | Wins vs `-jon` | Direct wall | `-jon` wall | Direct RSS KiB | Code B |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 20.989 | 21.488 | 6.701 | 20.653 | 6.829 | 0.981× | 9/14 | 9.053 | 8.152 | 1,116 | 2,333 |
| `numeric` | 88.208 | 93.260 | 11.553 | 69.780 | 27.290 | 0.423× | 14/14 | 16.138 | 33.288 | 1,120 | 2,472 |
| `calls` | 33.096 | 35.215 | 5.277 | 22.207 | 9.032 | 0.584× | 14/14 | 7.726 | 12.325 | 1,124 | 1,381 |
| `records` | 40.968 | 42.104 | 36.578 | 27.597 | 14.680 | 2.492× | 0/14 | 50.666 | 20.774 | 1,384 | 6,005 |
| **Geomean (4)** | — | — | — | — | — | **0.882×** | — | **0.952× `-jon`** | — | — | — |

Thread-CPU geometric mean improved from `0.927×` (Phase 4.6) to **0.882×** LuaJIT `-jon` (`0.361×` `-joff`), and wall-elapsed geometric mean crossed below parity at **0.952×** `-jon` (down from `1.039×`). `records` narrowed from `3.438×` to **2.492×** `-jon`. Across 32 startup pairs (`ruby-core --stats`), `reference` and `idle` medians were `2.951` and `2.675 ms` CPU (`8.634` and `7.517 ms` wall).

#### Objects, iterators, specialization and long workloads

The object and iterator suites ran 10 rotating and reversed rounds each (`jit-objects.py`), and `jit-specialize.py` ran 8 rounds under a 4,096-byte code limit:

- **Iterators (5 workloads):** `direct` reached **0.837×** LuaJIT `-jon` (`0.177×` `idle`, `0.323×` `-joff`; down from `0.881×` in Phase 4.6): `integer_times` `0.787 ms` (`1.373` `-jon`), `range_each` `0.792 ms` (`1.396`), `array_each` `0.799 ms` (`1.432`), `array_map` `0.998 ms` (`1.772`), `enumerable_find` `0.701 ms` (`0.175`).
- **Objects (15 workloads):** `direct` reached `0.235×` `idle`, `0.244×` `-joff`, and `1.219×` `-jon` (`poly_1..8`: `1.129–1.250 ms` vs `1.747–4.323 ms` `-jon`; `object_graph`: `1.111 vs 1.881 ms`). `object_gc` (`27.177 vs 20.183 ms` `idle`, `632 B` compiled) regressed against `idle` due to helper-heavy allocating loop entry and accounts for most of the object-suite gap vs Phase 4.6 (`1.023×`).
- **Specialization (4 KiB limit, 8 rounds):** `cold_arm` `0.854 ms` (`6.229` `idle`, `261 B`), `phase_change` `0.558 ms` (`3.751`, `220 B`), `divisors` `0.838 ms` (`5.691`, `277 B`), `one_page` `0.449 ms` (`2.805`, `288 B` across both loops packed into one 4 KiB arena page with `0` evictions), `numeric_while` `6.688 ms` (`21.556`, `2,333 B`).
- **Long workloads (`benchmarks/long/*.rb` vs CRuby 4.0.10 `--disable-yjit`, exact checksum parity):** `pipeline.rb` (`261690`) `4,172.8 ms` (`5,644.6` `idle`, `3,406.4` CRuby, `1.225×`), `records.rb` (`72853`) `3,445.5 ms` (`6,408.6` `idle`, `8,886.1` CRuby, `0.388×`), `search.rb` (`412303`) `1,678.9 ms` (`4,829.3` `idle`, `1,960.5` CRuby, `0.856×`), `sort.rb` (`425495`) `3,123.9 ms` (`3,534.7` `idle`, `3,905.2` CRuby, `0.800×`) — geometric mean **0.755×** CRuby 4.0.10 (`0.594×` `idle`).

#### Footprint, differential corpus and verification

- **Budgets:** stripped Release LTO CLI measured **`576,400 B`** (`direct`, `<= 600,000 B`) and **`428,880 B`** (`plain`, `<= 450,000 B`); CRT boot heap measured **`126,872 B`** usable (`122,283 B` requested, `<= 192,000 B`, `0` live blocks on close); prelude v2 image remained `8,688 B`; `gc-pressure` passed `16/16` recoveries (`max_step = 256`).
- **Differential corpus (`jit-native-test --corpus`, seed `0x4747`, 30,000 programs, 0 mismatches):**
  - `loops` (10,000, `sha256=8cd1551965806bb8f2424e26c2551961af812d57d6f552ec70f591e23f7b1e41`, `native_cases=9132`, `iterations=3158491`)
  - `calls` (10,000, `sha256=8a02cab0ba2fb81309a0564af1d7cd71b60ca363465a8eff793281f6d35a6285`, `native_cases=8986`, `calls=949289`, `inlined=473356`)
  - `iterators` (5,000, `sha256=cc2f88cb694f31273a52070c2fd332d1fa00bc5f34c7321f35df797fbcae8fe7`, `native_cases=5000`, `iterations=1068331`, `batches=51681`)
  - `real` (5,000, `sha256=3cfc52253e1461ada242197599b1528ba2d8dcda706938c8d7bc43da19b28849`, `native_cases=864`)
- **Sanitizers and compile matrix:** `19/19` Release JIT CTests, `16/16` Release interpreter CTests, `gb_generational` full-heap remembered-set invariant verification, 1,000-cycle dynamic-class/shape `memory_plateau` (`peak <= 16` pages), ASan+UBSan (`-Werror`, 0 leaks / 0 errors / 0 UB), standalone UBSan with `fast_alloc` + GenGC + JIT (0 UB), and all 11 `-Werror` build-mode and cache-size matrix configurations (`templates`, `wide`, `noshapes`, `nofix`, `nothread`, `cache0`, `cache1`, `cache2`, `cache4`, `cache8`, `cache16`) passed.

### Phase 4.7 adaptive execution experiment (Linux x86-64)

This development experiment used the working tree based on `19638d7` with the incremental collection fixes below, GCC 14.2, both emitters, no LTO and the default 1 MiB code limit. Three snapshots of `ruby-steady` isolate the changes. The previous direct backend predates body retries. The retry control adds retries and return accounting. The candidate adds [adaptive pauses](../ARCHITECTURE.md#adaptive-execution-fact-propagation-and-scalar-replacement) and bounds retry delays. Idle runs used the candidate with native execution disabled.

Eight rounds rotated and reversed the order of the four modes. Each cold process measured its first invocation. Each warm process measured two invocations after two warmups. The table reports median thread CPU in milliseconds per invocation. Each percentage is the median of the eight paired CPU changes against the named control, followed by candidate wins.

| Workload | Window | Idle | Previous | Retry control | Candidate | vs previous | vs retry control |
|---|---|---:|---:|---:|---:|---:|---:|
| `records` | Cold | 49.54 | 52.14 | 52.75 | 54.76 | +8.0% (2/8) | +3.0% (2/8) |
| `records` | Warm | 50.62 | 56.54 | 56.61 | 48.53 | −9.0% (8/8) | −11.0% (7/8) |
| `gc_churn` | Cold | 111.06 | 110.49 | 114.06 | 112.32 | +2.7% (4/8) | +1.8% (3/8) |
| `gc_churn` | Warm | 123.37 | 124.35 | 132.20 | 129.50 | +3.6% (3/8) | −3.2% (5/8) |

Separate warm profiles include all four invocations. On `records`, body side exits fell from 545,065 in the retry control to 17,360. Both recorded 274,126 returns, 242 body polls and 2,067,109 helper calls. On `gc_churn`, side exits fell from 88,907 to 2,401. Both workloads retained the same native code size and 8 KiB of executable pages. The drop in partial entries explains lower native coverage. It gave inconsistent CPU gains across windows.

#### Repeat with CPU affinity

The repeat used the same binary hashes and timing windows. Each CPU ran six rounds with all three modes pinned to it in rotating and reversed order. Other applications remained active. All modes matched on checksums, VM instructions, completed collections and GC work in both experiments.

| Workload | Window | Idle (ms) | Previous (ms) | Candidate (ms) | vs previous | vs idle |
|---|---|---:|---:|---:|---:|---:|
| `records` | Cold | 44.83 | 51.08 | 44.91 | −12.1% (11/12) | −0.7% (7/12) |
| `records` | Warm | 51.11 | 53.54 | 51.81 | −2.9% (10/12) | 0.0% (6/12) |
| `gc_churn` | Cold | 105.11 | 104.96 | 102.61 | −0.6% (6/12) | +1.0% (6/12) |
| `gc_churn` | Warm | 110.30 | 116.87 | 113.35 | −1.4% (7/12) | +4.6% (3/12) |

Warm `records` improved against the previous JIT in both runs. Its cold result reversed direction. The data show no consistent advantage over idle. Warm `gc_churn` still costs more CPU than interpretation. Keep the policy experimental and assess the cost of complete paths as well as partial ones.

#### Recovery at one method

An isolated harness ran the `transform` method from [the native tests](../../tests/jit_native.c) with a 4 KiB code budget. Each of 18 rounds used fresh states for the uninterrupted control and the changing input. Each window contained 256 calls. A constructed a four-element Array and added its values. B called another Ruby method on the other branch. After 16 A windows and 8 B windows, the same site returned to A for 24 windows. All three modes agreed on results, VM steps, invocation serials, collections and GC work at every window boundary.

The candidate executed native body instructions in the first window after the switch in all 18 runs. The previous backend first did so in the ninth window. For [timing recovery](PLAN.md#adaptive-jit-research-hypothesis), the baseline was the median of the last 44 windows of the corresponding uninterrupted control. The candidate met the three-window timing test in 18/18 runs, with a median of 3,072 calls through the end of the third qualifying window. The previous backend met it in 15/18 runs, with a median of 2,816 calls among successes. Even the interpreter missed once.

Median total thread CPU for the changing input was 2.94 ms idle, 4.00 ms previous and 4.04 ms candidate. The candidate beat idle in only 2/18 paired runs. The policy restores native execution sooner, but the work estimate can overvalue a complete path. The adaptive hypothesis remains open.

#### Development checks

All 19 CTests passed. The stripped CLI measured 527,248 B. CRT boot used 126,592 usable bytes and released every block at close. GC pressure recovered 16/16 injections with a maximum step of 256 work units. The seven compile configurations passed syntax checks with warnings treated as errors.

Both backends matched the interpreter on the 25,000-program corpus below, 318 allocating cases and 160 additional changing-input programs. The latter mixed branch orders, nil, false, floats, writes through aliases and method redefinition. All 160 ran native bodies in direct mode. A separate comparison of collection work and marking poll positions passed on 314 allocating cases and all 160 changing-input cases. A one-round check of the six real workloads matched CRuby 4.0.10 checksums and matched VM steps, collections and GC work between idle and direct modes. The direct backend still produced no machine code for `ast_eval`, `middleware_stack` or `json_tree`.

### Phase 4.7 incremental collection check (Linux x86-64)

This development check used the experimental working tree based on `19638d7`, GCC 14.2, Release with both JIT emitters, and LTO disabled for [poll tracing](../../benchmarks/README.md#check-incremental-collection-in-allocating-regions). All 19 CTests passed. The stripped CLI measured 523,152 B. CRT boot used 126,592 usable bytes and released every block at close. GC pressure recovered 16/16 injections with a maximum step of 256 work units.

The [differential corpus](../../benchmarks/README.md#reproduce-the-differential-corpus) used seed `0x47` for each suite. Both backends matched the interpreter on 10,000 loops, 10,000 calls and 5,000 iterator programs. The direct backend recorded native work in 23,100 cases and copy-and-patch in 8,117. Copy-and-patch fell back to the interpreter on the calls and iterator suites.

In one check of the six real workloads, the interpreter and direct JIT matched on VM instructions, collections and GC work. CRuby 4.0.10 also agreed on the checksums. The shared `records` workload showed why all three counters matter. Before the correction both modes ran 4,011,002 instructions but completed 63 and 61 collections respectively. After the correction both completed 63 collections and 589,717 work units in every measured run.

Five sequential pairs of `records` used alternating order, two warmups and one measured invocation per process. Median thread CPU [range] was 45.68 [42.45–57.76] ms idle and 52.45 [43.96–64.83] ms direct. Direct won one of five pairs. Elapsed medians were 58.20 [45.93–131.94] and 124.27 [66.36–160.34] ms respectively. Scheduling varied considerably. This check establishes agreement on collector work and leaves performance qualification open.

### Phase 4.6 calls, objects and iterators (Linux x86-64)

Commit `3548f44` consolidates the JIT into [`src/rb_jit.h`](../../src/rb_jit.h), [`src/rb_jit.c`](../../src/rb_jit.c) and [`src/rb_jit_x64.c`](../../src/rb_jit_x64.c) and extends the direct x86-64 backend to guarded object loops, bounded Ruby call graphs with literal blocks and wrapper/yield scheduling, and 32-element transactional iterator batches (`Integer#times`, `Range#each`, `Array#each`, `Array#map`, Ruby `Array` extensions and forwarded `Proc` yields). All four benchmark suites ran sequentially on an Intel Celeron G1840 with GCC 14.2.0 Release LTO and OpenResty LuaJIT 2.1.1737090214.

#### Primary LuaJIT comparison

The [primary comparison](../../benchmarks/README.md#native-loop-comparison-on-linux) ran 14 rotating and reversed rounds across seven modes: the matched Phase 4.6 interpreter without JIT (`reference`), Phase 4.5 direct (`previous`, `b743444`), Phase 4.6 `idle`, `direct` and `copy` from one executable, and LuaJIT `-joff` and `-jon`. Every Core mode checked the shared checksum and matched the exact VM step count.

Median thread CPU in milliseconds per call from `CLOCK_THREAD_CPUTIME_ID`. Ratios use unrounded medians.

| Workload | Reference | Idle | 4.5 direct | 4.6 direct | 4.6 copy | LuaJIT `-joff` | LuaJIT `-jon` | Direct / `-jon` | Wins vs `-jon` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 20.330 | 20.883 | 5.963 | 6.522 | 9.454 | 20.526 | 6.965 | 0.936× | 14/14 |
| `numeric` | 93.340 | 93.827 | 90.877 | 10.932 | 92.290 | 70.586 | 27.475 | 0.398× | 14/14 |
| `calls` | 32.314 | 32.704 | 32.463 | 4.719 | 32.470 | 21.172 | 8.191 | 0.576× | 14/14 |
| `records` | 46.280 | 45.164 | 45.609 | 46.693 | 49.546 | 26.221 | 13.582 | 3.438× | 0/14 |

Across the four primary workloads, Phase 4.6 direct reached a thread-CPU geometric mean of **0.927×** LuaJIT `-jon` (down from `2.486×` in Phase 4.5) and **0.374×** LuaJIT `-joff`. Copy-and-patch remains loop-only (`2.850×` `-jon`). Idle/reference measured `1.005×`. Compared with Phase 4.5 direct, `numeric` fell 88.0% (`90.877 → 10.932 ms`, 14/14 wins) and `calls` fell 85.5% (`32.463 → 4.719 ms`, 14/14 wins). Two limitations remain visible: `records` still produces zero native code (`4` rejected attempts, `3.438×` `-jon`), and `numeric_while` regressed 9.4% relative to Phase 4.5 (`5.963 → 6.522 ms`, 0/14 pairs vs 4.5) while still beating LuaJIT `-jon` in 14/14 CPU pairs.

Median elapsed milliseconds per call and median sampled peak private resident memory in KiB (three separate processes per mode sampling `smaps_rollup` every 5 ms).

| Workload | Direct ms | `-jon` ms | Reference KiB | Idle KiB | Direct KiB | Copy KiB | Native code B | Compile µs |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 11.328 | 11.005 | 860 | 932 | 948 | 952 | 547 | 44.3 |
| `numeric` | 17.067 | 36.430 | 884 | 956 | 980 | 956 | 768 | 55.6 |
| `calls` | 6.449 | 9.160 | 888 | 960 | 976 | 960 | 899 | 57.5 |
| `records` | 61.764 | 17.972 | 1,052 | 1,124 | 1,136 | 1,128 | 0 | 9.9 |

Elapsed geometric mean for direct was **1.039×** `-jon` and **0.395×** `-joff`. Across 32 alternating `ruby-core --stats` startup pairs, reference and idle medians were `2.309` and `2.362 ms` CPU (`6.899` and `6.483 ms` elapsed). In the six-call diagnostic runs, direct executed `99,860` scheduled/wrapped native call transactions (`4,793,280` frames, `65,308,440` steps, `0` aborts, `144,113 B` peak requested heap) in `numeric` and `71,851` transactions (`4,023,656` frames, `27,878,188` steps, `0` aborts, `149,724 B` peak requested heap) in `calls`, each within one `4,096 B` executable page.

On the first call (`--cold`, excluding parsing and Proc setup), direct crossed below idle between 128 and 256 outer iterations on `numeric_while` (`131.23 vs 124.71 µs` at 128; `155.61 vs 224.52 µs` at 256; `6.561 vs 20.462 ms` at 25,000), between 160 and 192 on `numeric` (`641.10 vs 621.96 µs` at 160; `639.36 vs 732.64 µs` at 192; `11.379 vs 92.075 ms` at 25,000), and between 144 and 160 on `calls` (`488.02 vs 447.68 µs` at 144; `529.37 vs 562.78 µs` at 160; `5.063 vs 32.934 ms` at 12,000).

#### Object and iterator workloads

The separate [object and iterator benchmark](../../benchmarks/README.md#objects-and-iterators-on-linux) ran 10 rotating and reversed rounds per suite against idle, Phase 4.5 direct, LuaJIT `-joff` and LuaJIT `-jon`. Median thread CPU in milliseconds per call:

| Object workload | Idle | 4.5 direct | 4.6 direct | LuaJIT `-joff` | LuaJIT `-jon` | Direct / `-jon` | Direct / 4.5 | Code B |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `ivars` | 9.631 | 9.936 | 7.310 | 15.295 | 8.407 | 0.869× | 0.736× | 582 |
| `object_new` | 6.118 | 6.799 | 6.554 | 10.021 | 5.505 | 1.191× | 0.964× | 0 |
| `object_init` | 7.346 | 7.992 | 7.952 | 13.721 | 10.446 | 0.761× | 0.995× | 0 |
| `object_init_5` | 8.584 | 9.536 | 8.895 | 18.095 | 16.381 | 0.543× | 0.933× | 0 |
| `ivar_read` | 8.383 | 10.174 | 1.889 | 5.861 | 0.914 | 2.066× | 0.186× | 431 |
| `ivar_write` | 7.745 | 9.290 | 0.771 | 5.828 | 0.315 | 2.448× | 0.083× | 312 |
| `method_call` | 6.829 | 7.767 | 0.597 | 6.822 | 0.223 | 2.673× | 0.077× | 329 |
| `inheritance` | 6.765 | 7.801 | 0.626 | 10.255 | 0.233 | 2.683× | 0.080× | 329 |
| `super_call` | 13.695 | 15.001 | 0.701 | 10.147 | 0.277 | 2.531× | 0.047× | 348 |
| `poly_1` | 7.377 | 8.395 | 1.073 | 8.420 | 1.719 | 0.625× | 0.128× | 458 |
| `poly_2` | 8.333 | 9.857 | 1.180 | 8.470 | 2.904 | 0.406× | 0.120× | 524 |
| `poly_4` | 9.601 | 10.888 | 1.243 | 8.333 | 3.353 | 0.371× | 0.114× | 632 |
| `poly_8` | 9.681 | 11.185 | 1.263 | 8.469 | 4.285 | 0.295× | 0.113× | 848 |
| `object_gc` | 22.565 | 24.586 | 23.824 | 24.033 | 11.849 | 2.011× | 0.969× | 0 |
| `object_graph` | 10.608 | 11.583 | 1.202 | 13.831 | 1.864 | 0.645× | 0.104× | 404 |

Across all 15 object workloads, direct CPU geometric mean measured **1.023×** LuaJIT `-jon`, **0.205×** `-joff`, **0.234×** idle and **0.208×** Phase 4.5 direct. Constructor-heavy allocation workloads (`object_new`, `object_init`, `object_init_5`, `object_gc`) remain interpreted; guarded polymorphic and graph traversal loops beat `-jon` in 10/10 pairs (`0.645×` down to `0.295×`).

| Iterator workload | Idle | 4.5 direct | 4.6 direct | LuaJIT `-joff` | LuaJIT `-jon` | Direct / `-jon` | Direct / 4.5 | Code B | Batches |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `integer_times` | 3.790 | 3.800 | 0.750 | 2.241 | 1.367 | 0.549× | 0.197× | 167 | 21,528 |
| `range_each` | 3.872 | 3.840 | 0.781 | 2.263 | 1.385 | 0.564× | 0.203× | 167 | 21,529 |
| `array_each` | 3.983 | 3.937 | 0.809 | 2.475 | 1.454 | 0.556× | 0.205× | 175 | 21,528 |
| `array_map` | 5.883 | 5.837 | 1.890 | 4.544 | 1.628 | 1.161× | 0.324× | 183 | 20,156 |
| `enumerable_find` | 6.270 | 66.178 | 0.528 | 1.567 | 0.199 | 2.651× | 0.008× | 171 | 12,300 |

Across the five iterator workloads, direct CPU geometric mean measured **0.881×** LuaJIT `-jon`, **0.350×** `-joff`, **0.185×** idle and **0.116×** Phase 4.5 direct. For `enumerable_find`, removing variadic packet packing for built-in `Array#each` cut interpreter time from `66.178` to `6.270 ms`, and batched native execution cut it further to `0.528 ms` (`171 B` code, `12,300` batches across the diagnostic window).

#### Loop specialization check against Phase 4.5

An eight-round [specialization run](../../benchmarks/README.md#loop-specialization-and-cache-pressure) verified that Phase 4.5's one-page loop heuristics remain intact (median thread CPU in ms per call):

| Workload | Warm idle | Warm 4.5 | Warm 4.6 direct | Warm Δ vs 4.5 | First 4.5 | First 4.6 direct |
|---|---:|---:|---:|---:|---:|---:|
| `cold_arm` | 6.299 | 0.843 | 0.846 | +0.28% (4/8 wins) | 0.880 | 0.937 |
| `phase_change` | 3.607 | 0.526 | 0.558 | +5.95% (1/8 wins) | 0.604 | 0.634 |
| `divisors` | 5.487 | 0.814 | 0.819 | +0.70% (4/8 wins) | 0.917 | 0.920 |
| `one_page` | 2.633 | 0.415 | 0.419 | +1.02% (4/8 wins) | 0.584 | 0.603 |
| `numeric_while` | 20.464 | 5.723 | 6.371 | +11.32% (0/8 wins) | — | — |

#### Code, storage and verification

Release LTO, GCC 14.2.0 on Linux x86-64. Sizes in bytes.

| Build | CLI | Stripped | `.text` | `.rodata` | Requested at boot | Usable CRT boot |
|---|---:|---:|---:|---:|---:|---:|
| Interpreter (`plain`) | 433,472 | 412,496 | 332,606 | 26,468 | 112,776 | 117,360 |
| Direct only (`direct`) | 509,520 | 486,288 | 397,515 | 29,044 | 112,792 | 117,376 |
| Direct and copy (`both`) | 513,648 | 490,384 | 398,603 | 30,164 | 112,792 | 117,376 |

All three builds stayed within the 500,000 B stripped CLI ceiling and 192,000 B usable CRT boot ceiling, closed with zero live CRT blocks, and passed 16/16 GC recovery injections (`588,392–588,408 B` peak, `max_step = 256`). Interpreter passed 16/16 CTests; both JIT builds passed 19/19. All seven `-Wall -Wextra -Werror` compile variants (`default`, `c11_switch`, `no_fast_fixnum`, `cache0`, `cache1`, `force_wide`, `profile_lookup`), all four additional call-cache sizes (`2`, `4`, `8`, `16`), UBSan (`-fsanitize=undefined -fno-sanitize-recover=undefined`, 3/3 JIT CTests) and ASan (3/3 JIT CTests) passed.

Per active JIT state, storage with one executable page is **14,768 B** (`4,104 B` counters + `6,568 B` metadata + `4,096 B` code page), with `15,056 B` temporary stack scratch during compilation (`templates` remains `924 B` in `.rodata`).

#### Differential corpus checks

All **45,054** single-line Ruby programs ran in fresh states under the C interpreter, direct emitter and copy-and-patch emitter (`build/phase46-tools/jit-native-test --corpus`) with zero mismatches in integer result, VM instruction count or invocation serial:

| Suite & seed | Programs | SHA-256 | Direct native cases | Compiled | Native work (backedges / calls / batches) | Aborts / exits |
|---|---:|---|---:|---:|---:|---:|
| `loops` `0x4444` | 10,000 | `74c759e0d4f4977c…` | 8,138 | 11,180 | 2,875,127 backedges | 10,808 side / 15,128 guard |
| `loops` `0x4b15` | 10,000 | `57a35aa3ac75b5d6…` | 8,185 | 11,244 | 2,878,544 backedges | 11,342 side / 15,128 guard |
| `calls` `0x4602` | 10,000 | `73bbc19a41d8efd8…` | 8,981 | 10,000 | 947,120 calls / 472,043 inlined / 685,156 backedges | 5,319 aborts / 5,488 guard |
| `calls` `0x4603` | 10,000 | `36bcacbd6503f934…` | 8,986 | 10,000 | 945,445 calls / 470,325 inlined / 684,378 backedges | 5,301 aborts / 5,418 guard |
| `iterators` `0x4604` | 5,000 | `5169969d1c6b3ee2…` | 4,217 | 4,901 | 49,733 batches | 2,829 aborts |
| Targeted predicates & iterators | 54 | — | 45 | 45 | 496 batches | 22 aborts |

On both 10,000-program loop corpora, copy-and-patch matched direct on every aggregate counter.

### Phase 4.5 specialization and control flow (Linux x86-64)

The [specialization experiment](../../benchmarks/README.md#loop-specialization-and-cache-pressure) compares the direct emitter in `d99062f` with both Phase 4.5 emitters and the same new executable running idle. Each process has a 4,096-byte code budget. Four additional Ruby workloads exercise the new behavior separately from the primary LuaJIT comparison.

Each of 12 rounds rotates or reverses the order of fresh processes. The warmed measurement times five calls after two warmups. A separate measurement times the very first call, including any compilation and replacement. Both exclude parsing and Proc setup. Checksums and VM step counts must match. Three further processes per native mode and window collect diagnostics outside the timed comparison.

#### Branches, divisors and competition for one page

Median warmed thread CPU in milliseconds per call. The last two timing columns disable one pass at a time in the direct emitter. The pair count gives rounds where Phase 4.5 direct used less CPU than Phase 4.4 direct.

| Workload | Idle | 4.4 direct | 4.5 direct | 4.5 copy | Separate guards | No forwarding | Faster pairs |
|---|---:|---:|---:|---:|---:|---:|---:|
| `cold_arm` | 6.066 | 8.078 | 0.837 | 1.043 | 0.848 | 0.826 | 12/12 |
| `phase_change` | 3.574 | 0.603 | 0.511 | 0.783 | 0.513 | 0.513 | 12/12 |
| `divisors` | 5.314 | 6.455 | 0.804 | 1.121 | 0.803 | 0.755 | 12/12 |
| `one_page` | 2.581 | 4.746 | 0.401 | 0.666 | 0.406 | 0.404 | 12/12 |
| `numeric_while` | 20.564 | 5.813 | 5.610 | 8.523 | 5.677 | 7.719 | 10/12 |

Median first-call CPU in milliseconds. The final columns show median completed native backedges on that call. First-call direct CPU fell in 12/12 pairs for each of the four cases.

| Workload | Idle | 4.4 direct | 4.5 direct | 4.5 copy | 4.4 backedges | 4.5 backedges |
|---|---:|---:|---:|---:|---:|---:|
| `cold_arm` | 6.150 | 7.931 | 0.874 | 1.076 | 0 | 249,875 |
| `phase_change` | 3.608 | 3.428 | 0.585 | 0.847 | 117,099 | 249,857 |
| `divisors` | 5.159 | 6.354 | 0.865 | 1.162 | 0 | 249,860 |
| `one_page` | 2.636 | 4.787 | 0.482 | 0.742 | 26 | 248,942 |

- In `cold_arm`, an unreachable raise previously prevented compilation. The direct emitter now publishes 261 bytes and takes one side exit per call for the rare change to the sum. Warm CPU fell 89.64% against 4.4.
- In `phase_change`, first-call CPU fell 82.95% and compilation attempts fell from twelve to two. Four side exits prompted a single expansion to both arms. Warm CPU fell 15.22%.
- In `divisors`, the first change of argument triggered a single replacement. The five divisors shared the same site and the final body occupied 277 bytes. Warm CPU fell 87.55%.
- In `one_page`, the 90-trip loop previously held the only page. The 250,000-trip loop displaced it once. Peak committed code stayed at 4,096 bytes and warm CPU fell 91.56%. The ranking heuristic can still reject useful loops under different contention or compilation costs.

For `numeric_while`, separate entry guards required 12 tests and 707 bytes. The combined version used one test and 547 bytes. The CPU difference was small at 1.18% across the medians, with 8/12 faster pairs. Forwarding 11 intermediate results cut CPU by 27.32% in 12/12 pairs compared with the 599-byte version that disabled forwarding. Its benefit depends on the workload. In `divisors` the version with forwarding used 6.50% more CPU. Compared with 4.4, the direct body shrank from 754 to 547 bytes and warm CPU fell 3.49%. Elapsed time rose from 6.615 to 6.709 ms with six wins in 12 pairs.

Before immediate reentry after an idle GC poll, warmed `phase_change` had regressed 2.68% against 4.4. A separate 24-round comparison of 25 timed calls per window isolated this change. Compared with the earlier 4.5 build, `f680624` cut warmed CPU by 14.53% in `cold_arm`, 16.73% in `phase_change`, 13.62% in `divisors` and 19.21% in `one_page`, winning all 24 pairs for each. Each 64-trip slice still commits its live values and polls the collector.

#### Primary LuaJIT comparison

The [primary comparison](../../benchmarks/README.md#native-loop-comparison-on-linux) ran serially on a Celeron G1840 with GCC 14.2 Release LTO and OpenResty LuaJIT 2.1.1737090214. Twelve rounds rotated and reversed six modes. Each process ran two checked warmups followed by four timed calls for `numeric_while` and `calls`, two for `numeric` and `records`. Idle, direct and copy used the same binary. The reference omitted JIT support. Each Core mode returned the expected checksum and matched the VM step count.

Median thread CPU in milliseconds per call from `CLOCK_THREAD_CPUTIME_ID`. Ratios use unrounded medians.

| Workload | Reference | Idle | Direct | Copy and patch | LuaJIT `-joff` | LuaJIT `-jon` | Direct / `-jon` |
|---|---:|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 19.947 | 20.505 | 5.619 | 8.421 | 20.262 | 6.702 | 0.838× |
| `numeric` | 85.152 | 88.030 | 87.502 | 87.469 | 66.531 | 25.911 | 3.377× |
| `calls` | 29.724 | 30.033 | 30.293 | 30.374 | 19.864 | 7.577 | 3.998× |
| `records` | 37.908 | 40.149 | 39.186 | 39.606 | 23.768 | 11.619 | 3.372× |

The direct emitter used 16.2% less CPU than LuaJIT `-jon` in `numeric_while`, winning 12/12 CPU pairs and 12/12 elapsed pairs. The other three workloads iterate through recursive Ruby calls and blocks. Neither emitter compiled any part of those workloads. Across the four workloads, the direct CPU geometric mean was **2.486×** `-jon` and **0.979×** `-joff`. Copy was 2.759× `-jon`. Idle used 1.033× the CPU of the reference. The target of parity with tracing enabled remains open.

Median elapsed milliseconds per call and median sampled peak private resident memory in KiB. The memory runs were separate, three processes per Core mode with samples every 5 ms. Host scheduling affects elapsed time. Sampling can miss brief memory peaks.

| Workload | Direct ms | `-jon` ms | Reference KiB | Idle KiB | Direct KiB | Copy KiB |
|---|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 6.690 | 8.326 | 864 | 896 | 904 | 904 |
| `numeric` | 132.343 | 31.327 | 888 | 916 | 916 | 912 |
| `calls` | 38.429 | 9.061 | 892 | 920 | 920 | 920 |
| `records` | 48.539 | 13.746 | 1,056 | 1,088 | 1,084 | 1,088 |

Direct elapsed time was 2.670× `-jon` and 1.045× `-joff` by geometric mean. Across 32 alternating `ruby-core --stats` startup pairs the reference and idle medians were 1.538 and 1.496 ms process CPU, 2.598 and 3.067 ms elapsed.

On the first call to `numeric_while`, the direct emitter first crossed below idle between 64 and 80 outer iterations. At those points direct used 71.49 and 76.95 µs of CPU, versus 69.75 and 82.25 µs idle. Copy crossed between 80 and 96 iterations. At 25,000 iterations direct used 5.533 ms, copy 8.396 ms and idle 20.059 ms. The first-call window excludes parsing and Proc setup.

Over six calls, each emitter executed 2,399,936 native backedges and 37,528,372 VM steps with zero guard or overflow exits. Direct and copy published 547 and 721 bytes respectively. Compilation attempts including the rejected outer loop cost 39.81 and 30.81 µs of thread CPU by median across three diagnostic processes. Both reported 132,805 peak requested bytes with one code page.

A second comparison used the direct-only build for ten rounds. Its `numeric_while` median was 5.550 ms of CPU versus 6.677 ms for LuaJIT `-jon`. The four-workload geometric means were 2.468× `-jon` and 0.981× `-joff`.

#### Code and storage

Release LTO, GCC 14.2 on Linux x86-64. Sizes in bytes.

| Build | CLI | Stripped | `.text` | `.rodata` | Requested at boot |
|---|---:|---:|---:|---:|---:|
| Interpreter | 433,808 | 412,496 | 333,246 | 26,276 | 112,155 |
| Direct only | 463,560 | 441,232 | 357,342 | 27,392 | 112,171 |
| Direct and copy | 467,688 | 445,328 | 358,494 | 28,512 | 112,171 |

The reference passed 16/16 CTests and the build with both emitters passed 19/19. Published CRT heap was 116,688 and 116,704 usable bytes respectively. Each recovered 16/16 times under GC pressure and closed with zero live CRT blocks. All seven warning-clean configurations and the additional 2, 4, 8 and 16 entry call caches passed. UBSan exercised the native paths. ASan exercised the interpreter fallback with the fast allocator disabled.

Each active state allocates 4,104 bytes of counters and 6,352 bytes of additional metadata on demand. With one executable page the total charge is 14,552 bytes, up 2,152 bytes from Phase 4.4. No code page is reserved at startup. A replacement releases the original page before mapping its successor. Twelve bytes at the end of each page retain the observed branches.

The temporary compiler workspace occupies 10,168 bytes. In both JIT builds GCC reserves 10,424 stack bytes plus six saved registers in the prologue of `rb_jit_compile`. The workspace is part of that frame. The optional backend has 14 shared stencils including their patch descriptors and padding, a total of 924 bytes of read-only data.

#### Differential checks

The [seeded corpus](../../benchmarks/README.md#reproduce-the-differential-corpus) exercises integer expressions, products after branch joins, changing divisors and nested branches. Each row below represents 10,000 distinct Ruby source lines. Two lines occur in both runs. Each program starts in three fresh states, one for the interpreter and one for each emitter. The comparison checks the returned integer, VM instruction count and invocation serial. A native case completes at least one backedge in generated code.

| Seed | Programs | Native cases per emitter | Native backedges | Published versions | Recompilations | Side exits | Guard exits |
|---|---:|---:|---:|---:|---:|---:|---:|
| `0x4444` | 10,000 | 8,138 | 2,875,127 | 11,180 | 2,195 | 10,808 | 15,128 |
| `0x4b15` | 10,000 | 8,185 | 2,878,544 | 11,244 | 2,218 | 11,342 | 15,128 |

The first corpus has SHA-256 `74c759e0d4f4977cc714bfa7deb9dfcda779217075fce08ddfffbbecd385a69d`. The second has SHA-256 `57a35aa3ac75b5d66d240cee69714b9433ef07a1e5fd9c2398e3a40284d4289a`. All three modes agreed on each result, step count and serial. The two emitters also agreed on the aggregate counts in each run.

In a separate local check, translating the loop bodies and branches to Python 3.13 and evaluating them with Python integers produced the same 20,000 results as the C interpreter. The SHA-256 of the results in seed order, one decimal integer per line with LF endings, was `a8ff7f717a26c453c0c31e8921128a875fa0e53c1fcf970ff55c6af11308baaa`. These checks cover a generated integer subset. General language conformance needs separate evidence.

During development the template backend exited early on large nonnegative dividends even for `% 4`. The integer result was correct, but fewer programs reached native code. A power-of-two stencil and a regression case now cover this boundary.

### Phase 4.4 native integer loops (Linux x86-64)

The [loop comparison](../../benchmarks/README.md#native-loop-comparison-on-linux) ran on a Celeron G1840 with GCC 14.2 Release LTO and LuaJIT 2.1.1737090214. The first experiment used the direct-only build. Ten rounds rotated and reversed five modes. Each fresh process ran two checked warmups and then four calls for `numeric_while` and `calls`, two for `numeric` and `records`. Core results and VM step counts matched across all three Core modes. The reference build omitted JIT support. Idle and direct used the same executable. Diagnostic counters and resident sampling ran separately.

Median thread CPU in milliseconds per call, measured with `CLOCK_THREAD_CPUTIME_ID`. A ratio below one means Core used less CPU.

| Workload | Reference | Idle | Direct | LuaJIT `-joff` | LuaJIT `-jon` | Direct / `-jon` |
|---|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 19.514 | 20.068 | 5.927 | 20.194 | 6.747 | 0.878× |
| `numeric` | 86.994 | 84.712 | 84.153 | 65.964 | 25.241 | 3.334× |
| `calls` | 29.704 | 30.346 | 30.195 | 20.264 | 7.810 | 3.866× |
| `records` | 40.400 | 39.809 | 40.353 | 24.676 | 12.428 | 3.247× |

Only the inner loop of `numeric_while` compiled. It took 70.5% less CPU than idle and beat LuaJIT `-jon` in 10/10 CPU pairs. The other three workloads use recursive Ruby iteration. They generated zero native code. Across all four, direct took 2.462× the CPU of `-jon` and 0.977× that of `-joff` by geometric mean. Idle / reference was 1.002×. The four-workload parity target remains open.

Median elapsed milliseconds per call on this shared host.

| Workload | Reference | Idle | Direct | LuaJIT `-joff` | LuaJIT `-jon` |
|---|---:|---:|---:|---:|---:|
| `numeric_while` | 24.370 | 22.951 | 8.007 | 24.314 | 7.746 |
| `numeric` | 114.828 | 100.055 | 94.208 | 80.654 | 29.685 |
| `calls` | 35.296 | 32.219 | 33.879 | 22.084 | 8.566 |
| `records` | 49.960 | 46.679 | 46.139 | 29.837 | 13.742 |

Core won 5/10 elapsed pairs against `-jon` on `numeric_while`. Its elapsed geometric mean was 2.569× `-jon`. Scheduling noise made the elapsed results less consistent than thread CPU.

#### First call and memory

The first-call experiment kept the same body and varied only the number of outer iterations. At 64 outer iterations the idle and direct medians were 70.71 and 78.30 µs. At 80 they were 82.32 and 75.64 µs. Those two points bracket the observed break-even point on this host. At the full 25,000 iterations they were 19.942 and 5.782 ms. These timings include hotness detection, compilation and publication. Parsing and Proc setup are outside the window. Across three diagnostic processes, median compiler CPU was 28.71 µs including the rejected outer loop. The inner loop completed 2,399,936 native backedges over six calls, with zero guard or overflow exits.

The direct emitter used 754 bytes of one 4,096-byte executable page. One per-state allocation held 4,104 bytes of counters and 4,200 bytes of additional metadata. Total charged storage was 12,400 bytes. The compiler used a further 10,056-byte stack workspace during compilation. There was no upfront code reservation, separate inline-cache allocation or deferred page retirement. The state reported 130,645 peak requested bytes during this diagnostic workload, including the page. The default 1 MiB code ceiling is a limit on actual committed pages.

Median sampled peak private resident KiB from three additional processes per mode, reading `smaps_rollup` at 5 ms intervals.

| Workload | Reference | Idle | Direct |
|---|---:|---:|---:|
| `numeric_while` | 864 | 876 | 892 |
| `numeric` | 888 | 904 | 904 |
| `calls` | 892 | 908 | 912 |
| `records` | 1,060 | 1,072 | 1,072 |

These samples include code and allocator effects and can miss transient peaks. In 32 alternating pairs of `ruby-core --stats`, median process CPU was 1.693 ms for the reference and 1.587 ms for direct-only with execution idle. Median elapsed startup was 3.667 and 3.010 ms. Requested boot bytes were 112,155 and 112,163 respectively. No executable page was committed at startup.

#### Emitter comparison

A second experiment used 12 rounds with both backends in **one executable**. The reference, idle and LuaJIT controls ran in the same rotation. The table gives median CPU milliseconds per call.

| Workload | Reference | Idle | Direct | Copy and patch | LuaJIT `-joff` | LuaJIT `-jon` |
|---|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 19.191 | 19.706 | 5.778 | 8.316 | 19.914 | 6.656 |
| `numeric` | 87.890 | 85.976 | 87.186 | 86.656 | 68.256 | 26.646 |
| `calls` | 31.578 | 31.720 | 31.919 | 31.799 | 21.265 | 8.379 |
| `records` | 46.062 | 44.455 | 45.671 | 45.054 | 25.997 | 12.674 |

On `numeric_while`, direct beat both copy and `-jon` in 12/12 CPU pairs. It used 30.5% less CPU than copy and 13.2% less than `-jon`. The corresponding elapsed medians were 6.753, 9.236 and 7.601 ms, with direct winning 7/12 elapsed pairs against `-jon`. The four-workload CPU geometric means were 2.499× `-jon` for direct and 2.721× for copy. Their elapsed ratios were 2.793× and 2.737×, respectively. Host contention was particularly visible on `records`, where direct used 45.671 ms of CPU over 94.816 ms of elapsed time.

Each emitter handled 37,528,372 VM steps in the six-call diagnostic run, approximately 94% of all steps. The direct region occupied 754 bytes and the template region 878 bytes. Both committed one page and reached 892 KiB median sampled private resident memory, versus 880 KiB idle. Compilation attempts took 33.54 µs for direct and 35.81 µs for copy by median thread CPU. With the first call timed, direct crossed below idle between 96 and 128 outer iterations in this run. The shift from the first experiment illustrates the sensitivity of this short window to host and code layout. The direct emitter is the default in JIT builds based on its lower execution time and smaller generated region.

#### Binary inventory

GCC 14.2 Linux Release LTO, sizes in bytes. The two JIT builds differ only in the template option.

| Build | CLI | Stripped | `.text` | `.rodata` | Template table |
|---|---:|---:|---:|---:|---:|
| Interpreter | 433,808 | 412,496 | 333,246 | 26,276 | 0 |
| Direct only | 455,256 | 433,040 | 348,830 | 27,040 | 0 |
| Direct and copy | 459,384 | 437,136 | 349,918 | 27,776 | 726 |

All 11 stencils, descriptors and row padding occupy 726 bytes of shared read-only data. Including the copy backend increased `.text` by 1,088 bytes and the stripped file by one 4 KiB page. Both JIT builds reserved 10,232 bytes plus six saved registers in the compiler function prologue. The stack workspace above is included in that frame.

The reference and two-emitter CRT measurements both published 116,688 usable bytes at startup, peaked at 126,232 usable bytes and released every block on close. The two-emitter build passed 16/16 GC recovery injections with a 587,683-byte requested peak. These tests measure the runtime and allocator with native execution idle. The separate [native tests](../../tests/jit_native.c) check executable page retirement and stable retained heap across 256 evaluation and collection cycles.

### Phase 4.3 site counters (Linux x86-64)

The [counter comparison](../../benchmarks/README.md#jit-counter-overhead-on-linux) used matching GCC 14.2 Release LTO builds on the Celeron G1840. The reference had `RB_ENABLE_JIT=OFF`. Idle and counting used the same `ON` binary, with only counting setting `RB_JIT_PROFILE=1`. All three modes ran the C executor. This stage used zero compilation CPU, executable pages and temporary compiler storage.

Twelve rounds per workload rotated and reversed process order at nice level 10. Every process checked two warmups, then four invocations for `numeric_while` and `calls`, two for `numeric` and `records`. The first counter allocation was in warmup. Reports came after timing. Values are median thread CPU milliseconds per invocation with observed ranges. The final column isolates counting within the same binary.

| Workload | Reference | Idle | Counting | Counting vs idle |
|---|---:|---:|---:|---:|
| `numeric_while` | 19.70 [19.34–20.18] | 19.99 [19.77–20.69] | 21.78 [21.26–22.76] | +9.0% |
| `numeric` | 86.29 [85.39–87.70] | 88.91 [88.23–90.81] | 92.00 [90.83–96.71] | +3.5% |
| `calls` | 29.76 [29.42–30.67] | 30.09 [29.19–30.96] | 33.02 [32.38–33.83] | +9.7% |
| `records` | 38.21 [36.63–42.64] | 38.32 [36.70–40.74] | 38.86 [37.64–40.56] | +1.4% |

Geometric mean CPU overhead was **1.47%** for idle hooks over the reference, **5.85%** for counting over idle and **7.40%** for counting over the reference. The corresponding elapsed overheads were 2.62%, 4.36% and 7.10%. The host was busy. These diagnostic windows do not establish small speed differences. All 144 timed windows agreed on checksums, VM instructions and collections per workload. GC units matched between idle and counting. In `records` both recorded 1,229,435 units against 1,228,296 for the reference.

No events were dropped. Over all six invocations of each `numeric_while` process, the inner loop had 2,400,000 backedges and the outer loop 150,000. Direct CLI execution identifies lines 10 and 6 respectively. The inner loop is the first 4.4 candidate. Each `calls` process recorded 1,152,000 entries to `bench_affine`, including frameless execution.

Median sampled peak private resident KiB across three extra processes per mode, followed by the peak requested state bytes with counting enabled. Sampling at 5 ms includes private executable and allocator pages and can miss brief peaks.

| Workload | Reference KiB | Idle KiB | Counting KiB | State peak B |
|---|---:|---:|---:|---:|
| `numeric_while` | 860 | 868 | 872 | 122,349 |
| `numeric` | 888 | 896 | 892 | 132,820 |
| `calls` | 896 | 896 | 900 | 138,431 |
| `records` | 1,056 | 1,064 | 1,068 | 324,519 |

Across 32 fresh `--stats` processes per build, median launch-to-exit time was 3.64 ms for the reference and 3.02 ms with hooks built in. Child CPU medians were 1.71 and 1.59 ms. Wall times ranged from 1.72 to 11.30 ms across both builds. The spread precludes a startup speed claim.

| Footprint in bytes | Reference | Hooks built in |
|---|---:|---:|
| CLI unstripped / stripped | 433,808 / 412,496 | 438,096 / 416,592 |
| CLI `.text` / `.rodata` | 333,246 / 26,276 | 336,222 / 26,464 |
| Published requested / usable | 112,155 / 116,688 | 112,163 / 116,688 |
| Startup peak requested / usable | 121,258 / 126,232 | 121,266 / 126,232 |
| Counter table before / after first profiled event | 0 / 0 | 0 / 4,104 |

Separate Release builds without LTO passed 16/16 and 18/18 CTests respectively. Both recorded 16 pressure recoveries and zero live CRT blocks at teardown. Seven warning-clean configurations with profiling support passed the CLI checks and counter tests, including the portable C11 switch and forced WIDE decoder.

### Phase 3 close and JIT baseline (Linux x86-64)

The final Phase 3 executor was B18 (`4ff0a4c`). The first Phase 4 build (`800dcae`) includes the native API, Math and file loading. Both use the C interpreter. On the four primary workloads the geometric mean of the **elapsed** ratios to LuaJIT `-joff` was **1.487×** for B18 and **1.406×** for `800dcae`. The [Core-Fast target](PLAN.md#contract-and-budgets) is 1–1.5×. The aggregate meets that target. Some individual cases remain slower.

The [Linux comparison](../../benchmarks/README.md#luajit-with-and-without-tracing-on-linux) ran eight rounds on an Intel Celeron G1840 with GCC 14.2 Release LTO and OpenResty LuaJIT 2.1.1737090214. Each round ran all four executables or modes serially in fresh processes at nice level 10. Order reversed within each pair and rotated between pairs. The 128 windows used two checked warmups each. Timed windows ran four calls for `numeric_while` and `calls`, two for `numeric` and `records`. Every invocation checked the manifest checksum. Startup, source compilation and setup are outside the windows. Automatic GC and any tracing during timed calls are included.

Median thread CPU milliseconds per invocation, with the full observed range in brackets. Ratios use unrounded medians. The final two columns compare `800dcae` with the indicated LuaJIT mode.

| Workload | B18 | 800dcae | LuaJIT off | LuaJIT on | Core/off | Core/on |
|---|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 19.90 [19.32–20.82] | 19.85 [19.50–20.18] | 20.48 [20.18–21.14] | 6.97 [6.66–7.24] | 0.969× | 2.848× |
| `numeric` | 91.51 [89.53–93.86] | 90.72 [88.12–92.52] | 69.53 [67.02–71.77] | 26.97 [26.09–29.59] | 1.305× | 3.363× |
| `calls` | 32.03 [31.56–32.80] | 31.58 [31.13–32.46] | 21.43 [21.04–22.45] | 8.80 [8.14–8.91] | 1.474× | 3.588× |
| `records` | 46.15 [44.61–54.43] | 46.67 [42.83–51.28] | 27.16 [25.47–29.44] | 13.91 [12.27–15.15] | 1.719× | 3.355× |
| **Geometric mean** | | | | | **1.338×** | **3.277×** |

B18's thread CPU ratios against `-joff` were 0.972×, 1.316×, 1.495× and 1.700× in table order, with a geometric mean of 1.343×. A separate five-round check of `800dcae` using the LuaJIT shared library with tracing disabled gave 1.37×. The largest remaining interpreter gap is `records`. With tracing enabled the largest gap is `calls`.

The host was busy. Elapsed medians for `800dcae` were 36.04, 175.34, 57.05 and 95.71 ms, yielding elapsed ratios of 1.017×, 1.401×, 1.531× and 1.794× to `-joff`. Against `-jon` the elapsed geometric mean was 3.366×. Use these results to size the work ahead. The short windows do not establish a significant speed change between the Core binaries or qualify a Linux paired A/A baseline. LuaJIT can fall back to interpretation with tracing enabled.

The local `800dcae` Release build passed 16/16 CTests, 16/16 GC pressure recoveries and seven warning-clean configuration smoke tests. The CLI measured 433,808 bytes unstripped and 412,496 stripped, including 333,182 bytes of `.text` and 26,276 of `.rodata`. The CRT allocator reported 112,155 requested and 116,688 usable bytes at publication, with startup peaks of 121,258 and 126,232 bytes respectively. Teardown left zero live blocks. JIT memory remains a [design target](PLAN.md#43--jit-design-profiling-and-budgets).

### Object construction and method dispatch (Linux x86-64)

Commit `4ff0a4c` (B18) targets three costs seen in B17 (`d3f523d`). A positional `super` can enter the parent method without materializing an environment. Simple initializers can reserve up to eight inline fields. The weak call cache distributes receiver classes across pairs. The [execution rules](../ARCHITECTURE.md) describe the guards and fallback paths.

The geometric mean of B18/B17 CPU time over the 15 object cases was **0.737×** (-26.3%). Four of the 15 cases vary the number of receiver classes. The four primary workloads had a separate geometric mean of **1.004×**. Both comparisons use eight pairs per workload with alternating binary order.

Both binaries used GCC 14.2, Release and LTO on an Intel Celeron G1840. Each process compiled once and ran two warmups. The table reports medians in milliseconds per invocation using `CLOCK_THREAD_CPUTIME_ID`. Each window included three invocations for `object_new`, `object_init`, `object_init_5`, `object_gc` and `object_graph`, two for `numeric` and `records`, and four for all other workloads. Each invocation checked its result. All processes ran serially.

| Workload | B17 ms | B18 ms | Change | B18 wins |
|---|---:|---:|---:|---:|
| `ivars` | 7.64 | 7.37 | -3.5% | 6/8 |
| `object_new` | 5.12 | 4.62 | -9.7% | 4/8 |
| `object_init` | 7.09 | 7.13 | +0.5% | 3/8 |
| `object_init_5` | 23.85 | 7.35 | -69.2% | 8/8 |
| `ivar_read` | 8.00 | 7.79 | -2.6% | 7/8 |
| `ivar_write` | 6.90 | 7.06 | +2.2% | 0/8 |
| `method_call` | 6.37 | 6.27 | -1.5% | 6/8 |
| `inheritance` | 6.31 | 6.23 | -1.2% | 8/8 |
| `super_call` | 48.17 | 12.46 | -74.1% | 8/8 |
| `poly_1` | 6.84 | 7.03 | +2.7% | 2/8 |
| `poly_2` | 8.91 | 7.70 | -13.6% | 8/8 |
| `poly_4` | 20.04 | 8.56 | -57.3% | 8/8 |
| `poly_8` | 20.05 | 8.55 | -57.4% | 8/8 |
| `object_gc` | 17.64 | 16.85 | -4.5% | 5/8 |
| `object_graph` | 9.37 | 9.21 | -1.7% | 6/8 |
| `numeric_while` | 19.35 | 18.91 | -2.3% | 8/8 |
| `numeric` | 82.14 | 85.27 | +3.8% | 0/8 |
| `calls` | 28.35 | 29.12 | +2.7% | 0/8 |
| `records` | 39.18 | 38.24 | -2.4% | 5/8 |

#### Object workloads across interpreters

A separate eight-round comparison rotated the four engines so that each ran twice in each position. All 480 windows passed independent checksum and order checks. The geometric mean CPU ratios were 0.158× for Core/mruby, 0.775× for Core/CRuby and 0.833× for Core/LuaJIT. These results describe this selection of object workloads on one machine. Small timing gaps can change order across runs.

All three Ruby engines ran the same Ruby sources. LuaJIT used tables with `__index`, colon calls and a metatable chain for inheritance. In `super_call`, Lua names the parent method explicitly while Ruby resolves it dynamically. CRuby ran with YJIT, ZJIT and gems disabled. The measurements exclude startup, compilation and setup and include automatic collection.

| Workload | Core B18 | mruby 4.1.1 | CRuby 4.0.10 | LuaJIT 2.1 `-joff` |
|---|---:|---:|---:|---:|
| `ivars` | 7.36 | 95.78 | 9.28 | 13.46 |
| `object_new` | 5.47 | 116.97 | 5.42 | 8.40 |
| `object_init` | 7.22 | 163.40 | 10.73 | 13.74 |
| `object_init_5` | 7.24 | 168.19 | 11.22 | 17.73 |
| `ivar_read` | 7.90 | 51.67 | 8.91 | 5.64 |
| `ivar_write` | 7.12 | 45.97 | 12.01 | 5.59 |
| `method_call` | 6.24 | 22.85 | 6.56 | 6.42 |
| `inheritance` | 6.18 | 22.73 | 6.38 | 10.04 |
| `super_call` | 12.51 | 34.62 | 11.42 | 9.95 |
| `poly_1` | 6.90 | 31.72 | 9.55 | 7.98 |
| `poly_2` | 7.63 | 33.55 | 13.72 | 7.93 |
| `poly_4` | 8.51 | 34.18 | 13.10 | 8.01 |
| `poly_8` | 8.38 | 34.04 | 13.08 | 8.07 |
| `object_gc` | 16.90 | 79.35 | 23.19 | 20.00 |
| `object_graph` | 9.21 | 28.13 | 9.51 | 11.48 |

`ivars` uses the [30,000-object workload](../../benchmarks/ivars.rb). Construction retains 40,000 distinct instances in an array and samples three positions in each initialized batch. The read and write loops perform 800,000 field accesses each. Method calls and the four polymorphic cases perform 120,000 calls each. The latter cycle through eight instances at one site with one, two, four or eight classes. Churn creates 100,000 objects while retaining the most recent 256. The graph workload traverses a 1,024-node cycle 128 times.

#### Checks and costs

B18 won all eight pairs for `super_call`, `object_init_5`, `poly_4` and `poly_8`. The `object_gc` median fell by 4.5% after preserving the primary slot for the first receiver. The single-class `poly_1` median rose by 2.7%. Existing field writes rose by 2.2%, `numeric` by 3.8% and `calls` by 2.7%. All eight pairs favored B17 in the last three cases.

In a separate ten-pair control, a call to a named inherited method took 9.74 ms and an explicit `super` took 12.56 ms. Both made two method calls per iteration. The median collection count per invocation of `super_call` fell from 91 in B17 to zero in B18. A separate instrumented invocation recorded 120,000 positive allocator calls in B17 and zero in B18. On `poly_8`, the lookup observer recorded 180,000 collisions in B17 and zero in B18. These counts come from the instrumented paths, which disable quickening.

The separate five-pair iterator check showed a 5.9% slowdown for `array_each` (five losses) and a 3.1% improvement for `array_map` (three wins). The seven container and iterator cases averaged 1.26× LuaJIT `-joff` geometrically.

The Release build passed 13 CTests, including 16/16 pressure recoveries. The ASan build passed six CTests. UBSan covered the fast dispatch and object model suites. Seven warning-clean configurations ran the same object smoke test. The CLI measured 414,800 bytes before stripping and 395,648 bytes after stripping, including 319,521 bytes of `.text` and 25,524 of `.rodata`. The allocator provided 107,368 usable bytes for 103,223 requested at boot and reported zero live blocks at teardown.

### Active GC budgets and signed Fixnum leaves (Linux x86-64)

Commit `d3f523d` (B17) extends the default allocator's 64-unit sweep minimum to all active phases. The trigger stays at 1.0× live bytes and each automatic step still has a 256-unit cap. Small pure Fixnum methods can divide negative inputs or take their remainder by supported positive powers of two. Stack-block calls check for exhausted invocation serials before growing the stack.

#### Four interpreters

On an Intel Celeron G1840, the four [primary workloads](../../benchmarks/workloads.json) took **5.20× as much CPU time in mruby and 2.03× as much in CRuby** as in Ruby Core. Core took **1.31× as much as LuaJIT**. These are geometric means of per-workload ratios.

The time columns report median thread CPU milliseconds per invocation over five rounds. The engine order rotated between rounds. Only one engine ran at a time. Each process compiled and prepared its input once, warmed up twice and timed two calls for `numeric` and `records` or four for every other workload. All 220 windows checked the expected results, including warmups. Each driver read `CLOCK_THREAD_CPUTIME_ID` in its own process. The Ruby interpreters ran the same Ruby sources. CRuby ran without gems or JIT. LuaJIT 2.1.1737090214 ran equivalent Lua sources with `jit.status()` checked off.

| Workload | Core B17 | mruby 4.1.1 | CRuby 4.0.10 | LuaJIT 2.1 `-joff` | Core / LuaJIT |
|---|---:|---:|---:|---:|---:|
| `numeric_while` | 20.25 | 206.39 | 43.88 | 20.38 | 0.99× |
| `numeric` | 85.54 | 396.78 | 151.46 | 64.17 | 1.33× |
| `calls` | 28.64 | 110.10 | 47.18 | 19.95 | 1.44× |
| `records` | 36.72 | 148.02 | 99.24 | 23.53 | 1.56× |
| `array_rw` | 8.80 | 68.98 | 20.35 | 7.10 | 1.24× |
| `array_push_pop` | 3.15 | 29.24 | 11.37 | 3.59 | 0.88× |
| `array_each` | 7.24 | 56.86 | 19.96 | 5.13 | 1.41× |
| `array_map` | 2.38 | 41.84 | 8.45 | 2.07 | 1.15× |
| `integer_times` | 7.25 | 46.95 | 16.92 | 5.11 | 1.42× |
| `range_each` | 7.18 | 46.83 | 19.75 | 5.11 | 1.41× |
| `hash_each` | 3.46 | 30.10 | 9.90 | 2.71 | 1.27× |

For the four Array workloads, the Core / LuaJIT geometric mean was 1.15×. For all seven collection and iterator workloads it was 1.24×. These cases compare Ruby collection methods and blocks with Lua loops and tables. Across all eleven, mruby took 7.20× and CRuby 2.52× Core's time, while Core took 1.27× LuaJIT's time. The overall mean gives equal weight to every case, including several similar loops. The `numeric_while` gap was under 1%.

#### Paired comparison with B16

The frozen B16 binary (`f148ceb`) and B17 used GCC 14.2 Release with LTO. The driver alternated which binary ran first in successive pairs. The table reports medians in CPU milliseconds and the percentage change between medians. The five-pair checks used four invocations for `calls` and `numeric_while`, two for the other short workloads and one for `pipeline` and `sort`. Both long workloads split at `checksum = 0`, leaving input preparation outside the timed body. The 20-pair checks used eight invocations per window. Each process warmed up twice.

| Workload | Pairs | B16 ms | B17 ms | Change | B17 wins |
|---|---:|---:|---:|---:|---:|
| `numeric_while` | 5 | 19.32 | 19.24 | −0.38% | 3 |
| `numeric` | 5 | 82.49 | 81.62 | −1.05% | 4 |
| `calls` | 5 | 29.03 | 28.86 | −0.59% | 3 |
| `records` | 5 | 41.04 | 36.64 | −10.71% | 5 |
| `ivars` | 5 | 7.91 | 7.05 | −10.84% | 5 |
| `wide` | 5 | 3.79 | 3.73 | −1.54% | 2 |
| `leaves` | 5 | 6.02 | 5.95 | −1.16% | 4 |
| `pipeline` | 5 | 4825.66 | 4365.50 | −9.54% | 5 |
| `sort` | 5 | 1453.09 | 1363.80 | −6.14% | 5 |
| `records` | 20 | 41.23 | 37.68 | −8.60% | 20 |
| `calls` | 20 | 28.47 | 28.49 | +0.08% | 13 |
| `numeric_while` | 20 | 19.27 | 19.30 | +0.16% | 9 |

A separate five-pair check on the seven iterator workloads found changes from −2.5% (`hash_each`) to +1.1% (`array_each` and `array_push_pop`). The four Array medians rose by 0.5% to 1.1%.

The median within-pair change in the longer `records` run was −9.20%. In a separate six-invocation run, both builds returned 165370 and executed 4,011,002 VM instructions per invocation. Collections rose from 325 to 434 and total GC work rose from 2,942,878 to 3,692,680 units. Two diagnostic SIGPROF runs at 1,000 and 1,703 µs attributed 248 of 577 samples to `vm_run_loop`, 52 to `rb_quick_push_ruby_blk` and 33 to `rb_gc_step`. Timing used the uninstrumented driver.

#### GC work and pauses

Two non-LTO observer builds differed only in the tracing minimum. Both kept the 64-unit sweep minimum. Over 15 alternating pairs of 65,536 polls, the higher minimum reduced peak bytes from **720,791 to 564,087**, shortened the longest gap between completed cycles from 1,808 to 1,345 polls and increased completed cycles from 38 to 53. Both passed all 16 recovery injections and kept the largest step at 256 units.

| Wall time per call, median of run percentiles | 8 units | 64 units |
|---|---:|---:|
| Whole poll p95 | 0.228 µs | 0.409 µs |
| Whole poll p99 | 0.744 µs | 0.927 µs |
| Active step p95 | 0.663 µs | 1.346 µs |
| Active step p99 | 1.502 µs | 3.128 µs |

These elapsed times include host scheduling delays. The median active-step p99 more than doubled even though cycles finished in fewer polls. A preliminary seven-round sweep of minimum budgets from 8 through 256 found higher active p99 times at 96 units and above.

#### Signed division and remainder

A separate arithmetic check uses `div8(x)` and `rem8(x)` methods whose bodies are `x / 8` and `x % 8`. A loop starts its accumulator at 1,000,000,000 and adds `(i / 8) + (i % 8) + div8(i) + rem8(i)` once for each consecutive integer. With five alternating pairs of four invocations, inputs −50,000 through −1 went from 15.66 to 5.78 ms (−63.12%, 5/5 wins, checksum 687,800,000). The control with inputs 0 through 49,999 went from 2.92 to 2.96 ms (+1.24%, 1/5 wins, checksum 1,312,800,000). In a longer control with 20 pairs of 40 calls per window, the positive-input medians were 2.8886 and 2.8940 ms (+0.19%, 3/20 wins). The median within-pair change was +0.65%. Only the pure leaf executor gained a new path for negative operands.

The stripped CLI measured 391,552 bytes. Boot heap measured 103,223 requested and 107,368 usable bytes with zero blocks live after close. All 13 Release tests, six AddressSanitizer tests and seven strict-warning build variants passed. A targeted UndefinedBehaviorSanitizer build instrumented the three modified runtime files and passed the dispatch, GC budget and signed arithmetic checks. The fast dispatch suite ran 129 cases in each of three modes covering default allocation, moving allocation and GC stress.

### Short strings, small Hash writes and incremental sweep (Linux x86-64)

Commit `f148ceb` (B16) specializes allocation of Hash and String objects, shares the short concatenation path, and separates inline Hash writes from table growth. With the default slab allocator, automatic polls that start in sweep now budget at least 64 units. The cycle trigger remains at 1.0× live bytes and the cap stays at 256 units. These measurements cover the changes together.

The frozen B15 binary (`83ae1e0`) and B16 used the same GCC 14.2 Release build with LTO. The paired columns report median CPU milliseconds per invocation over five alternating A/B and B/A rounds. Each process warmed up twice and measured four invocations for `numeric_while` and `calls`, two for `numeric` and `records`. The percentage compares medians. Wins count faster B16 rounds. The last three columns come from a separate five-round run against OpenResty LuaJIT 2.1 with `jit.off()`. Both drivers checked the shared checksums and used `CLOCK_THREAD_CPUTIME_ID`.

| Workload | B15 ms | B16 ms | Change | Wins | B16 vs LJ ms | LuaJIT `-joff` ms | B16 / LJ |
|---|---:|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 19.85 | 20.01 | +0.80% | 0/5 | 19.77 | 20.24 | 0.98× |
| `numeric` | 85.54 | 86.07 | +0.63% | 2/5 | 85.26 | 67.19 | 1.27× |
| `calls` | 30.72 | 30.28 | −1.42% | 5/5 | 29.97 | 20.88 | 1.44× |
| `records` | 54.99 | 49.96 | −9.16% | 5/5 | 56.59 | 26.86 | 2.11× |

The four-workload geometric mean was **1.39× LuaJIT `-joff`**. To check the spread in `records`, a separate run alternated order over 20 pairs with eight invocations per timed window. The medians were **60.78 ms for B15 and 55.31 ms for B16** (−8.99%). The median within-pair change was −7.99% and B16 won 20/20 pairs.

The same 20-pair check on `numeric_while` confirmed a small regression from 19.74 to 19.94 ms (+0.98%, 4/20 wins). The `records` timings varied between windows. The 2.11× LuaJIT ratio uses both medians from the LuaJIT comparison.

The Array and iterator check used five alternating pairs of four invocations each with the same inputs as B15.

| Workload | B15 ms | B16 ms | Change | Wins | LuaJIT `-joff` ms | B16 / LJ |
|---|---:|---:|---:|---:|---:|---:|
| `array_rw` | 9.31 | 9.12 | −2.0% | 5/5 | 7.46 | 1.22× |
| `array_push_pop` | 3.44 | 3.32 | −3.3% | 5/5 | 3.78 | 0.88× |
| `array_each` | 7.78 | 7.73 | −0.7% | 4/5 | 5.43 | 1.42× |
| `array_map` | 3.16 | 2.87 | −9.3% | 5/5 | 2.50 | 1.15× |
| `integer_times` | 7.81 | 7.64 | −2.2% | 3/5 | 5.35 | 1.43× |
| `range_each` | 7.96 | 7.89 | −0.8% | 3/5 | 5.38 | 1.47× |
| `hash_each` | 3.80 | 3.72 | −2.2% | 4/5 | 2.88 | 1.29× |

The geometric mean was 1.15× for the four Array cases and 1.25× for all seven.

Two `records` SIGPROF windows at 1,000 and 1,703 µs attributed 314 of 884 samples to `vm_run_loop`, 163 to `rb_gc_step`, 26 to `rb_hash_get_quick`, 19 to `rb_hash_set_quick` and 17 to `rb_string_add_quick`. Sampling used the diagnostic driver. The workload timing tables use the uninstrumented Release executable. A separate six-invocation check returned checksum 165370 and counted 4,011,002 VM instructions per invocation.

The stripped CLI measured 391,552 bytes. Boot heap measured 103,223 requested and 107,368 usable bytes with zero live blocks after close. GC pressure completed 16/16 recoveries with a 720,791-byte peak and a maximum step of 256 units.

A separate pressure experiment compared two non-LTO observer builds of B16 that differed only in the sweep minimum. Across 15 alternating pairs, increasing the minimum from 8 to 64 reduced the peak from 778,743 to 720,791 bytes and the longest gap between completed collections from 2,057 to 1,808 polls. Both completed all 16 recovery injections. The median of the per-run 99th percentiles for whole polls went from 1.991 to 1.912 µs, with the larger budget faster in only 8/15 pairs. The 95th percentile for active steps rose from 1.32 to 1.46 µs. These wall times include host scheduling delays.

### Array operations and iterator frame reuse (Linux x86-64)

Commit `83ae1e0` on `phase-3` reuses the block frame on normal iterator returns and specializes the common in-bounds Array paths. The baseline is the frozen `8369f06` executable (B14). The candidate (B15) and baseline use GCC 14.2 Release with LTO. Timings are medians of five rounds in milliseconds per warmed invocation, using `CLOCK_THREAD_CPUTIME_ID`. Core order alternates A/B and B/A. The percentage compares the two medians. Wins count strictly faster candidate rounds. Both VMs check the checksum after each invocation and warm up twice. LuaJIT is the local OpenResty 2.1 shared library (Debian package 2.1.0+openresty20250117-2) with `jit.off()` and a check that the JIT is inactive.

The local `arr_iter_bench.py` harness times four invocations per round. Array read/write, each, Integer and Range traverse 1,024 items 200 times. Map produces 100 arrays of 1,024 elements. Push/pop fills and empties 256 entries 400 times. Hash walks 256 integer pairs 400 times. These are equivalent checksummed loops with different dispatch costs. Core executes Ruby blocks while Lua uses loops or `pairs`.

| Workload | B14 ms | B15 ms | Change | Wins | LuaJIT `-joff` ms | B15 / LJ |
|---|---:|---:|---:|---:|---:|---:|
| `array_rw` | 9.84 | 9.31 | −5.4% | 5/5 | 7.50 | 1.24× |
| `array_push_pop` | 3.91 | 3.44 | −12.1% | 5/5 | 3.80 | 0.90× |
| `array_each` | 10.36 | 7.83 | −24.4% | 5/5 | 5.49 | 1.43× |
| `array_map` | 4.58 | 2.81 | −38.6% | 5/5 | 2.51 | 1.12× |
| `integer_times` | 10.48 | 7.52 | −28.2% | 5/5 | 5.21 | 1.44× |
| `range_each` | 11.19 | 8.02 | −28.3% | 5/5 | 5.25 | 1.53× |
| `hash_each` | 6.68 | 3.66 | −45.2% | 5/5 | 2.87 | 1.27× |

The geometric mean of Core / LuaJIT ratios was **1.16× for the four Array workloads** and **1.26× across all seven**. Ratios use unrounded times. Below 1.00× means less CPU time for Core.

The four primary workloads use [the shared manifest](../../benchmarks/workloads.json). Each round measures four invocations for `numeric_while` and `calls`, two for `numeric` and `records`. The Lua comparison runs in a separate five-round window, so the B15 columns can differ.

| Workload | B14 ms | B15 ms | Change | Wins | B15 vs LJ ms | LuaJIT `-joff` ms | B15 / LJ |
|---|---:|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 20.21 | 19.99 | −1.13% | 5/5 | 19.91 | 20.52 | 0.97× |
| `numeric` | 89.05 | 87.85 | −1.35% | 5/5 | 85.53 | 66.16 | 1.29× |
| `calls` | 31.48 | 31.77 | +0.92% | 2/5 | 31.23 | 20.75 | 1.51× |
| `records` | 56.24 | 54.73 | −2.68% | 4/5 | 57.59 | 25.96 | 2.22× |

The primary geometric mean was **1.43× LuaJIT `-joff`**. The largest remaining gap was `records`. Its paired B15 observations ranged from 51.30 to 58.06 ms. Small differences between medians need cautious interpretation.

The five-pair `calls` result changed sign between windows on the same binary (−0.79% and +0.92%). A separate 20-pair check alternating order with eight invocations per timed run gave **31.117 ms for B14 and 31.116 ms for B15** (10 wins each). Treat the difference as a tie. In the B15 executable GCC kept the register base in `%r15` across the leaf probe. GNU objdump with `--no-show-raw-insn` showed 706 references to `%rsp` inside `vm_run_loop`, compared with 680 for B14. A GDB check on an eight-element map followed by each counted 16 calls to `vm_iter_advance`, two to `rb_fast_push_sblock` and two to `vm_iter_next`.

Two diagnostic SIGPROF windows at 1,000 and 1,703 µs used the separate `ruby-steady-sample` driver. In `records`, 139 of 978 samples resolved directly to `rb_gc_step`, including 75 at the sweep loop's prefetch line. Another 49 resolved to `rb_string_add_quick` and 35 to `rb_hash_get_quick` or `rb_hash_set_quick`. Sampling identifies regions to investigate and cannot isolate the cost of a single instruction. The block-forwarding helper `rb_quick_push_ruby_blk` accounted for 109 of 791 samples in `calls` and 153 of 840 in `numeric`.

The stripped CLI measured **391,552 bytes**. Published boot heap was **103,223 requested / 107,368 usable bytes** and close released all blocks. The 8,522-byte prelude passed snapshot verification. All 13 Release CTests passed, including 16 recovery injections in `gc-pressure` (778,743-byte peak). The sanitizer test build passed its six CTests. Seven `-Wall -Wextra -Werror` configurations compiled and ran Array, Hash and recursive iteration checks (default, C11 switch dispatch, fast Fixnum disabled, cache sizes 0 and 1, forced WIDE and VM/lookup profiling).

### Direct-call pipeline, pure Fixnum leaf execution, chained returns and `GET` fusion (Linux x86-64)

Commit `8369f06` on `phase-3` attacks the call, return, and outer-local bottlenecks identified by SIGPROF and x86-64 disassembly after `94f0eee`:

- **Split leaf-friendly call pushers, padded `init_regs`, and `fast_alloc` cold stack growth.** Splits `rb_quick_push_ruby` into dedicated `rb_quick_push_ruby_plain` (zero block logic) and `rb_quick_push_ruby_blk` (single `rb_is_sblock` check), passes `caller` directly to `rb_fast_push_proc_call` (single `+2` serial bump, no `imul $152`), pads `code->init_regs` by `+3` slots (freeing the exact padded size) so the 32-byte `memcpy` loop needs no tail fixup, pre-computes `simple_arity`, `seed_pc`, and `leaf_insns` in existing `rb_code` padding (`sizeof(rb_code)` unchanged at `184 B`), and reserves stack capacity inside the `_cold` push helpers under `s->fast_alloc` so deep recursive `sblock` calls grow past 16 frames without materializing `sblock`s or clearing `RB_F_LAZY_ENV` on outer blocks.
- **Single-flag fast exit/return (`RB_F_FAST_EXIT`, `RB_F_FAST_RETURN`) and chained `OP_FINISH` popping.** Replaces multi-field caller/callee checks and out-of-line `cref` comparisons in `L_abc_finish` with two frame bits (cleared in `rb_frame_environment` and `visibility` changes) and pops consecutive `OP_FINISH` frames in a tight loop after a normal return without ever popping frames before completion (preserving exact backtraces, `RB_F_CONSTRUCT`, `vm_steps`, and poll boundaries).
- **Frame-elided pure Fixnum leaf execution (`vm_exec_fix_leaf`).** Small sealed methods (`<= 6` post-seed instructions, `<= 16` regs, `<= 4` args, no handlers/`seed_self`/`C_ARGMAP`) whose body quickens strictly to Fixnum arithmetic/comparisons, depth-0 `OP_GET`, `OP_MOVE`, and `OP_FINISH` execute in a zero-push stack-local register array without pushing `rb_frame`, consuming the exact invocation serial and `cd` steps and falling back before mutation on any non-Fixnum operand, overflow, or epoch change.
- **Back-to-back `OP_GET; OP_GET` fusion, depth-2/3 inline outer reads, and `sblock`-first `ARG_CONVERT`.** Fuses consecutive compact `OP_GET` pairs (both depth-0 and `RB_F_LIVE_OUTER` depth-1) in one dispatch, handles depth-2/3 `owner->env` reads inline in `L_abc_get` (eliminating `vm_get_outer_slow` in `calls`), checks `rb_is_sblock(value)` first with `*pc == h + 1` in `L_abc_arg_convert`, removes cold-jump layout inversions in `L_q_send_ruby`/`L_q_send_proc`, and tunes automatic GC threshold from `live * 2` to `1.0× live` (fitting `live + nursery` inside the 256 KB L2 cache and restoring 16/16 recovery injections in `gc-pressure` with peak down from 1.26 MB to 779 KB).

Five-round exact `CLOCK_THREAD_CPUTIME_ID` measurements on Linux x86-64 (GCC 14.2.0 Release `ruby-steady` vs `94f0eee` paired A/B and vs OpenResty `libluajit-5.1.so.2` `jit.off()`):

| Workload | Paired `94f0eee` ms | Paired `8369f06` ms | Δ vs `94f0eee` (5/5 pairs) | `8369f06` ms (vs LJ) | LuaJIT `-joff` ms | `8369f06` / LJ |
|---|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 19.93 | **20.15** | +1.09% | 20.08 | 20.43 | **0.98×** |
| `numeric` | 101.43 | **88.47** | **−12.78%** | 87.00 | 66.89 | **1.30×** |
| `calls` | 39.70 | **31.20** | **−21.41%** | 31.02 | 20.83 | **1.49×** |
| `records` | 61.97 | **59.24** | **−4.40%** | 60.46 | 27.96 | **2.16×** *(host `sys_ms` load)* |
| **Geomean (4) / LJ** | — | — | — | — | 1.00× | **1.42×** |

Local Release CLI occupies **387,456 stripped bytes** (within the 500,000 B Core-Fast ceiling); published boot heap (`memory-crt`) is **103,135 requested and 107,264 usable bytes** (within the 192,000 B Core-Fast ceiling, 0 live blocks on close); v2 prelude remains **8,522 bytes**. `vm_run_loop` is 8,006 instructions (`680` `%rsp` refs). All 13 CTests (including `gc-pressure` 16/16 recoveries and new `mix`/`deep_span`/`TailCtor` regression cases in `tests/fast_cases.inc`) and all seven compile-flag variants (`default`, strict C11 `RB_THREADED_DISPATCH=0`, `RB_FAST_FIXNUM=0`, `RB_CALL_CACHE_SIZE=0/1`, `RB_CODE_FORCE_WIDE=1`, and `RB_PROFILE_VM`+`RB_MEASURE_LOOKUP` with `-Wall -Wextra -Werror`) passed.

### Direct quickening, L2-paced slabs, inline small Hash and `init_regs` call pipeline (Linux x86-64)

Three targeted rounds on `phase-3` (`5bc285f`, `bb03f76`, `94f0eee`) attack the remaining gaps against OpenResty LuaJIT 2.1 (`jit.off()`, hand-written x86-64 Assembly interpreter) on the four shared `benchmarks/lua_compare/` workloads using identical Linux `CLOCK_THREAD_CPUTIME_ID` thread-CPU measurement:

1. **Direct quickened Fixnum ops, fused compare-branch, fast div/mod, inline loops and batched steps (`5bc285f`).** Snapshots compact words into `code->orig_words` at source seal (zero boot-heap or execution-time allocation) so quickened `RB_Q_FIX_*` ops pack `(dst, left, right)` directly in one word without chasing `code->metadata`, merges `RB_Q_NIL_NEQ`/`RB_Q_INT_NEQ` → `RB_Q_OBJ_NEQ`, and adds five super-opcodes (`RB_Q_FIX_LT_BF`, `RB_Q_FIX_GT_BF`, `RB_Q_FIX_MOD_POW2`, `RB_Q_FIX_DIV_POW2`, and Lemire `fastmod_u32` `RB_Q_FIX_MOD_K` in a zero-overhead union inside `rb_site_ic`). Inlines `OP_LOOP_ENTER`/`OP_LOOP_LEAVE` and batches `s->instructions` via `cd_base` + `VM_FLUSH_STEPS()`.
2. **Adaptive L2 GC pacing, 32 KB slabs, inline 2-entry `rb_hash` and direct quickened leaves (`bb03f76`).** Tracks `s->gc.threshold = live * 2` (clamped to `[4096, heap_limit / 4]`, fitting inside the host's 256 KB L2 cache; `rb_collect` resets to `live / 4`), replaces per-object `malloc` pools with contiguous 32 KB `rb_slab` arenas + `RB_PREFETCH`, adds `RB_GC_FAST_FREE` header flag with register-buffered sweep accounting, replaces unconditional `VM_POLL_SOON()` on allocations with `VM_POLL_ALLOC()`, packs `site.args` directly into quickened Array/Hash/Float/Object leaves, adds dedicated 4-arg `rb_hash_get_quick`/`rb_hash_set_quick`/`rb_hash_key_quick` and `rb_string_add_quick`, and embeds `rb_name_pair small[2]` inside `rb_hash` (`104 B`, promoting to `rb_table` lazily on > 2 keys, non-canonical keys, or iteration/rehash), cutting `records` GC cycles from 150 to 28 per run (−81.3%) and eliminating 32,000 `rb_table` allocations per run.
3. **Pre-seeded `init_regs` frame setup, `active_quick_epoch`, and lean 6-arg call pipeline (`94f0eee`).** Pre-builds `code->init_regs` at source seal for simple methods/blocks so `simple_frame` initializes `[argc..nslot)` with 32-byte `memcpy` chunks instead of `RB_NIL` fill + constant bytecode decoding (outlining the stress/fallback path), replaces the 6-condition `vm_quick_bit` check with single-compare `s->active_quick_epoch` (using `UINT64_MAX` as a disabled sentinel), reorders `enum rb_gc_phase` so `rb_gc_marking(s)` is a single `phase >= RB_GC_ROOTS` check, trims `rb_quick_push_ruby` from 9 arguments (3 stack spills) to 6 register arguments passing `caller` directly (eliminating `imul $152` on push, return, and `break_home` copy), outlines cold `b > 2` outer-local paths in `OP_GET`/`OP_SET` while keeping depth-1/depth-2 inline, and removes the redundant `pc[-1]` load in `L_abc_arg_convert`.

Five-round paired medians on the same quiet Linux x86-64 host (GCC 14.2.0 Release `ruby-steady` vs `libluajit-5.1.so.2` `jit.off()`, exact `CLOCK_THREAD_CPUTIME_ID` ms/iter):

| Workload | `62a407b` ms | `5bc285f` ms | `bb03f76` ms | `94f0eee` ms | LuaJIT `-joff` ms | `94f0eee` / LJ | Δ (`62a407b → 94f0eee`) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `numeric_while` | 30.09 | 19.19 | 19.16 | **19.12** | 19.75 | **0.97×** | **−36.5%** |
| `numeric` | 132.39 | 117.10 | 112.02 | **93.31** | 60.04 | **1.55×** | **−29.5%** |
| `calls` | 47.89 | 42.72 | 43.69 | **36.13** | 18.79 | **1.92×** | **−24.6%** |
| `records` | 67.65 | 68.65 | 43.56 | **40.48** | 22.61 | **1.79×** | **−40.2%** |
| **Geomean (4) / LJ** | **2.25×** | **1.90×** | **1.69×** | **1.51×** | 1.00× | **1.51×** | **−32.9%** |

`vm_run_loop` stays at 6,234 instructions (`465` `%rsp` refs, down from `550` at `5bc285f`). Local Release CLI occupies **375,168 stripped bytes** (within the 500,000 B Core-Fast ceiling); published boot heap (`memory-crt`) is unchanged at **97,335 requested and 101,248 usable bytes** (v2 prelude unchanged at 8,522 bytes). All 13 CTests (passing in 7.20 s, including `qmath`/`qcmp` and `small_h` regression cases in `tests/fast_cases.inc`) and all seven compile-flag variants (`-Wall -Wextra -Werror`) passed.

### Core C iterators, multi-arg `sblock`s and prelude cleanup (Linux x86-64)

Commit `62a407b` on `phase-3` moves the remaining fundamental core iterators (`Integer#times`, `Integer#succ`/`next`, `Range#each` integer fast path, `Array#map`/`collect`, and `Hash#each`/`each_pair`/`each_key`/`each_value`) into C on the same zero-allocation `rb_sblock` + in-loop `vm_iter_next` engine as `Array#each`, extends `RB_CODE_SIMPLE_PARAMETERS` to pure positional multi-arg blocks (`C_DECOMPOSE` / `OP_AUTOSPLIT` skipping PC 0 via `seed_start` when `argc != 1`, so `Hash#each { |k, v| ... }` elides `[k, v]` pair-array allocation while preserving single-arg and `{ |x,| }` destructuring), and removes `prelude/array.rb`, `prelude/integer.rb`, and five internal `__core_*__` primitives (leaving `prelude/range.rb` with a private `__range_each_general__` helper registered via `__core_register_range_each__` and removed from lookup).

`vm_run_loop` codegen stays compact at 25,455 bytes (`sub $0xb8, %rsp`, 83 distinct `jmp *` sites, 436 `%rsp` refs vs 438 in `25dbd42`). On the local iterator workloads (GCC 14.2.0 Release `ruby-steady` thread CPU ms/iter vs local `mruby 3.3.0` and OpenResty LuaJIT 2.1.0 `jit.off()`):

| Workload | `25dbd42` ms | `62a407b` ms | Δ CPU | GC (`25dbd42 → 62a407b`) | mruby 3.3.0 ms | LuaJIT `-joff` ms | Core/mruby 3.3 | Core/LJ `-joff` |
|---|---:|---:|---:|---|---:|---:|---:|---:|
| `hash_each` (`\|k, v\|`) | 116.61 | 14.50 | **−87.6%** | `1,085 → 3` | 48.87 | 1.87 | 0.30× | 7.75× |
| `hash_each_val` | 38.77 | 10.80 | **−72.2%** | `5 → 3` | 54.16 | 1.40 | 0.20× | 7.71× |
| `array_map` | 42.30 | 13.28 | **−68.6%** | `152 → 31` | 90.52 | 4.39 | 0.15× | 3.03× |
| `range_each` | 38.84 | 14.19 | **−63.5%** | `0 → 0` | 33.46 | 1.36 | 0.42× | 10.43× |
| `integer_times` | 41.41 | 23.32 | **−43.7%** | `0 → 0` | 57.31 | 2.26 | 0.41× | 10.32× |
| `array_each` | 37.26 | 39.63 | +6.4% | `4 → 4` | 122.57 | 8.09 | 0.32× | 4.90× |

On a quiet local pass of the seven primary/secondary workloads (max wall/CPU `1.00–1.04`, identical `vm_run_loop` machine code to `62a407b`), deltas against `25dbd42` were `leaves` −4.38%, `records` −2.72%, `numeric` −1.86%, `calls` −1.34%, `wide` +0.51%, `numeric_while` +2.12%, and `ivars` +4.86% (re-check on quiet hosted runner once CI billing resumes).

Local Release CLI occupies 358,784 stripped bytes (`.text` 346,048, `.data` 3,248; within the 500,000 B Core-Fast ceiling). Published boot heap (`memory-crt`) shrank to **97,335 requested and 101,248 usable bytes** (−2,832 usable bytes vs `25dbd42`); the regenerated v2 prelude shrank from 9,959 B to **8,522 bytes** (−14.4%). All 13 CTests (including the `iter_core` suite covering `times`, redefined `Integer#<`, Bignum/endless `Range#each`, `Array#map`, `Hash#each` pair/single/trailing-comma/lambda arity, `succ`/`next`, and hidden `__range_each_general__`), standalone `gnu11 -Wall -Wextra -Werror`, and all seven build-flag variants passed.

Commit `6a0382b` additionally upgraded the hosted benchmark reference in [`.github/workflows/benchmark.yml`](../../.github/workflows/benchmark.yml) and [`benchmarks/README.md`](../../benchmarks/README.md) from `mruby 3.3.0` (`32279e4128`) to **`mruby 4.1.1`** (`350774d833c2f44dd3af5b128180e070443ee165`, checking out the Prism submodule and building via `rake -m` with CRuby 3.4.1; 11/11 benchmark harness unit tests passing). Future hosted interpreter comparisons will report against `mruby 4.1.1` alongside CRuby 3.4.1.

### Hash avalanche, `Array#each` sblocks, prelude primitives and register pinning (Linux x86-64)

Follow-up `25dbd42` on `phase-3` addresses two container bottlenecks and prelude dogfooding uncovered after `8214f79`, while pinning all six hot VM state values in callee-saved x86-64 registers:

- **64-bit Murmur3 hash finalizer (`rb_hash_finalize`) and `RB_Q_HASH_DELETE`.** The previous FNV-multiply `mix()` left low bucket bits nearly constant for Symbols (1,024 Symbols hashing to 1 bucket) and stride-3 Fixnums (20,000 keys hitting 217/32,768 buckets, 98.0 expected probes). Switching `rb_hash_symbol_code`, `rb_hash_fixnum_code`, and `rb_hash_string_code` to a 1-multiply Murmur3 finalizer restores ideal bucket distribution (~1.2–1.5 expected probes, 0 collisions on `records`'s 8-key table), adds Fixnum keys to the `used <= 2` fast pointer check, and quickens `Hash#delete` via `vm_hash_delete_quick`.
- **Zero-allocation `sblock` `Array#each` and fast prelude `OP_PRIMITIVE`.** `code_can_borrow_block` now allows the 15 non-escaping prelude `OP_PRIMITIVE` selectors (granting `RB_CODE_BLOCK_BORROW` to `Array#map`, `Integer#times`, `Range#each`, and `Enumerable#*`), `vm_fast_primitive` executes hot prelude intrinsics without exiting `vm_run_loop`, and `B_EACH` borrows `sblock` via `fast_array_each` + `vm_each_next` (keeping its `RB_F_BUILTIN` frame and continuation cursor intact for `Fiber` suspension and `g1_acceptance_test`).
- **Callee-saved `regs` pinning (`L_q_fallback`).** Reloading `h` from `pc[-1]` on cold fallbacks removed `h`'s live range across function calls, freeing `%r12` so GCC pins `(s, pc, regs, code, r, cd)` in `(%rbx, %r12, %r15, %r13, %r14, %rbp)`. `vm_run_loop` shrank from 25,564 B to 25,375 B (83 distinct `jmp *` sites) and stack spill moves dropped from 549 to 414 (−24.6%).

Local GCC 14.2.0 Release interleaved 5-round medians (`ruby-steady` thread CPU time, `25dbd42` vs `8214f79`):

| Workload | `8214f79` CPU ms | `25dbd42` CPU ms | Δ CPU | Max wall/CPU |
|---|---:|---:|---:|---:|
| `numeric` | 440.63 | 443.82 | +0.73% | 1.09 |
| `numeric_while` | 95.09 | 93.34 | −1.84% | 1.02 |
| `calls` | 159.58 | 156.74 | −1.78% | 1.05 |
| `records` | 275.78 | 269.67 | −2.21% | 1.05 |
| `ivars` | 47.92 | 46.82 | −2.30% | 1.24 |
| `wide` | 12.58 | 12.48 | −0.80% | 1.01 |
| `leaves` | 22.05 | 22.17 | +0.56% | 1.02 |

Dedicated `{}` / `[]` container and `prelude/*.rb` workloads (local thread CPU ms/iter, 5 timed iterations after 2 warmups; `mruby 3.3.0` exact child CPU time via `getrusage`; OpenResty LuaJIT 2.1.0 `jit.off()` `os.clock()`):

| Workload | `8214f79` ms | `25dbd42` ms | Δ CPU | mruby 3.3.0 ms | LuaJIT `-joff` ms | Core/mruby | Core/LJ `-joff` |
|---|---:|---:|---:|---:|---:|---:|---:|
| `array_rw` | 32.67 | 32.19 | −1.5% | 92.29 | 13.02 | 0.35× | 2.47× |
| `array_push_pop` | 9.49 | 9.48 | −0.1% | 27.76 | 5.82 | 0.34× | 1.63× |
| `array_each` | 146.69 | 37.57 | −74.4% | 121.54 | 7.86 | 0.31× | 4.78× |
| `hash_sym_rw` | 16.60 | 14.52 | −12.5% | 38.94 | 4.16 | 0.37× | 3.49× |
| `hash_int_grow` (5-rd med) | 17.36 | 7.07 | −59.3% | 8.73 | 4.41 | 0.81× | 1.60× |
| `hash_str_mix` | 28.43 | 13.38 | −52.9% | 31.36 | 2.89 | 0.43× | 4.63× |
| `integer_times` (prelude) | 56.08 | 41.36 | −26.2% | 57.45 | 2.29 | 0.72× | 18.02× |
| `array_map` (prelude) | 80.79 | 41.50 | −48.6% | 89.41 | 4.16 | 0.46× | 9.97× |
| `range_each` (prelude) | 69.05 | 39.31 | −43.1% | 34.11 | 1.37 | 1.15× | 28.80× |

Local Release CLI occupies 354,688 stripped bytes (`.text` 340,045, `.data` 3,248; within the 500,000 B Core-Fast ceiling). Published boot heap (`memory-crt`) is 100,092 requested and 104,080 usable bytes (within the 192,000 B Core-Fast ceiling); v2 prelude remains 9,959 bytes. All 13 CTests (including new `RB_Q_HASH_DELETE`, `B_EACH`, and prelude `FAST_CASE` regression suites), standalone `gnu11 -Wall -Wextra -Werror`, and all seven build-flag variants passed. Hosted GitHub Actions measurement is pending runner billing availability.

### Direct-threaded executor, quickening, stack blocks and CRuby 3.4.1 sweep (Linux x86-64)

Across eight GitHub-verified commits (`6983661` through `8214f79`, all with 8/8 native CI green and max wall/CPU `1.00` on hosted Linux x86-64), Ruby Core moved from ~1.36× CRuby 3.4.1 (JIT off) to a **7/7 clean sweep beating CRuby 3.4.1 on both GCC and Clang 18**:

| Stage / Commit | Key changes | Hosted benchmark run | Stripped CLI (B) | Headline paired Δ CPU |
|---|---|---|---:|---|
| `6983661` | 256-entry direct-threaded loop, cached direct-local fast paths | [51744911446](https://github.com/anaesthetic-dev/librubycore/actions/runs/51744911446) | 317,656 | `numeric_while` −17.47%, `numeric` −16.54%, `calls` −14.34% |
| `f02f771` | In-place Fixnum opcode quickening, inline `ivar_cache` | [51747228334](https://github.com/anaesthetic-dev/librubycore/actions/runs/51747228334) | 321,752 | `numeric_while` −45.76%, `numeric` −18.47%, `calls` −11.83% |
| `1f5ba65` | Zero-alloc `rb_sblock` + `RB_CODE_BLOCK_BORROW` | [51750636002](https://github.com/anaesthetic-dev/librubycore/actions/runs/51750636002) | 325,848 | `calls` −30.50%, `numeric` −23.57% |
| `a47fd04` | Monomorphic `RB_Q_SEND_RUBY`/`PROC` and scalar leaf quickening | [51753818530](https://github.com/anaesthetic-dev/librubycore/actions/runs/51753818530) | 338,136 | `leaves` −69.02%, `ivars` −12.41%, `numeric_while` −9.81% |
| `60610a4` | Sweep-persistent quickening, `ivar_set_cache`, small-object freelist | [51756315949](https://github.com/anaesthetic-dev/librubycore/actions/runs/51756315949) | 342,232 | `ivars` −11.99%, `records` −10.87% |
| `2036314` | Lazy block `cref`, `WIDE16` Fixnum quickening, Release LTO, `RB_POOL_CAP=4096` | [51760084054](https://github.com/anaesthetic-dev/librubycore/actions/runs/51760084054) | 354,520 | `wide` −28.99%, `records` −26.93% |
| `d320287` | Per-opcode `__LINE__` BTB isolation, `RB_Q_CLASS_NEW`, inline sweep/pools, 8B String hash | [GCC 51766161013](https://github.com/anaesthetic-dev/librubycore/actions/runs/51766161013) · [Clang 51766278296](https://github.com/anaesthetic-dev/librubycore/actions/runs/51766278296) | 362,712 (GCC) / 379,328 (Clang) | `ivars` −17.92%, `wide` −13.66%, `records` −13.32%, `leaves` −5.27% |
| `8214f79` | `RB_ALWAYS_INLINE` frame/hash/GC helpers, constant-size zeroing, isolated `VM_ENTER_FRAME` | [GCC 51800441891](https://github.com/anaesthetic-dev/librubycore/actions/runs/51800441891) · [Clang 51800446427](https://github.com/anaesthetic-dev/librubycore/actions/runs/51800446427) | 375,000 (GCC) / 391,616 (Clang) | `calls` −7.40%, `records` −6.50%, `numeric` −5.39%, `wide` −2.60%, `ivars` −2.03%, `leaves` −2.01% |

Six balanced hosted rounds at `8214f79` ([Native CI 8/8 green](https://github.com/anaesthetic-dev/librubycore/actions/runs/51800441884)) against mruby 3.3.0 and CRuby 3.4.1 (JIT off):

| Workload | GCC Core ms | GCC / mruby | GCC / CRuby | Clang 18 Core ms | Clang / mruby | Clang / CRuby |
|---|---:|---:|---:|---:|---:|---:|
| `numeric` | 66.63 | 0.346× | **0.643×** | 69.14 | 0.248× | **0.692×** |
| `numeric_while` | 17.42 | 0.191× | **0.355×** | 16.69 | 0.128× | **0.558×** |
| `calls` | 23.42 | 0.442× | **0.716×** | 24.45 | 0.311× | **0.846×** |
| `records` | 32.68 | 0.540× | **0.716×** | 33.12 | 0.408× | **0.716×** |
| `ivars` | 6.62 | 0.426× | **0.935×** | 6.30 | 0.297× | **0.894×** |
| `wide` | 2.09 | 0.277× | **0.829×** | 2.03 | 0.201× | **0.813×** |
| `leaves` | 3.33 | 0.234× | **0.349×** | 3.30 | 0.153× | **0.391×** |
| **Geomean (7)** | — | **0.330×** | **0.605×** | — | **0.233×** | **0.682×** |

Local comparison of `8214f79` against OpenResty LuaJIT 2.1.0 (`jit.off()`) on the four shared `benchmarks/lua_compare/` workloads measured `1.59×` (`numeric_while`), `2.25×` (`numeric`), `2.56×` (`calls`), and `3.60×` (`records`), for a **2.40×** geometric mean against LuaJIT's hand-written x86-64 Assembly interpreter.

### Cache-line packing, fast sweep, reload polls and SET-to-GET folding (Linux x86-64)

The [four hosted pairs for `d17a494`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51720150422) measured −23.12% CPU on `ivars`, −10.44% on `records`, −7.12% on `numeric`, −5.54% on `calls`, −0.76% on `leaves`, −0.58% on `wide` and +5.10% on `numeric_while` against `7698b03` (max wall/CPU 1.00; stripped GitHub CLI unchanged at 305,368 bytes). Across the six interpreter rounds, Core reached ~0.71× mruby 3.3.0 and ~1.36× CRuby 3.4.1 without JIT (`numeric_while` 0.961× CRuby, `records` 1.295× CRuby / 1.011× mruby, `leaves` 1.312×, `numeric` 1.462×, `ivars` 1.462×, `wide` 1.474×, `calls` 1.661×). All three Windows CI jobs (`cl`, `gcc`, `clang/asan`, including `win64-slice-diff`) passed.

This change restores branched `op < RB_I_AD` decoding in `vm_run_loop` (removing the extra serial `cmov` dependency chain that slowed `numeric_while`), packs `rb_call_cache`'s site-hit fields into its first 64 bytes with `selector` at offset 64 (skipping `constants[site.selector]` and `cache->selector` loads on sealed site hits in `vm_run_loop` and `rb_fast_send_site`), runs the frame-entry poll directly at `reload_frame` with `countdown = 65` (`2` in stress) to preserve exact 0/64/128 poll boundaries without taking the countdown branch on frame reload, outlines `fast_construct` and `publish_frame_mark` to reduce `rb_fast_send_site` register pressure, inlines `OP_HASH` in `vm_run_loop`, adds `rb_eql_string_fast` and removes redundant entry zeroing in `rb_hash_leaf`, inlines bufferless dead-object frees in `RB_GC_SWEEP`, caches `RB_ENV_CAPTURED` in `rb_capture_environment`, and forwards `OP_SET` temporaries directly into an immediately following single-use `OP_GET` (cutting `numeric` by 400,000 VM steps from 17,403,465 to 17,003,465).

All seven GCC 14.2.0 Release profiles pass checksums (`ruby-steady-profile` SHA-256 prefix `c4663a683e03`). Local CLI is 303,624 bytes unstripped and 285,056 bytes stripped (`.text` 220,618, `.rodata` 26,469). Published boot memory remains 96,700 requested bytes; prelude remains 9,959 bytes. All 13 CTests, 98 fast dispatch cases (including constant-cache invalidation and `OP_SET -> OP_GET` with `Binding#eval`), 41 examples, direct `cc` bootstrap and all seven `-Werror -pedantic -c` flag variants passed.

### Constant/init/shape caches, incremental table GC and branchless decode (Linux x86-64)

The [four hosted pairs for `7698b03`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51716803928) measured −8.95% CPU on `wide`, −6.48% on `leaves`, −4.97% on `numeric_while`, −4.36% on `records`, −3.77% on `calls`, −2.11% on `numeric` and +1.04% on `ivars` against `a17b9f7` (max wall/CPU 1.00; stripped GitHub CLI 305,368 bytes). Across the six interpreter rounds, Core beat mruby 3.3.0 on six of seven workloads (`numeric_while` 0.418×, `wide` 0.426×, `numeric` 0.736×, `ivars` 0.845×, `leaves` 0.855×, `calls` 0.971×; `records` 1.071×). Native CI flagged `win64-slice-diff` on Windows because `slice-reference` links `rb_gc_observer` against the uninstrumented `librubycore.a` archive and expected idle `phase=0` polls.

This change exposes `rb_gc_observed` from `rb_gc.c` (1 under `RB_MEASURE_GC`, 0 otherwise) so observer targets observe every idle poll while shipping binaries keep the inline idle check; decodes compact ABC/AD instructions branchlessly inside `vm_run_loop`; adds Fixnum `&`/`|`/`^` to `fixnum_arith` (lifting `leaves` `fast_hits` from 210,001 to 240,001); adds 16-entry `const_cache` for `OP_CONSTANT` and 8-entry `init_cache` for `fast_construct` (cleared in `rb_call_cache_clear`); adds O(1) `child_hint` and per-cycle `mark_epoch` in `rb_shape`'s existing padding; extends `rb_gc_step`'s `RB_T_TABLE` batching to incremental small-budget scanning for shaped, pair and hash tables; skips zero-fill of uninitialized inline Hash/shaped payloads; trims `simple_frame` to six register arguments; inlines `push_method_fast` into `rb_fast_send_site`; and checks `RB_ARGS_TEXT` inside `rb_leaf_call` instead of a separate cross-TU call.

All seven GCC 14.2.0 Release profiles pass checksums with matching VM step and GC work unit counts (`ruby-steady-profile` SHA-256 prefix `9424f82fa365`). Local CLI is 303,592 bytes unstripped and 285,056 bytes stripped (`.text` 219,987, `.rodata` 26,469). Published boot memory is 96,700 requested bytes; prelude remains 9,959 bytes. All 13 CTests and all seven `-Werror -pedantic -c` flag variants passed.

### Batched GC steps, inline idle polls and shaped ivar reads (Linux x86-64)

The [four hosted pairs for `a17b9f7`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51713829447) measured −10.03% CPU on `ivars`, −1.98% on `calls`, −1.94% on `numeric`, +0.25% on `records`, +2.02% on `numeric_while`, +2.39% on `leaves` and +6.10% on `wide` against `95043b8` (stripped GitHub CLI 301,272 bytes). Across the six interpreter rounds, Core reached 0.435× mruby / 0.937× CRuby 3.4.1 (JIT off) on `numeric_while`, 0.831× / 1.289× on `leaves`, 1.127× / 1.483× on `records`, 0.790× / 1.538× on `numeric`, 0.531× / 1.558× on `wide`, 1.033× / 1.738× on `calls` and 0.841× / 1.813× on `ivars` (~0.75× mruby, ~1.45× CRuby geomean). The Win64 slice CI build flagged `vm_ivar_set_step` as an unused function under `-DRB_WIN64_SLICE`.

This change guards `vm_ivar_set_step` under `#if !defined(RB_WIN64_SLICE) && !defined(RB_COUNT_SLICE)`, removes `RB_NOINLINE` from `vm_run_loop` to restore the Step 2 `wide`/`numeric_while`/`leaves` layout, adds `rb_object_alloc` so embedded String allocations skip zeroing payload bytes, batches `rb_gc_step` inner loops across `SWEEP`, `RECOVERY`, `ROOTS`, `REMARK` and type-specialized `MARK` (with out-of-line `shade_gray`, `shade_symbol`, `shade_values` and `edge` fallback to limit `.text` growth), checks the idle GC poll threshold inline in `vm_run_loop` (outside `RB_MEASURE_GC`), and inlines the shaped table scan in `OP_IVAR_GET`.

All seven GCC 14.2.0 Release profiles retain identical checksums, VM steps, collection counts and GC work units (`ruby-steady-profile` SHA-256 prefix `990b37c3e5b5`). Local CLI is 303,512 bytes unstripped and 285,056 bytes stripped (`.text` 218,131, `.rodata` 26,181). Published boot memory remains 95,924 requested and 99,904 usable bytes; prelude remains 9,959 bytes. All 13 CTests and all seven `-Werror -pedantic -c` flag variants (including `-DRB_WIN64_SLICE` and `-DRB_COUNT_SLICE`) passed.

### Temporary register compaction and operand folding (Linux x86-64)

The [four hosted pairs for `95043b8`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51708499415) measured −5.17% CPU on `leaves`, −4.80% on `numeric`, −4.07% on `wide`, −3.82% on `ivars`, −3.28% on `calls`, −1.01% on `numeric_while` and +0.91% on `records` against `205f350` (max wall/CPU 1.00; stripped GitHub CLI unchanged at 297,176 bytes). Across the six interpreter rounds, Core reached ~0.75× mruby 3.3.0 and ~1.59× CRuby 3.4.1 without JIT (`calls` 1.971×, `numeric` 1.667×, `records` 1.574×, `leaves` 1.522×, `wide` 1.283×, `numeric_while` 1.218×).

This change adds forward-only temporary register live-interval compaction (for scopes ≤ 256 slots, leaving `wide` untouched at 268 slots), folds depth-0 locals directly into `OP_ARG_CONVERT`/`OP_ARG_CHECK` (guarded by `RB_F_CONVERT_PROC` so `to_proc` returning `nil` still raises `TypeError` if the local becomes `nil`) and `OP_IVAR_SET`, extends conditional `nil` omission to redo-free blocks, lifts immediate constants feeding `OP_IVAR_SET` and multi-argument windows, orders prologue loads to maximize `seed_count`/`seed_self`, skips `OP_IVAR_SET` polls when no allocation occurred, and marks `vm_run_loop` `RB_NOINLINE` to keep hot interpreter registers separate from `rb_run`'s unwind state.

GCC 14.2.0 Release profiles (`ruby-steady-profile` SHA-256 prefixes `5abdb1a82bf2` and `9e32496cfcae`):

| Workload | VM steps before → after | Δ steps | Notable frame/GC changes |
|---|---:|---:|---|
| `numeric` | 18,653,195 → 17,403,832 | −6.70% | `bench_span` 29 → 18 regs; `const[8]` drops 400K `nil` loads |
| `calls` | 5,376,562 → 4,971,702 | −7.53% | 192K `OP_GET` + 192K `OP_CONST` removed |
| `records` | 4,177,144 → 4,031,900 | −3.48% | `const[13]` 46 → 16 regs, `const[12]` 28 → 15, `const[15]` 19 → 9 |
| `ivars` | 1,112,574 → 993,819 | −10.67% | `initialize` 9 → 5 ops; GC work units 700,993 → 361,480 (−48.4%) |
| `leaves` | 1,350,027 → 1,320,028 | −2.22% | 30K `OP_CONST 0` lifted before loop |

`numeric_while` (6,654,920) and `wide` (600,021) retain identical step counts. Local CLI is 295,216 bytes unstripped and 276,864 bytes stripped (`.text` 212,243, `.rodata` 26,117). Published boot memory is 95,924 requested and 99,904 usable bytes; regenerated v2 prelude is 9,959 bytes. All 13 CTests and variant syntax checks passed.

### Fast send ABI, direct leaf switch and frame barriers (Linux x86-64)

The [four hosted pairs for `205f350`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51706742372) measured −35.88% CPU on `wide`, −35.60% on `numeric_while`, −20.82% on `numeric`, −18.02% on `leaves`, −13.96% on `ivars`, −13.92% on `calls` and −10.82% on `records` against `38339ae`, with max wall/CPU 1.00 across all seven workloads. In the six interpreter rounds, Core reached 0.389× mruby on `wide`, 0.413× on `numeric_while`, 0.775× on `numeric`, 0.950× on `leaves`, 0.999× on `ivars`, 1.015× on `calls` and 1.093× on `records` (geometric mean ~0.75× mruby, ~1.67× CRuby without JIT; stripped GitHub CLI 297,176 bytes).

This change trims `rb_fast_send_site` to six register arguments by passing the site ordinal, resolves non-Class receivers and cached fast flags inline, replaces the indirect leaf-family function pointer table with a direct `switch`, skips frame reloads on lazy leaf/method returns, caches register pointers in `simple_frame`, inlines hot GC store/link epoch guards and uses `memcmp` in `rb_eql_string` when encodings match.

All seven GCC 14.2.0 Release profiles pass checksums (`ruby-steady-profile` SHA-256 prefixes `59a1163533bd` and `5abdb1a82bf2`). `records` GC work units fell slightly from 1,908,678 to 1,878,152 because lazy leaf returns use the deferred register barrier; all other workloads retain identical step and GC counts. Local CLI footprint is 295,136 bytes unstripped and 276,864 bytes stripped (`.text` 209,454, `.rodata` 26,117). Published boot memory remains 95,932 requested and 99,904 usable bytes; prelude remains 9,957 bytes. Release (13/13 CTests) and variant syntax checks (Win64 slice/counted, 1-entry cache, disabled cache/Fixnum) all passed.

### Sealed bytecode loop and direct tagged Fixnum operations (Linux x86-64)

The [six hosted rounds for `38339ae`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51166411735) put Core at a geometric mean of 1.001× mruby 3.3.0 and 1.998× CRuby 3.4.1 without JIT. Across the seven workloads, Core trailed CRuby most on `wide` (3.610×), `ivars` (2.345×), `calls` (2.213×) and `numeric` (2.014×), with `records` at 1.536× and `leaves` at 1.666×.

This change adds a sealed-code inner loop (`vm_run_loop`) that keeps the instruction ordinal, register base, directory pointer, constant pool, site table and countdown in locals, outlines cold opcodes and slow call paths, replaces sparse Fixnum primitive IDs with dense operation tags, computes tagged Fixnum comparisons and arithmetic directly (including a 32-bit unsigned path for small division/modulo), inlines depth-1 lazy-frame `OP_GET`/`OP_SET`, and fuses guarded Fixnum comparisons with an immediately following branch when no poll is due.

All seven GCC 14.2.0 Release profiles retain identical checksums, VM step counts and GC work units against `38339ae` (`ruby-steady-profile` SHA-256 prefixes `fc486006562f` and `59a1163533bd`). Local CLI footprint is 291,216 bytes unstripped and 272,768 bytes stripped, with 208,238 bytes of `.text` and 26,053 bytes of `.rodata`. Published boot memory remains 95,932 requested and 99,904 usable bytes, and the v2 prelude remains 9,957 bytes. Release (13/13 CTests), forced WIDE, general (cache and fast Fixnum disabled) and GCC AddressSanitizer builds all passed.

### Decoding tagged integers (Linux x86-64)

The [four hosted pairs for `935f184`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51165326932) measured −5.79% CPU on `numeric_while`, −4.51% on `numeric`, −3.48% on `calls`, −3.14% on `wide` and −2.54% on `records` against `8c04102`. All four pairs favored the candidate in each of those workloads. The two mixed results were −0.24% on `ivars` and +0.24% on `leaves`. In the separate six-round interpreter comparison, Core took 1.283× mruby's time on `calls` and 1.263× on `records`.

Clearing the low tag bit gives the signed representation of twice the Fixnum. Exact division by two compiled to one arithmetic shift in standalone x86-64 probes with GCC 14.2 and Clang 19. Both compilers agreed with the previous decoder on ten million deterministic bit patterns under undefined behavior checks. The machine test covers every single magnitude bit, its negative complement and the endpoints.

Against `935f184`, all seven local Release profiles have the same results and event counts (profile SHA-256 prefixes `69fb2b75eded` and `fc486006562f`). GCC reduced `fixnum_result` from 710 to 401 bytes and the CLI text section from 203,374 to 202,862 bytes. The file remains 282,856 bytes before stripping and 264,576 after. Published boot memory remains 95,932 requested and 99,904 usable bytes.

### Single local arguments and results (Linux x86-64)

The [four hosted pairs for `8c04102`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51163945005) illustrate the limits of counting stores. Despite 99.27% fewer request clears in `calls`, median paired CPU time increased 1.19% there and 0.98% on `records` against `d3b689f`. All four pairs were slower on both. The other CPU deltas were −4.04% on `wide`, −3.37% on `leaves`, −0.61% on `numeric_while`, −0.22% on `ivars` and +2.55% on `numeric`.

A [separate verified comparison](https://github.com/anaesthetic-dev/librubycore/actions/runs/51165055673) accepted eight A/A pairs and eight A/B pairs for each heavy workload. The A/A changes were −0.98% on `calls` and +0.53% on `records`. In A/B, `calls` rose 0.35% with four pairs favoring the candidate. `records` rose 1.36% with all eight favoring the baseline. Neither workload qualified for a gain.

The next change removes a separate `OP_SET` for a plain send whose argument and destination are both locals. A captured argument survives callbacks and Fiber suspension in an unused temporary. The GCC 14.2.0 Release profiles below compare a warmed invocation against `8c04102` (profile SHA-256 prefixes `f5a71ef0b9ac` and `69fb2b75eded`). All seven checksums match.

| Workload | VM steps before | VM steps after | Fewer `OP_SET` |
|---|---:|---:|---:|
| `numeric` | 19,478,418 | 18,653,195 | 824,999 |
| `numeric_while` | 7,054,920 | 6,654,920 | 400,000 |
| `calls` | 5,580,561 | 5,376,562 | 203,999 |
| `records` | 4,384,348 | 4,176,955 | 206,999 |
| `leaves` | 1,380,027 | 1,350,027 | 30,000 |

`ivars` and `wide` keep the same step counts. The CLI occupies 282,856 bytes before stripping and 264,576 after stripping. Text grew by 19 bytes to 203,374. Published boot memory remains 95,932 requested and 99,904 usable bytes. The prelude image is unchanged.

### Request cleanup at dispatch boundaries (Linux x86-64)

The [four hosted pairs for `d3b689f`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51162778669) measured −10.63% CPU on `numeric`, −10.42% on `calls`, −6.76% on `records`, −6.68% on `ivars`, −5.39% on `numeric_while`, −3.71% on `leaves` and −1.59% on `wide` against `44b95b7`. Only `wide` had a slower pair. Median elapsed time on Core, mruby 3.3.0 and CRuby 3.4.1 without JIT was 67.85, 50.52 and 24.01 ms for `calls` and 82.93, 60.67 and 40.53 ms for `records`.

The next change moves request cleanup to VM entry and the point where setup consumes a published request. Independent counters in `rb_vm.c` and `rb_frame.c` recorded the number of calls to `rb_request_clear` for one warmed invocation. They exclude API and Fiber teardown. The instrumented drivers check results and GC counts only.

| Workload | Clears at `d3b689f` | Clears after |
|---|---:|---:|
| `numeric` | 8,299,995 | 43,256 |
| `numeric_while` | 4,650,002 | 2 |
| `calls` | 2,327,995 | 16,984 |
| `records` | 1,899,995 | 50,920 |
| `ivars` | 420,854 | 5,112 |
| `wide` | 400,003 | 3 |
| `leaves` | 810,003 | 2 |

All seven GCC 14.2.0 Release profiles have identical checksums and event counts (`ruby-steady-profile` SHA-256 prefixes `652795c5a64d` and `f5a71ef0b9ac`). The C reference fixture checks the request roots at the first poll and after a warmed addition at instruction 64. The local CLI occupies 282,856 bytes before stripping and 264,576 after stripping. Its text section shrank by 256 bytes to 203,355 bytes. Read-only data remains 25,189 bytes and published boot memory remains 95,932 requested and 99,904 usable bytes.

### Frame entry and single-argument yield (Linux x86-64)

The [four hosted pairs for `44b95b7`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51161362987) measured −3.32% CPU on `records` against `5ed77eb`. All four pairs improved. The remaining medians were +2.09% on `calls`, +3.70% on `numeric`, +6.26% on `numeric_while`, +2.99% on `ivars`, +3.91% on `wide` and +1.51% on `leaves`. The maximum wall/CPU ratio rounded to 1.00. In the interpreter comparison, Core took 1.396× mruby's time in `records` and 1.399× in `calls`.

This trial shares receiver loads, avoids redundant nil initialization for conditional results and passes single local arguments directly to blocks. GCC 14.2.0 Release, one invocation after two warmups, with `ruby-steady-profile` SHA-256 prefixes `6f71e9ad5b95` and `652795c5a64d`. All seven checksums matched.

| Workload | SELF dispatches before → after | VM steps at `44b95b7` | VM steps after | Change |
|---|---:|---:|---:|---:|
| `calls` | 491,999 → 2,805 | 6,490,024 | 5,580,561 | −14.01% |
| `numeric` | 824,999 → 3,544 | 21,974,646 | 19,478,418 | −11.36% |
| `records` | 143,999 → 3,674 | 4,813,488 | 4,384,348 | −8.92% |

In `records`, positive allocator calls increased from 175,946 to 176,325 and collections from 228 to 241. GC work units decreased from 1,910,931 to 1,854,363. The v2 prelude shrank from 10,023 to 9,957 bytes. The local CLI occupies 282,888 bytes before stripping and 264,576 after stripping, including 203,611 bytes of text and 25,189 bytes of read-only data. Published boot memory is 95,932 requested and 99,904 usable bytes. The local timing trials exceeded 1.15 wall/CPU.

### Private intermediate Strings (Linux x86-64)

The [four hosted pairs for `5ed77eb`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51107558315) measured −35.62% CPU on `wide` against `3a9c8e8`. Every pair improved by at least 34.9%. The other medians were −1.06% on `numeric_while`, −0.28% on `records`, +0.47% on `numeric`, +1.39% on `leaves`, +1.83% on `calls` and +3.10% on `ivars`. All four `calls` pairs were slower. The six interpreter rounds put `records` at 72.83 ms on Core, 50.51 ms on mruby 3.3.0 and 38.84 ms on CRuby 3.4.1 without JIT.

The next trial reuses the storage of a private intermediate in chained String additions. A GCC 14.2.0 Release run measured one `records` invocation after two warmups. Both profiles returned 165370. The `ruby-steady-profile` SHA-256 prefixes are `1f485145f67c` and `6f71e9ad5b95`. An independent allocator counter classified object allocations and summed positive size increments, including growth of existing buffers.

| Measure | `5ed77eb` | Private intermediates |
|---|---:|---:|
| String allocations | 134,967 | 87,931 |
| Positive allocator calls | 222,982 | 175,946 |
| Bytes requested cumulatively | 19,073,818 | 15,981,014 |
| Collections | 266 | 228 |
| GC work units | 2,241,251 | 1,910,931 |
| VM steps | 4,817,533 | 4,813,488 |

All seven checksums matched. Tests cover identity, assignment, method replacement between additions, suspension during coercion, GC and allocation failure. The prelude image is byte-identical. The local CLI occupies 282,936 bytes before stripping and 264,576 after stripping, including 202,672 bytes of text and 25,093 bytes of read-only data. Published boot memory remains 95,996 requested and 99,952 usable bytes. Local timings were affected by contention.

### Shared compact and WIDE decoder (Linux x86-64)

The [four hosted pairs for `3a9c8e8`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51105095421) measured −6.80% CPU on `numeric_while`, −4.31% on `ivars`, −3.39% on `numeric`, −0.84% on `records`, −0.67% on `calls` and −0.37% on `leaves` against `8136e02`. **`wide` regressed 12.61%**, with all four pairs slower. The maximum wall/CPU ratio was 1.00 after rounding. In the six balanced interpreter rounds, `records` took 108.63 ms on Core, 73.94 ms on mruby 3.3.0 and 49.87 ms on CRuby 3.4.1 without JIT. The corresponding `calls` times were 83.32, 62.06 and 27.68 ms.

Four of the six hot slots in `wide` went through the out-of-line decoder and its new scratch buffer every iteration. Three are WIDE16 sends and one is a paired branch. The shared decoder handles these directly and still executes all 600,021 VM steps. A second trial combined this with a table of operand shifts and the immutable directory bound at frame reload. Both preserved the five physical forms, logical offsets and v2 snapshot. The local trials ran with contention and serve only to select a candidate.

The GCC 14.2.0 Release profiles (`796fadc98659` and `1f485145f67c` SHA-256 prefixes) have identical event counts and checksums in all seven workloads. The local CLI occupies 282,936 bytes before stripping and 264,576 after stripping. Its text section occupies 201,511 bytes and read-only data 25,093. Published boot memory remains 95,996 requested and 99,952 usable bytes.

### Direct argument placement and compact fetch (Linux x86-64)

The [four hosted pairs for `8136e02`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51099865754) measured −6.71% CPU for `records`, +1.89% for `calls` and −2.26% for `numeric_while` against `a77b200`. The next trial targets copies in `records` and the common fetch path in `calls`.

GCC 14.2.0 Release, one profiled invocation after two warmups. The `ruby-steady-profile` SHA-256 prefixes are `3fdabc07c3da` and `796fadc98659`. All seven checksums matched and the site profiler reported zero collisions.

| Workload | MOVEs removed | VM steps at `8136e02` | VM steps after placement | Change |
|---|---:|---:|---:|---:|
| `records` | 328,000 | 5,145,289 | 4,817,533 | −6.37% |
| `ivars` | 60,000 | 1,172,685 | 1,112,547 | −5.13% |
| `leaves` | 150,003 | 1,530,030 | 1,380,027 | −9.80% |

All three ran without a remaining `MOVE`. Changes in GC timing also moved fallback counts. In `records` positive allocator calls rose from 222,593 to 222,982 with 266 collections in both runs. The v2 prelude shrank from 10,856 to 10,023 bytes. The local CLI occupies 283,000 bytes before stripping and 264,576 after stripping, including 201,662 bytes of text and 24,804 of read-only data. Boot memory fell from 96,728 requested and 100,704 usable bytes to 95,996 and 99,952 respectively.

The compiler-only build and the combined build retired the same number of VM steps in `calls`, `records` and `numeric_while`. Giving the WIDE decoder separate scratch space removed GCC's stack spill of the compact operands. The VM still validates the buffer and PC on every fetch. The local timing window exceeded 1.15 wall/CPU, so use hosted runs to compare speed.

### String literal identity and frozen Hash keys (Linux x86-64)

In `a77b200`, two calls to `def key; 'abc'; end` supplied one key to a Hash using `compare_by_identity`. Fresh mutable literals now supply two, in agreement with CRuby 3.4.1. An ordinary Hash still has one entry for the two equal keys. The semantic probes cover repeated evaluations, literal and dynamic keys, frozen literals, interpolation, callbacks, redefinition during assignment and Fiber suspension.

The GCC 14.2.0 Release profile below uses one `records` invocation after two warmups. The `ruby-steady-profile` SHA-256 prefixes are `b74cc20aed62` and `3fdabc07c3da`. Both runs returned 165370. An independent allocation counter classified positive calls by object type.

| Measure | `a77b200` | Fresh literals and shared frozen keys |
|---|---:|---:|
| String allocations | 192,000 | 134,578 |
| Positive allocator calls | 280,015 | 222,593 |
| Collections | 299 | 266 |
| GC work units | 2,638,847 | 2,239,128 |
| VM steps | 5,150,808 | 5,145,289 |

All seven workload checksums matched and the profile recorded zero cache collisions. Changes in collection timing also shifted the fallback counts in `calls` and `ivars`. The local stripped CLI occupies 264,576 bytes. Published boot memory is 96,728 requested and 100,704 usable bytes. The generated prelude remains byte-identical. All four local timing pairs exceeded the wall/CPU contention threshold during development. Use the hosted comparison for timing.

### Cached Fixnum operations (Linux x86-64)

The [four hosted pairs for `a77b200`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51094320485) measured −6.88% CPU on `wide`, −6.01% on `numeric_while`, −2.80% on `leaves`, −1.12% on `records` and −0.52% on `calls` against `086fb27`. These are quick comparisons.

The repeated `wide` slowdown in the preceding comparison motivated a trial that classifies public Integer targets when filling the weak cache. Against `086fb27`, the new guard removes the two method pointer reads from a successful arithmetic hit. GCC 14.2.0 Release produced `ruby-steady-profile` binaries with SHA-256 prefixes `b54aa6fb6226` and `b74cc20aed62`. All seven checksums and fast arithmetic hit counts matched after two warmups. In particular `wide` still executed 600,021 VM steps with 400,001 fast hits. No workload recorded a cache collision.

The additional 256 bytes of state bring published boot memory to 96,442 requested and 100,400 usable bytes. This changes the allocation threshold for starting collection. In one invocation, collections went from 135 to 133 in `calls`, 302 to 299 in `records` and 281 to 278 in `numeric`. In `ivars` positive allocator calls went from 30,858 to 30,859. The stripped CLI remains 260,480 bytes and `.text` fell by 192 bytes.

### Simple frame entry and small Hash tables (Linux x86-64)

The [four pairs against `69082cb`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51012253499) measured −10.79% CPU in `calls`, −4.88% in `records`, −7.59% in `numeric` and −3.20% in `ivars`. All four pairs regressed in `wide` (+3.40%) and `leaves` (+0.99%). The change in `numeric_while` was +0.51% with mixed signs. The same run measured elapsed ratios of 1.442× and 1.644× against mruby 3.3.0 in `calls` and `records`, respectively. CRuby 3.4.1 with JIT disabled yielded ratios of 3.002× and 2.356×.

Both revisions reuse the same compiled String object when a method returns a plain text literal twice. In an identity Hash the two return values occupy one entry in Core and two in CRuby 3.4.1. Both produce two entries for freshly concatenated Strings. The `records` workload checks key contents and its reduction. Its timing does not establish parity in literal allocation or identity.

Compare `69082cb` with the same workloads after changing simple frame entry, result publication and ordered Hash storage. GCC 14.2.0 Release produced `ruby-steady-profile` binaries with SHA-256 prefixes `b87b12e40fcb` and `b54aa6fb6226`. Each row covers one checked invocation after two warmups. The [GitHub comparison](../../benchmarks/README.md#compare-speed-on-github-actions) times uninstrumented binaries separately.

| Workload | Positive allocator calls | Collections | GC work units | Direct Ruby entries | VM steps |
|---|---:|---:|---:|---:|---:|
| `calls` | 72,015 → 72,015 | 135 → 135 | 901,594 → 901,594 | 692,075 → 692,075 | 6,489,836 → 6,489,836 |
| `records` | 346,015 → 280,015 | 328 → 302 | 2,777,544 → 2,640,245 | 209,267 → 209,838 | 5,151,788 → 5,150,867 |

In `calls` the same 692,075 direct entries now initialize each 152-byte frame without clearing it first. Sealing validates the leading constant loads once per code object. The count fits in the existing 136-byte code header. The instruction and frame counts alone cannot measure the CPU effect.

In `records` the 32,000 two-key rows and 1,000 totals tables account for 66,000 fewer positive allocator calls (−19.07%). GC work fell 4.94%. An ordered table with one or two inserted entries now requests 152 bytes in one allocation, down from 224 bytes in three. A table that grows beyond two entries retains 72 bytes of inline storage until it is replaced or collected. Large copies and rehashes avoid that extra storage. The table size excludes the Hash object and keys.

The local stripped CLI remains 260,480 bytes, with 127 more bytes of `.text`. Published boot memory remains 96,186 requested and 100,144 usable bytes. The 10,856-byte v2 prelude image is byte-identical.

### Short-circuit tests and leaf returns (Linux x86-64)

The [four pairs against `c902391`](https://github.com/anaesthetic-dev/librubycore/actions/runs/51008322550) measured median paired CPU changes of −13.91% for `numeric`, −10.42% for `calls` and −6.40% for `records`. The same run found a +4.87% regression on `leaves` in `6cda3e7`. All four pairs slowed down there. The event counters for that workload were unchanged.

Using `6cda3e7` as the new baseline, the compiler now eliminates the result copies in the chained condition. The runtime also shortens ordinary heap class lookup and synchronous result publication. After two warmups, one profiled `leaves` invocation dropped from 330,003 to 150,003 moves and from 1,710,030 to 1,530,030 VM steps (−10.53%). Both versions executed 810,002 sends, made seven positive allocator calls and returned 9,701,606. This measures work separately from the timing comparison.

The local GCC 14.2.0 Release CLI still occupies 260,480 bytes stripped. The prelude image occupies 10,856 bytes. Published boot memory is 96,186 requested and 100,144 usable bytes.

### Argument windows and short strings (Linux x86-64)

Compare `c902391` with consecutive argument windows, direct exits from terminal conditional arms, checked block forwarding and embedded short strings. GCC 14.2.0 Release produced `ruby-steady-profile` binaries with SHA-256 prefixes `e60c458eaeca` and `634f0181a0f0`. Each row covers one checked invocation after two warmups. These are work counters. The [GitHub workflow](../../benchmarks/README.md#compare-speed-on-github-actions) measures elapsed and CPU time in separate uninstrumented binaries.

| Workload | VM steps before | VM steps after | Change | GC units before | GC units after | Positive allocator calls before → after |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `numeric` | 27,924,867 | 21,974,263 | −21.31% | 2,200,481 | 1,875,425 | 150,015 → 150,015 |
| `calls` | 8,385,319 | 6,489,836 | −22.60% | 932,711 | 901,594 | 72,015 → 72,015 |
| `records` | 6,082,865 | 5,157,511 | −15.21% | 2,850,737 | 2,775,869 | 538,015 → 346,015 |

The first two workloads executed zero `MOVE` instructions, down from 4,124,996 and 1,499,996. They still entered 1,250,000 and 696,000 Ruby method and Proc frames respectively. A separate build with only the compiler and block changes still made 538,015 positive allocator calls in `records`. Storing short payloads with their String objects removed 192,000 calls (35.69%) with the same VM steps and GC units. All seven workloads matched their checksums with zero call cache collisions.

The stripped CLI remained at 260,480 bytes. Its text section changed from 197,283 to 197,301 bytes and read-only data from 25,700 to 25,604. The v2 prelude image shrank from 10,990 to 10,891 bytes. Published boot memory fell from 96,306 to 96,214 requested bytes and from 100,696 to 100,176 usable bytes. The candidate peaked at 105,915 requested and 110,352 usable bytes during boot.

### Direct construction and inline instance variables (Linux x86-64)

The baseline is `534cd05` using GCC 14.2.0 Release. The local profiling drivers have SHA-256 prefixes `87d7426884a8` and `e60c458eaeca`. Both executed `benchmarks/ivars.rb` with two warmups and six measured invocations, checking 450,314,970 every time. The table gives totals for the six invocations. The counters measure work independently of timing on the shared development machine.

| Counter | Baseline | Direct construction with inline storage |
| --- | ---: | ---: |
| Instances constructed | 180,000 | 180,000 |
| Builtin frames for `Class#new` | 180,000 | 4,033 |
| Parameter reads | 181,386 | 5,460 |
| Positive allocator calls | 360,090 | 184,123 |
| VM steps | 7,561,524 | 7,033,664 |
| Completed GC cycles | 18 | 21 |
| GC work units | 5,404,038 | 4,506,055 |

A separate single-invocation experiment isolated the allocation change. With direct initializer entry alone the allocator still received 60,015 positive calls and GC work rose from 843,907 units to 1,053,829. Sharing the object and table header brought these down to 30,859 calls and 693,769 units. The collector still uses the same debt policy. More frequent cycles can coincide with less total work as the live graph shrinks.

The local CLI grew from 274,272 to 278,368 bytes, or 256,384 to 260,480 stripped. The text section grew from 196,042 to 197,283 bytes and read-only data stayed at 25,700. Published boot memory stayed at 96,306 requested and 100,696 usable bytes. Peak boot memory was 106,007 requested and 111,104 usable bytes. The image remains 10,990 bytes. The [GitHub workflow](../../benchmarks/README.md#compare-speed-on-github-actions) measures uninstrumented comparisons separately.

### Register operands and constant loads (Linux x86-64)

The baseline is the declarative leaf build frozen before the compiler change. The two uninstrumented Release drivers have SHA-256 prefixes `b22016eb8868` and `71c3c1dc10db`. Both use GCC 14.2.0, 256 cache entries and the same seven sources. Each uses its own generated RBCP v2 image. Local measurements are under `out/p3-h4/`.

After two warmups, one invocation per profiled driver produced the following counts. Steps include dispatched opcodes and builtin steps. Fast frame setup can initialize compact immediate loads without separate dispatch. The table counts VM work independently of native instruction counts or elapsed time.

| Workload | Baseline steps | Candidate steps | Change | GC cycles | GC work units |
| --- | ---: | ---: | ---: | ---: | ---: |
| `numeric_while` | 15,954,910 | 7,054,920 | −55.78% | 0 → 0 | 0 → 0 |
| `numeric` | 40,454,873 | 27,924,867 | −30.97% | 263 → 286 | 1,959,946 → 2,200,481 |
| `calls` | 11,880,740 | 8,385,319 | −29.42% | 123 → 137 | 907,227 → 932,711 |
| `records` | 8,592,978 | 6,082,865 | −29.21% | 333 → 334 | 3,117,196 → 2,850,737 |
| `ivars` | 1,770,026 | 1,260,024 | −28.81% | 3 → 3 | 1,007,799 → 843,907 |
| `wide` | 1,600,023 | 600,021 | −62.50% | 0 → 0 | 0 → 0 |
| `leaves` | 2,670,026 | 1,710,030 | −35.95% | 0 → 0 | 0 → 0 |

In `numeric_while`, `CONST` fell from 4,625,003 to 14, `GET` from 3,425,003 to 425,002, `SET` from 1,325,002 to 450,002 and `MOVE` from 400,000 to zero. Both builds executed 4,650,001 sends. The compiler keeps a receiver snapshot across intervening calls and assignments. The `wide` workload still exercises high register indices even though the 256 repeated zeros now share a constant.

All checksums matched. Both drivers recorded zero cache collisions and identical counts of positive allocator calls on each workload. GC work increased in `numeric` and `calls`. The collector computes its trigger from allocated bytes and services debt at polls. Both the live footprint and the number of dispatched instructions changed. In `calls`, builtin frames rose from 382 to 581, all for `Proc#call`, while direct Ruby entries fell from 692,773 to 692,122. The GC policy was unchanged.

**Timing remains unqualified.** The guarded A/A for `numeric_while` rejected all 16 attempts for contention, including those before compilation resumed. A separate exploratory pilot on CPU 1 after the builds used two warmups, AB/BA order and an additional BA/AB pair of runs for `numeric_while`. All 16 pilot pairs exceeded the 1.15 wall/CPU ceiling on at least one arm. Values below are milliseconds per invocation, median [minimum–maximum], and median paired changes. The pilot cannot establish release-level speedups or resolve the earlier `ivars` regression.

| Workload | Pairs × invocations per arm | CPU baseline → candidate | CPU change | Wall baseline → candidate | Wall change |
| --- | ---: | ---: | ---: | ---: | ---: |
| `numeric_while` | 4 × 2 | 235.16 [232.70–237.73] → 148.39 [145.57–150.45] | −37.11% | 386.82 [351.77–484.06] → 214.35 [200.53–227.97] | −44.88% |
| `numeric` | 2 × 1 | 812.10 [807.34–816.87] → 689.39 [673.77–705.01] | −15.12% | 2218.40 [1730.87–2705.94] → 949.34 [906.22–992.47] | −54.59% |
| `calls` | 2 × 1 | 260.69 [258.16–263.21] → 243.79 [242.10–245.47] | −6.47% | 1013.33 [403.85–1622.82] → 779.56 [585.23–973.88] | +2.46% |
| `records` | 2 × 1 | 399.96 [390.28–409.65] → 342.47 [341.15–343.79] | −14.32% | 1345.79 [679.90–2011.68] → 527.54 [514.34–540.74] | −47.45% |
| `ivars` | 2 × 4 | 91.03 [90.49–91.57] → 82.86 [82.01–83.70] | −8.97% | 125.83 [125.15–126.52] → 115.64 [109.35–121.93] | −8.12% |
| `wide` | 2 × 8 | 28.58 [28.52–28.65] → 15.74 [15.67–15.81] | −44.94% | 55.24 [54.32–56.15] → 25.61 [23.70–27.53] | −53.67% |
| `leaves` | 2 × 3 | 52.74 [50.95–54.52] → 45.79 [45.49–46.09] | −13.05% | 210.62 [171.59–249.65] → 219.44 [200.69–238.19] | +9.60% |

The separate mruby 3.3.0 comparison checked all seven results in four balanced pairs per workload with a 200 ms batch target. Each workload reached a maximum Ruby Core wall/CPU ratio between 2.39 and 3.97. For instance, the `numeric` median elapsed time favored Ruby Core, but mruby ranged from 653 to 1,654 ms. These runs do not establish parity. The raw pairs are in `out/p3-h4/mruby.json`.

| Release footprint in bytes | Declarative leaves | Register operands |
| --- | ---: | ---: |
| CLI | 278,144 | 274,272 |
| Stripped CLI | 260,480 | 256,384 |
| `.text` | 192,181 | 196,042 |
| `.rodata` | 27,972 | 25,700 |
| Prelude image | 13,300 | 10,990 |
| Boot requested | 99,678 | 96,306 |
| Boot usable | 104,104 | 100,696 |

The CRT boot peak was 106,007 requested and 111,104 usable bytes. The stripped ELF crossed a file alignment boundary. Release, forced WIDE, AddressSanitizer and the cache-disabled general profile passed 13 CTests each. The Release run exercised 50 dispatch cases both normally and under GC stress. Compiler denial tests covered 127 allocation points including constant index growth, followed by collection and a fresh compile. The image suite checked 10,990 truncations and 10,990 mutations with recomputed checksums. Clang verified the four target layouts and cross-assembled the Win64 trial. Native Windows execution remains unverified.

### Declarative leaf builtins (Linux x86-64)

The baseline is the preceding 256-entry cache build, frozen before replacing the manual leaf switch. The Release uninstrumented driver SHA-256 prefixes are `e3023193af50` and `b22016eb8868`. Both use the same prelude and GCC 14.2.0. Local receipts are under `out/p3-h2/`.

The existing six workloads spend most of their time elsewhere or already use the earlier fast paths. The new [leaves workload](../../benchmarks/leaves.rb) exercises 30,000 iterations of bit masking, mixed Float arithmetic, scalar Array updates, three-argument push, pop, Range reads, Hash membership and size, and String equality. Its checksum is 9,701,606. The four primary workloads and their Lua inputs stay unchanged.

One profiled invocation after two warmups produced the following counts. Positive allocator calls count allocations and resizes. The remaining builtin frame is the driver's outer `Proc#call`.

| `leaves` metric | Cache baseline | Declarative leaves |
| --- | ---: | ---: |
| Builtin frames | 540,001 | 1 |
| Positive allocator calls | 60,007 | 7 |
| VM steps | 3,210,026 | 2,670,026 |
| GC cycles | 58 | 0 |

The six earlier workloads retained identical builtin frame counts, positive allocator calls, VM steps and collection counts between builds. All seven reported zero cache collisions. The new workload isolates the cost of short calls. Its gain does not estimate the speedup of an arbitrary Ruby program.

**Timing remains unqualified.** The guarded `verified_linux.py` A/A on `leaves` had no valid pairs after 16 attempts. A second attempt was stopped after two more contended pairs. With compilation and CTest finished, a separate exploratory run used eight balanced AB/BA pairs on CPU 1, two warmups and four measured invocations per process. All pairs exceeded the 1.15 wall/CPU ceiling on at least one arm (maximum 2.19). A five-invocation check on CPU 0 also exceeded the ceiling on both arms. These are raw medians [min–max] in milliseconds per invocation under interference.

| `leaves` pilot | Cache baseline | Declarative leaves | Median paired change |
| --- | ---: | ---: | ---: |
| CPU | 198.17 [194.53–205.47] | 52.20 [50.41–53.87] | −73.84% |
| Wall | 308.45 [243.96–450.33] | 74.48 [61.48–95.25] | −75.17% |

All eight raw CPU pairs favored the candidate. Two short AB/BA pairs on each of the older workloads also exceeded the interference limit. Raw paired CPU changes ranged from −1.76% on `numeric_while` to +3.08% on `calls`. There is no qualified timing conclusion for these workloads, including the previous `ivars` regression.

Each body ID uses a two-byte descriptor. Seven function pointers cover 58 body IDs. A prototype with a pointer per registered ID occupied 264,576 stripped bytes. Grouping the handlers also reduced dynamic relocations and crossed an ELF alignment boundary.

| Release footprint in bytes | Cache baseline | Declarative leaves |
| --- | ---: | ---: |
| CLI | 273,616 | 278,144 |
| Stripped CLI | 256,384 | 260,480 |
| `.text` | 190,453 | 192,181 |
| `.rodata` | 27,780 | 27,972 |
| Boot requested | 99,678 | 99,678 |
| Boot usable | 104,104 | 104,104 |

The candidate's boot peak was 109,435 requested and 114,560 usable bytes with the CRT allocator. The method installation rows are unchanged in size and order. Direct execution honors current lookup results, including a redefined `NilClass#==` when comparing a small Integer to `nil`. The previous optimized build skipped this callback for both `==` and `!=`.

Release, forced WIDE, GCC AddressSanitizer and the cache-disabled general build each passed 13/13 CTests. The dispatch suite ran 42 cases in normal and stress modes. Native checks exercised arity rejection before mutation, allocation effects, a zero-argument call with no argument window and 23 allocator failure points across leaves, overflow and ensure. The CLI and steady driver passed the seven checksums. The new workload also produced 9,701,606 on mruby 3.3.0. Clang verified all four target layouts and cross-assembled the Win64 trial. Native Windows execution remains unverified.

### Deterministic call cache (Linux x86-64)

The default cache holds 256 weak entries in 128 pairs. The metadata range reserved when sealing each code object determines its primary slots. General lookup uses the selector index, a class allocation number and the call flags. Placement counters may wrap. Each hit still requires the full key and the active lookup epoch. The sweep barrier clears both ways and the replacement bits.

The baseline here is the preceding direct block entry build, frozen in `out/p3-h3/ref/` before changing the cache. Both builds used the same compiler, host, CPU assignments and workload checksums. Two separate candidate processes per workload produced identical profile counters after two warmups. The address-based baseline varied across launches, so its columns show one profile sample per workload.

| Workload | Baseline misses | Candidate misses | Baseline collisions | Candidate collisions |
| --- | ---: | ---: | ---: | ---: |
| `calls` | 313,144 | 3,201 | 309,969 | 0 |
| `numeric` | 437,285 | 7,893 | 429,639 | 0 |
| `numeric_while` | 100,002 | 0 | 100,002 | 0 |
| `records` | 244,112 | 22,352 | 230,969 | 0 |
| `ivars` | 30 | 31 | 4 | 0 |
| `wide` | 0 | 0 | 0 | 0 |

The profiler counts a collision when a miss evicts a valid entry from a full set. Filling an empty or stale entry counts as a miss only. The 128-entry variant also recorded zero collisions on the six workloads. To exercise capacity, a separate loop executed 160 distinct `total = total + 1` statements, each on its own line, 1,000 times. All variants returned 160,000 in 650,015 steps. The old 64-entry build recorded 161,001 collisions. The paired 128-entry build recorded 51,003 and the paired 256-entry build recorded zero. Larger working sets can still evict entries. To reproduce the capacity check, run the same input with each build of the profiling driver.

```sh
mkdir -p out/p3-h3
{
  printf 'total = 0\ni = 0\nwhile i < 1000\n'
  awk 'BEGIN { for (i = 0; i < 160; i++) print "  total = total + 1" }'
  printf '  i = i + 1\nend\ntotal\n'
} > out/p3-h3/sites.rb
build/dev/ruby-steady-profile out/p3-h3/sites.rb 'total =' 160000 1
```

The C arithmetic guard and the Win64 addition trial probe the primary way inline. A miss continues into ordinary C dispatch, which probes both ways. An earlier version that probed both ways inside the arithmetic loop increased the two-pair `wide` CPU pilot by 9%. Limiting inline probing reduced this difference to 1.2%.

The uninstrumented comparison used GCC 14.2.0, Linux x86-64, ASLR enabled, CPU 0 for the runner and CPU 1 for the child. The first `records` A/A control had a paired CPU median of +3.50%. The second passed at −0.41%. Both A/B windows used the accepted reference with `verified_linux.py` and passed the CPU threshold with eight valid pairs. Times are medians [min–max] per invocation in milliseconds.

| `records` window | CPU baseline → candidate | Paired CPU | Wall baseline → candidate | Paired wall | CPU wins |
| --- | ---: | ---: | ---: | ---: | ---: |
| First | 288.86 [274.30–312.20] → 264.95 [257.37–267.89] | -9.63% | 300.65 [282.63–328.64] → 274.25 [266.37–302.06] | -8.57% | 8/8 |
| Repeat | 291.56 [278.25–307.48] → 262.68 [259.40–268.63] | -9.98% | 307.84 [284.57–327.32] → 276.85 [269.92–288.32] | -10.55% | 8/8 |

The old binary missed the ±1% A/A CPU threshold twice on both `calls` (−4.56%, +2.18%) and `numeric` (+1.50%, +2.47%). The candidate's own `calls` A/A measured -0.42% across 8 valid pairs. The median absolute deviation of the paired CPU changes fell from 5.93 and 2.53 percentage points to 0.43. That control only measures candidate stability.

The following shorter comparisons are exploratory. Each used eight balanced pairs with two warmups per process, retaining only pairs with wall/CPU at most 1.15 on both arms. No A/A qualification applies to this table.

| Workload | Invocations per batch | Retained pairs | CPU wins | Median paired CPU | Median paired wall |
| --- | ---: | ---: | ---: | ---: | ---: |
| `calls` | 2 | 8/8 | 8 | -19.63% | -18.91% |
| `numeric` | 1 | 7/8 | 7 | -9.00% | -9.01% |
| `numeric_while` | 2 | 8/8 | 8 | -2.71% | -3.47% |
| `ivars` | 6 | 8/8 | 2 | +3.02% | +2.92% |
| `wide` | 14 | 7/8 | 0 | +0.64% | -0.40% |

The `ivars` pilot prompted two longer checks with `verified_linux.py`. The first control missed the ±1% A/A cutoff at +1.0019%. The second passed at −0.23%. Each row reports the median of paired changes separately from the per-arm medians [min–max] in milliseconds.

| `ivars` window | CPU baseline → candidate | Paired CPU | Wall baseline → candidate | Paired wall | CPU wins |
| --- | ---: | ---: | ---: | ---: | ---: |
| First | 71.89 [68.16–72.79] → 71.80 [70.35–74.02] | +2.17% | 77.01 [70.60–78.63] → 74.66 [73.78–79.60] | +2.57% | 1/8 |
| Repeat | 69.04 [68.37–70.53] → 70.39 [69.53–71.55] | +2.41% | 72.66 [69.78–76.21] → 73.63 [71.61–78.42] | +3.74% | 1/8 |

The `ivars` slowdown repeated in 14 of 16 CPU pairs. The two arms had the same median number of VM steps and collections per batch in both windows. Median GC work units increased by 0.36% and 0.35%. The larger state affects the collection trigger, which depends on allocated bytes. These measurements do not isolate the cause of the slowdown. Keep `ivars` as a regression check in further dispatch work.

`compare-mruby.py` ran four balanced pairs per workload against mruby 3.3.0 with a 200 ms batch target. The first `numeric` comparison had a maximum wall/CPU ratio of 1.17, above 1.15. Its row uses a separate run with a 1,000 ms target. Wall times are medians [min–max] in milliseconds. Local receipts are in `out/p3-h3/`.

| Workload | Core wall | mruby wall | Core / mruby | Max wall/CPU |
| --- | ---: | ---: | ---: | ---: |
| `numeric` | 695.23 [675.17–710.10] | 438.95 [425.99–453.83] | 1.58× | 1.06 |
| `numeric_while` | 222.58 [218.82–226.73] | 194.29 [187.22–204.16] | 1.15× | 1.04 |
| `calls` | 225.36 [219.08–230.26] | 121.10 [115.23–122.58] | 1.86× | 1.06 |
| `records` | 296.54 [278.74–306.94] | 146.13 [142.55–148.21] | 2.03× | 1.11 |
| `ivars` | 76.82 [73.43–81.45] | 40.77 [38.72–42.77] | 1.88× | 1.13 |
| `wide` | 27.05 [26.28–29.04] | 12.73 [12.69–13.00] | 2.13× | 1.11 |

| Release footprint in bytes | Block entry, 64 | Paired, 128 | Paired, 256 |
| --- | ---: | ---: | ---: |
| Boot requested | 85,582 | 90,454 | 99,678 |
| Boot usable | 90,264 | 94,888 | 104,104 |

The default stripped CLI stayed at 256,384 bytes. `.text` grew by 229 bytes to 190,453. Each code header grew by 8 bytes. The state owns all entries and victim bits, so filling or evicting a site never allocates. The snapshot format is unchanged. Existing CMake build trees keep the old cached capacity until configured with `-DRB_CALL_CACHE_SIZE=256`.

Release, forced WIDE, GCC AddressSanitizer and the cache-disabled general dispatch build each passed 13/13 CTests. The one-entry build passed `guard-probe`. Added tests force counter wrap, two distinct code objects at the same placement with identical selectors and PCs, class placement aliases, eviction, epoch invalidation and sweep. All six CLI and steady workload checksums passed. Clang verified the four target layouts and cross-assembled the Win64 addition trial. Native Windows execution remains unverified for this change.

### Direct block and Proc entry (Linux x86-64)

`rb_code_seal` recognizes contiguous positional parameters with an optional trailing block slot. `OP_YIELD` and resolved `Proc#call`, `Proc#[]` and `Proc#yield` can push a lazy Ruby frame in reserved space. Warm sites resume inside `vm_exec`. A site miss can use the same frame setup after lookup and visibility checks. This keeps cache replacement from deciding whether a simple Proc needs an intermediate builtin frame. Calls through `B_CALL` still consume two invocation serials, so exhaustion inside a method hook raises the same exception as the full path.

Decomposition, autosplit, scalar `for`, unwind storage, insufficient stack capacity and GC sweep retain full setup. During marking the VM publishes frame edges eagerly and uses the register barrier for copied arguments. The general parameter reader checks duplicate slots 0–127 with two bitmaps and retains the sparse fallback. Packing can occur independently of sealing, so the word format alone cannot certify metadata.

One profiled invocation after two warmups per binary, comparing `9b858f1` with this change. Counts can vary with weak cache collisions and sweep timing.

| Workload | Builtin frames | Parameter reads | Duplicate slot comparisons | Direct Ruby entries |
| --- | ---: | ---: | ---: | ---: |
| `calls` | 96,001 → 560 | 330,545 → 3,740 | 63,936 → 0 | 365,455 → 692,260 |
| `numeric` | 1 → 1 | 488,112 → 4,738 | 189,333 → 0 | 761,888 → 1,245,262 |
| `records` | 1 → 1 | 160,711 → 6,385 | 260,130 → 0 | 56,289 → 210,615 |

`calls` retired 11,881,096 VM steps versus 12,071,978. The difference is exactly two steps per elided builtin frame. `numeric` retained all 40,454,873 VM steps. The optimization reduces the cost of entering a block while leaving the bytecode inside the block unchanged.

Release GCC 14.2.0, Linux `6.12.118+deb13-amd64`, ASLR 2, `schedutil`, runner CPU 0 and child CPU 1. The frozen steady and profiling binaries matched a fresh build of `9b858f1` by SHA-256. Guarded timings use `verified_linux.py` and the uninstrumented driver. Local receipts are in `out/p3-h1/`.

| `numeric` window | CPU ms baseline → candidate | Paired CPU | Wall ms baseline → candidate | Paired wall | CPU pairs favoring candidate |
| --- | ---: | ---: | ---: | ---: | ---: |
| First | 772.72 [735.78–894.11] → 704.88 [668.33–781.91] | -8.83% | 806.18 [772.78–937.82] → 742.15 [696.64–813.60] | -9.01% | 7/8 |
| Repeat | 772.02 [765.21–855.86] → 708.45 [698.28–713.65] | -8.27% | 803.16 [788.63–886.12] → 743.01 [719.55–774.18] | -8.30% | 8/8 |

Times are medians [min–max] per invocation. The `numeric` A/A paired CPU median was −0.37%. Both windows passed the paired CPU threshold.

For `calls`, the initial A/A had just one valid pair. Four more eight-pair controls missed the ±1% median CPU requirement (+8.69%, +4.31%, −1.91%, −1.21%). A separate two-pair AB/BA pilot averaged 304.42 → 251.57 ms CPU (−17.4%). This remains an estimate without a qualifying A/A. The other pilot CPU changes were −6.0% for `records`, −0.8% for `ivars`, +0.2% for `numeric_while` and −0.2% for `wide`.

`compare-mruby.py` used four balanced pairs with mruby 3.3.0 and a 200 ms batch target. The initial `calls` comparison exceeded 1.15 wall/CPU, so its row uses a separate 500 ms run. All reported comparisons checked the workload checksum.

| Workload | Core wall ms [min–max] | mruby wall ms [min–max] | Core / mruby | Max wall/CPU |
| --- | ---: | ---: | ---: | ---: |
| `numeric` | 710.27 [692.21–738.57] | 440.53 [426.53–479.37] | 1.61× | 1.05 |
| `numeric_while` | 235.29 [224.30–242.88] | 192.43 [189.85–194.53] | 1.22× | 1.08 |
| `calls` | 271.73 [247.33–286.92] | 121.08 [116.91–136.98] | 2.24× | 1.14 |
| `records` | 297.83 [292.12–303.88] | 142.49 [137.77–167.12] | 2.09× | 1.13 |
| `ivars` | 74.41 [72.32–75.86] | 38.76 [37.83–41.04] | 1.92× | 1.08 |
| `wide` | 26.53 [25.85–27.66] | 13.04 [12.71–13.42] | 2.03× | 1.12 |

The stripped CLI grew from 252,288 to 256,384 bytes. `.text` grew from 188,996 to 190,224 bytes and `.rodata` stayed at 27,780 bytes. Published boot heap stayed at 85,582 requested and 90,264 usable bytes. Release, forced WIDE and GCC AddressSanitizer each passed 13/13 CTests. Coverage includes mutation at a reused call site, block forwarding, Fiber suspension, binding, resource exhaustion and explicit mark, remark and sweep transitions.

### Guarded Hash keys and direct leaf builtins (Linux x86-64)

**Qualified and retained in the default C executor.** Two structural runtime changes work together under `RB_FAST_FIXNUM`:

1. **Epoch-guarded Hash key and default fast paths (`src/rb_keys.c`, `src/rb_dispatch.c`, `src/rb_hash.c`):** `rb_fast_flags` caches public builtin verification against `s->lookup_epoch` (cleared on `rb_call_cache_clear` and invalidated by `rb_lookup_changed`). For Symbol, exact-class short String (`<= 256` bytes), and Fixnum keys on non-identity Hashes, `rb_hash_fast_get`, `rb_hash_fast_set`, and `rb_hash_step` hash and compare keys directly in C without pushing `String#hash`/`eql?` or `Integer#hash`/`eql?` frames. Missing keys on exact-class Hashes with `default_proc == nil` return `default_value` directly when `Hash#default` is unmodified; `default`, `==`, and `initialize` selectors are boot-rooted in `s->core`.
2. **Unified out-of-line site dispatch for leaf builtins (`src/rb_frame.c`, `src/rb_core.c`, `src/rb_vm.c`):** `rb_fast_send_site` replaces `rb_push_cached_method` so `vm_exec` keeps a single out-of-line send call without taking `&value`. Warm sites and `RB_CALL_HASH_STORE` literals (plus resolved `prepare_call` misses) execute non-suspending builtins (`Hash#[]`, `Hash#[]=`, `Array#[]`, `Array#<<`, `Array#push`, `Array#length`, `String#bytesize`, `String#+` for matching-encoding short strings, `==`, Fixnum `== nil`, and guarded `nil`/`Fixnum` `!=`) without pushing a `rb_frame` or `rb_cont`. Any allocating hit sets `countdown = 1` so GC polls at the next instruction; OOM, frozen receivers, mutations, and slow paths preserve full semantics.

In `ruby-steady-profile`, `records` builtin frames dropped from **1,428,002 to 1** (the outer `Proc#call`) and intern-table probes from **11,820,138 to 41**; `ivars` builtin frames dropped from **120,002 to 31,562** and `intern_calls` from **30,001 to 1**.

Guarded A/B windows ran via `benchmarks/verified_linux.py` against the frozen `f22d91b` baseline and certified A/A receipts in `out/p3-local-fast/` on Linux `6.12.118+deb13-amd64` (Celeron G1840, GCC 14.2.0, `schedutil`, ASLR 2, runner CPU 0, child CPU 1).

| Warmed primary / repeat | Window | Baseline CPU ms | Candidate CPU ms | Paired CPU change | Pairs favoring candidate |
| --- | --- | ---: | ---: | ---: | ---: |
| `records` | Window 1 | 680.76 | 309.27 | −53.82% | 8/8 |
| `records` | Window 2 | 735.72 | 339.91 | −52.98% | 8/8 |
| `ivars` | Window 1 | 86.30 | 69.02 | −20.67% | 8/8 |
| `ivars` | Window 2 | 87.07 | 69.69 | −19.89% | 8/8 |

All four primary/repeat windows qualified (`meets_first_window`, 8/8 valid pairs). Host desktop contention began during the trailing regression windows: `numeric_while` had 7/8 valid pairs before contention (`227.92 → 221.72 ms`, −2.81%, 7/7 favoring candidate), while `wide`, CLI `records`, and the re-run `compare-mruby.py` window exceeded the 1.15 wall/CPU threshold (`wall/CPU` 2.39–3.10) and are excluded from clean ratio claims. Earlier uncontended (`wall/CPU` 1.00–1.01) single-pair dev checks measured `records` 297.12 ms (−55.23%), `ivars` 67.67 ms (−22.95%), `numeric_while` 218.72 ms (−3.86%), `wide` 25.68 ms (−5.06%), and `numeric` 754.41 ms (−1.69%).

| Release footprint (bytes) | Baseline (`f22d91b`) | Depth-zero locals (`87b42f7`) | Guarded Hash + leaf builtins |
| --- | ---: | ---: | ---: |
| CLI | 260,696 | 260,696 | 269,312 |
| Stripped CLI | 244,096 | 244,096 | 252,288 |
| `.text` | 183,748 | 183,428 | 188,996 |
| `.rodata` | 27,620 | 27,620 | 27,780 |
| Requested at boot publication | 85,542 | 85,542 | 85,582 |
| Allocator-usable at boot publication | 90,216 | 90,216 | 90,264 |

CTest passed 13/13 in each of `test`, `test-general`, and `test-wide` (39/39 total), including six new mutation/invalidation cases in `tests/fast_cases.inc` covering `String#hash`/`eql?`, singleton key `hash`, `Hash#default`, `Hash` subclasses, `default_proc`, `Integer#hash`/`eql?`, `NilClass#==`/`Integer#==`, `Array#[]`/`<<`/`push`/`length`, `String#+`/`bytesize`, `to_int`/`to_str` fallbacks, and insertion during `Hash#each`. Direct `cc -std=c11 -O2` passed all 41 examples, and `benchmarks/benchmark_contract.py` passed on all four primary workloads. Raw receipts are in `out/p3-fast-builtins/`.

### Depth-zero local fast path (Linux x86-64)

**Qualified and retained in the default C executor.** In `vm_exec`, depth-zero `OP_GET` and `OP_SET` now read or write `f->values[base + c]` directly when `RB_F_LAZY_ENV` is set or the materialized frame has no `env->cells`, avoiding the cross-translation-unit call into `rb_local_get`/`rb_local_set`. `OP_SET` reuses the shared `store:` tail (`rb_register_store`), keeping remembered-Fiber marking and eager remark barriers unchanged. Captured frames, closed cells, and outer lexical depths continue through `env_get`/`env_set`.

All guarded A/A and A/B windows ran through `benchmarks/verified_linux.py` against frozen Release binaries from `f22d91b` (identical `.text` and SHA-256 to `179138ab`), on the same host (Celeron G1840, Linux `6.12.118+deb13-amd64`, GCC 14.2.0, `schedutil`, ASLR 2, runner on CPU 0, child on CPU 1). Every primary workload met its A/A-derived threshold and 7-of-8-pairs rule in two independent eight-pair windows, with identical `vm_steps` and checksums on both arms.

| Warmed primary / repeat | Window | Baseline CPU ms | Candidate CPU ms | Paired CPU change | Pairs favoring candidate |
| --- | --- | ---: | ---: | ---: | ---: |
| `numeric_while` | Window 1 | 226.15 | 220.20 | −3.00% | 7/8 |
| `numeric_while` | Window 2 | 225.92 | 220.45 | −2.18% | 8/8 |
| `wide` | Window 1 | 27.00 | 25.48 | −5.59% | 8/8 |
| `wide` | Window 2 | 27.00 | 25.48 | −5.66% | 8/8 |
| `numeric` | Window 1 | 772.03 | 748.10 | −3.28% | 7/8 |
| `numeric` | Window 2 | 823.73 | 756.30 | −2.25% | 7/8 |

All six primary windows had 8/8 valid pairs in 8 attempts. Certified A/A baselines measured +0.07% median / 0.30% MAD (`numeric_while`), −0.28% / 0.34% (`wide`), and −0.13% / 2.47% (`numeric`).

| Regression window | Workload | Baseline CPU ms | Candidate CPU ms | Paired CPU change | Pairs favoring candidate |
| --- | --- | ---: | ---: | ---: | ---: |
| Warmed | `records` | 666.78 | 653.47 | −1.93% | 8/8 |
| Warmed | `ivars` | 85.78 | 84.45 | −1.29% | 8/8 |
| CLI | `numeric_while` | 231.43 | 224.46 | −2.82% | 8/8 |
| CLI | `records` | 657.99 | 653.66 | −0.59% | 8/8 |

Warmed `calls` A/A exceeded the ±1% bias gate in repeated attempts due to process-level cache/ASLR variance (an exploratory four-pair window measured −7.23% CPU, 318.64 → 297.23 ms, 3/4 pairs, `max wall/CPU` 1.00).

| Release footprint (bytes) | Baseline (`f22d91b`) | Candidate |
| --- | ---: | ---: |
| CLI | 260,696 | 260,696 |
| Stripped CLI | 244,096 | 244,096 |
| `.text` | 183,748 | 183,428 |
| `.rodata` | 27,620 | 27,620 |
| Requested at boot publication | 85,542 | 85,542 |
| Allocator-usable at boot publication | 90,216 | 90,216 |

CTest passed 13/13 in each of `test`, `test-general`, and `test-wide` (39/39 total), including the new `le_depth0_opcodes` coverage in `tests/lazy_env_test.h` for lazy frames with captured outer environments, GC mark/remark barriers, materialized cell-less frames, and handoff after Binding materialization. Direct `cc -std=c11 -O2` passed all 41 examples, and `benchmarks/benchmark_contract.py` passed on all four primary workloads. Raw JSON receipts and CSV batches are kept in `out/p3-local-fast/`.

### Linux x64 comparison against mruby 3.3.0

`benchmarks/steady-reference-mruby.rb` applies the same setup/body Proc split and two checked warmups as `ruby-steady` and `steady-reference.rb`, isolating `eval` in a dedicated method so mruby does not alias driver loop variables with benchmark locals. `benchmarks/compare-mruby.py` calibrates batch sizes independently per runtime to target 1.5 s per batch and alternates arms in AB/BA/BA/AB order on CPU 1 (runner on CPU 0).

Four balanced pairs per workload on Linux `6.12.118+deb13-amd64` (Celeron G1840), comparing the depth-zero-local Ruby Core Release `ruby-steady` build against system `mruby 3.3.0 (2024-02-14)`. Values are wall milliseconds per invocation, median [min–max]; `max wall/CPU` stayed within 1.00–1.05 across all batches.

| Workload | Batch (Core / mruby) | Ruby Core wall ms [min–max] | mruby 3.3.0 wall ms [min–max] | Core / mruby | Ruby Core CPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `numeric_while` | 7 / 8 | 224.27 [218.97–228.89] | 186.29 [186.04–215.00] | 1.20× | 224.27 |
| `numeric` | 2 / 4 | 753.20 [748.12–764.56] | 424.90 [418.24–454.43] | 1.77× | 752.91 |
| `wide` | 59 / 121 | 25.49 [25.47–26.26] | 12.52 [12.50–12.57] | 2.04× | 25.49 |
| `ivars` | 18 / 45 | 84.68 [84.47–85.22] | 36.04 [35.90–36.13] | 2.35× | 84.68 |
| `calls` | 5 / 14 | 301.54 [287.68–315.52] | 114.67 [113.89–118.67] | 2.63× | 300.72 |
| `records` | 3 / 12 | 654.12 [648.18–657.40] | 131.59 [131.32–132.76] | 4.97× | 654.11 |

`benchmarks/long/pipeline.rb` fails on `mruby 3.3.0` with `ArgumentError` in `BenchStream#each` on Enumerator keyword forwarding and is excluded from the mruby comparison. Raw records are in `out/p3-local-fast/mruby-compare.json`.

### Frame-reload fetch validation (Linux x86-64)

**The original standalone candidate did not qualify.** This historical comparison predates the [combined decoder](#shared-compact-and-wide-decoder-linux-x86-64). Warmed `numeric_while` used less median CPU in both windows. The first met the 1.14% improvement and 7-of-8-pairs rule; the repeat met only the CPU threshold. Each invocation returned `245382` and retired 15,954,910 VM steps on both arms. The historical A/A median was 226.73 ms.

| Warmed `numeric_while` | Baseline CPU ms | Candidate CPU ms | Paired CPU change | Pairs favoring candidate |
| --- | ---: | ---: | ---: | ---: |
| Window 1 | 230.41 | 224.59 | −2.88% | 7/8 |
| Window 2 | 230.10 | 224.58 | −2.36% | 6/8 |

Times are arm medians per invocation; changes are medians of the within-pair percentages. Both primary windows had eight valid pairs in eight attempts. `benchmarks/linux-perf.py` alternated arms in AB/BA/BA/AB order, recalibrating batches below 1.5 CPU seconds and excluding pairs with either arm above 1.15 wall/CPU. It checked every workload checksum. The uninstrumented runs used the frozen Release CLI and warmed driver from the `179138ab` baseline, with the corresponding `accepted-cli-summary.json` and `accepted-steady-summary.json` thresholds. Host: Celeron G1840, Linux `6.12.118+deb13-amd64`, GCC 14.2.0, `schedutil`, ASLR 2, runner on CPU 0 and child on CPU 1. The workload hashes matched the baseline, as did the CLI and warmed-driver build commands after normalizing build paths.

The candidate computed a logical PC limit at each bytecode frame reload. The compiler (including child-scope repacking), image loader and Enumerator builders finish setting the word storage, length and encoding before execution. An active frame keeps the code live through GC; cached method entry and local return reload the frame, and other frame changes return to the trampoline. An invalid buffer supplied a zero limit, so its fetch failed at the usual instruction position, after the normal GC poll and instruction charge. Both C fetch sites still checked PC alignment and bounds and used the same unpacked, compact and WIDE decoders. `rb_code_fetch`, including its use by `rb_code_word`, retained the full checks.

| Regression window | Workload | Baseline CPU ms | Candidate CPU ms | Paired CPU change | Pairs favoring candidate |
| --- | --- | ---: | ---: | ---: | ---: |
| Warmed | `numeric` | 812.45 | 798.88 | −1.63% | 6/8 |
| Warmed | `calls` | 336.51 | 327.13 | −1.38% | 5/8 |
| Warmed | `records` | 712.77 | 709.75 | −0.27% | 6/8 |
| Warmed | `ivars` | 91.17 | 89.87 | −1.49% | 7/8 |
| Warmed | `wide` | 27.33 | 26.59 | −2.77% | 8/8 |
| CLI | `numeric_while` | 235.31 | 228.90 | −2.69% | 8/8 |
| CLI | `calls` | 337.65 | 341.81 | +0.36% | 4/8 |
| CLI | `records` | 697.21 | 703.51 | +1.28% | 3/8 |

Warmed `numeric` first had only 7 valid pairs in 16 attempts; the table uses the complete repeat. `ivars` and `wide` met their first-window thresholds. VM steps per invocation matched across arms for all six warmed workloads.

CLI `numeric_while` met its first-window threshold. CLI `records` was slower in its complete window; its repeat had 0 valid pairs in 16 attempts. Contention also prevented an eight-pair regression comparison for either long CLI workload. `pipeline` produced checksum `261690` with 5 valid pairs in the first window and 0 in the repeat; `sort` produced `425495` with 0 and 3 valid pairs respectively. Each window used all 16 attempts. Regressions on these workloads could not be ruled out.

CLI `numeric` remained unqualified. Two fresh A/A windows using the frozen CLI produced 2 and 0 valid pairs in 16 attempts each; no CLI `numeric` A/B claim follows from the warmed result.

| Release footprint (bytes) | Baseline | Candidate |
| --- | ---: | ---: |
| CLI | 260,696 | 260,696 |
| Stripped CLI | 244,096 | 244,096 |
| `.text` | 183,748 | 183,627 |
| `.rodata` | 27,620 | 27,620 |
| Requested at boot publication | 85,542 | 85,542 |
| Allocator-usable at boot publication | 90,216 | 90,216 |

CTest passed 13/13 in each of `test`, `test-general` and `test-wide`, including `prelude-check`. Malformed word storage, length and flag combinations raised the same `RuntimeError` in single-step and normal dispatch; the tests check the failed instruction charge and GC step count in both modes. The generated prelude matched the frozen image. Only `rb_vm.c.o` and `rb_code.c.o` differed among the 21 Release runtime objects.

As an additional Linux check, `tests/asm/slice_boundaries.c` produced the same 318-line trace for C and each Win64 slice variant (addition off/on), using the layout-checked COFF `.text` via a Microsoft x64 calling-convention bridge. The restored default runtime passed the same 39 CTest checks with the new regression cases in `tests/bytecode_test.h`. Its rebuilt CLI and warmed driver matched the frozen binaries byte for byte.

The frozen inputs are in `out/linux-perf-baseline/`. `out/linux-perf-fetch/` contains the measured `candidate.patch`, copies of the timed candidate binaries in `candidate/`, their hashes, raw samples and batches (including discarded attempts), per-window JSON metadata and summaries, CTest logs, section sizes and the startup memory probe output.

## Windows x64 steady-state checkpoint

`ruby-steady` splits an existing workload at a unique line prefix. It compiles the setup and a reusable Proc once, measures setup separately, and runs two checked warmups. Each timed invocation gets fresh locals and shares the setup and warmed runtime. The checksum is checked after every invocation. The timed batch uses QPC for wall time, `GetThreadTimes` for thread CPU time, and `QueryThreadCycleTime` for thread cycles. It reports VM steps, collections and GC work units in the same window. This window describes the wrapped workload. Compare unchanged source files with `compare-cli.ps1` for a separate full-process measurement.

```powershell
cmake --preset tools -DRB_BUILD_TESTS=ON -DRB_CHECK_WIN64_ABI=ON -DRB_WIN64_ADD=OFF
cmake --build --preset tools --target ruby-steady ruby-steady-win64 ruby-steady-profile
./benchmarks/compare-steady.ps1 -Baseline build/tools/ruby-steady.exe -Candidate build/tools/ruby-steady-win64.exe
./build/tools/ruby-steady-profile.exe benchmarks/lua_compare/numeric.rb 'checksum = 0' 245382 1
```

`compare-steady.ps1` calibrates one iteration count per workload for both arms and runs eight balanced pairs by default. Every child compiles and warms up before its batch. The script retains all samples and flags a batch with a wall/CPU ratio above 1.15 or CPU time under 1.5 seconds. Treat repeated windows with substantial contention or variable cycle medians as inconclusive. Use wall and cycles alongside CPU time.

The diagnostic executable substitutes instrumented objects from the same revision. It reports opcode and builtin frame counts by their internal enum IDs, method and Proc activations, parameter reads and duplicate-slot comparisons, intern-table slots examined, allocator requests and lookup outcomes. Use its counts for attribution hypotheses. Use the uninstrumented executables for timing. Counts establish frequency. A sampled profile or an isolated A/B estimates the cost.

The first diagnostic pass used one checked iteration after two warmups per workload. Lookup outcomes are sensitive to the process-specific addresses of code objects.

| Workload | VM steps | Method + Proc frames | Builtin frames | Mapped parameter reads | Intern slots examined | Positive allocator requests | GC units |
|---|---:|---:|---:|---:|---:|---:|---:|
| Numeric | 48,329,869 | 1,250,000 | 400,001 | 824,999 | 138 | 150,015 | 2,242,336 |
| Calls | 14,003,974 | 696,000 | 192,001 | 203,999 | 138 | 72,015 | 1,017,790 |
| Records | 12,397,974 | 217,000 | 1,498,001 | 142,999 | 98,262,138 | 538,015 | 4,395,767 |
| Instance variables | 2,190,029 | 60,001 | 120,002 | 0 | 1,680,041 | 60,015 | 994,620 |
| Wide loop | 2,000,025 | 2 | 1 | 0 | 41 | 3 | 0 |

Numeric and calls recorded 399,999 and 95,999 builtin Integer division frames respectively. Numeric also recorded 2,474,997 parameter slot pairs checked. Records made 707,002 intern calls. These counts motivate independent experiments on division and symbol lookup as well as the call path.

The first steady timing window compared current C and the six Windows handlers with addition disabled. Eight balanced pairs per workload checked the checksum on each invocation. Values are per batch, with the same batch length for both arms of each workload.

| Workload | C wall ms [min–max] | Windows trial wall ms [min–max] | C thread cycles, billions [min–max] | Trial thread cycles, billions [min–max] |
|---|---:|---:|---:|---:|
| Numeric | 2866 [2310–4180] | 2687 [2416–4659] | 6.387 [6.064–6.764] | 6.506 [6.188–6.724] |
| Calls | 2231 [1967–2652] | 2192 [2044–2359] | 5.688 [5.383–6.050] | 5.765 [5.543–5.931] |
| Records | 2583 [2511–3402] | 2661 [2574–2922] | 6.986 [6.858–7.581] | 7.135 [7.026–7.322] |
| Wide loop | 1979 [1941–2074] | 1720 [1675–1813] | 5.327 [5.315–5.347] | 4.680 [4.597–4.704] |
| Instance variables | 1743 [1685–1837] | 1804 [1769–1971] | 4.644 [4.598–4.917] | 4.821 [4.790–4.918] |

The numeric and calls cycle medians increased slightly despite lower wall medians. Ranges overlap on both metrics. The WIDE difference warrants a control for code layout and the C fallback path before attributing it to the tiny Assembly coverage measured in the process-level trial.

Using the 1.15 wall/CPU flag, numeric had five of eight flagged samples in C and six of eight in the trial. The sample coefficient of variation for thread cycles was 3.70% and 2.69% respectively. This window did not meet the proposed 2% cycle stability check for numeric.

The repeat used four balanced pairs. Numeric moved from 2374 ms and 6.257 billion cycles in C to 2463 ms and 6.513 billion cycles in the trial. Calls moved from 2137 ms and 5.669 billion cycles to 2115 ms and 5.646 billion cycles. Both workloads still had overlapping ranges for wall time and cycles.

The four-pair `numeric_while` window recorded 20,604,911 VM steps per iteration versus 48,329,869 for recursive numeric, with the same leaf checksum. On batches of eight, C took 2086 [2075–2120] ms and 5.701 [5.694–5.725] billion cycles. The trial took 1925 [1876–2168] ms and 5.168 [5.151–5.232] billion cycles. The cycle ranges separated in this window. The wall ranges overlapped.

```powershell
ruby --disable-yjit benchmarks/steady-reference.rb benchmarks/lua_compare/numeric.rb 'checksum = 0' 245382 16
luajit -joff benchmarks/steady-reference.lua benchmarks/lua_compare/numeric.lua 'local checksum = 0' 245382 32
```

The reference drivers also compile and run setup once and check two warmups. Match workloads and compare elapsed time per invocation at adequate batch lengths. The optional `numeric_while` pair performs the same numeric leaf work and checksum with `while` loops, which lets a separate comparison probe the cost of the recursive traversal.

An exploratory window used four checked batches per arm and workload, with batch lengths calibrated separately per runtime. The following are wall milliseconds per invocation, median [min–max]. Some batches were shorter than the 1.5 second target. MRI 4.0.9 ran with YJIT disabled and LuaJIT 2.1.1788460057 with `-joff`.

| Workload | Ruby Core C | MRI | LuaJIT | Core / LuaJIT |
|---|---:|---:|---:|---:|
| Numeric | 1172.8 [1141.2–1495.2] | 151.7 [151.5–157.5] | 63.8 [61.1–76.9] | 18.38 |
| Numeric while | 265.5 [261.7–283.7] | 40.8 [39.6–41.0] | 20.7 [20.5–20.8] | 12.86 |
| Calls | 410.7 [407.3–483.0] | 48.7 [47.9–49.0] | 19.6 [19.4–22.4] | 21.00 |
| Records | 856.4 [851.4–889.7] | 113.5 [112.7–115.1] | 25.2 [25.1–25.2] | 34.00 |

The numeric while variant makes traversal cheaper for all three runtimes. A substantial steady execution gap remains after the traversal change. Keep these wrapped workloads separate from the original command-line corpus ratios.

An independent four-pair run of the instance-variable workload took 95.76 [93.51–97.30] ms per invocation in Ruby Core and 8.82 [8.74–9.00] ms in MRI, a ratio of 10.86. The batches used 18 and 120 invocations respectively. The timings exclude compilation and setup. WPR returned `0xc5585011` when asked to enable system performance profiling, so this checkpoint has deterministic counts and whole-thread timing. CPU shares by function remain to be measured.

## Phase 3 single-argument sends and Fixnum multiplication

The compiler lets an ordinary single-argument `SEND` reuse its evaluated temporary, saving one argument-window `MOVE`. For `defined?`, the compiler uses argument copies to recover operand dependencies. Fixnum multiplication uses a checked signed product on GCC and Clang and 32-bit partial products on MSVC. The Windows GCC object implements the overflow check with `imul` and `jo`, eliminating the division. Results outside the Fixnum range go through the general Integer operation.

The control and three candidate arms use the same Windows x64 GCC 16.2.0/UCRT Release build, 64-entry call cache and C executor. The control and multiplication-only arms have identical prelude images. The compiler change shrinks the generated image from 13,389 to 13,300 bytes, and the two arms with that change have identical images. Timing uses the uninstrumented `ruby-steady`. Each invocation checks checksum `245382`.

The compiler change removes 4,650,001 steps per invocation of `numeric_while` (20,604,911 to 15,954,910) and 7,474,995 of `numeric` (48,329,869 to 40,854,874). The checked product changes the cost of the multiplication handler. Its instruction count matches the control.

Each isolated change ran in eight balanced pairs. The combined candidate ran in four balanced pairs. Values are per batch, with elapsed milliseconds and billions of thread cycles as median [min–max]. Each comparison has its own control window.

| Change | Workload | Batch | Control → candidate wall ms | Control → candidate thread cycles | Median cycles change |
|---|---|---:|---:|---:|---:|
| Argument slot | `numeric_while` | 9 | 2516.3 [2497.1–2689.7] → 2214.1 [2176.2–2533.3] | 6.480 [6.465–6.525] → 5.689 [5.670–5.904] | −12.2% |
| Argument slot | `numeric` | 2 | 2553.6 [2432.1–2870.1] → 2309.5 [2279.5–2832.6] | 6.288 [6.208–6.815] → 5.941 [5.834–6.644] | −5.5% |
| Checked product | `numeric_while` | 8 | 2257.2 [2217.1–2700.6] → 2179.9 [2109.8–2670.9] | 5.774 [5.742–5.812] → 5.502 [5.486–5.564] | −4.7% |
| Checked product | `numeric` | 2 | 2653.5 [2394.1–2913.2] → 2442.7 [2382.6–2650.2] | 6.671 [6.150–6.812] → 6.232 [5.997–6.798] | −6.6% |
| Both | `numeric_while` | 9 | 2590.3 [2495.5–2640.9] → 2103.7 [2081.1–2455.1] | 6.523 [6.471–6.798] → 5.356 [5.346–5.434] | −17.9% |
| Both | `numeric` | 2 | 10694.7 [5919.3–76295.8] → 9106.4 [4782.9–18189.4] | 7.007 [6.477–7.191] → 6.083 [5.801–6.668] | −13.2% |
| Both, repeat | `numeric` | 2 | 2572.4 [2372.1–4679.2] → 2400.0 [2329.3–3155.2] | 6.304 [6.129–6.405] → 5.893 [5.683–6.029] | −6.5% |

The combined `numeric_while` run separated on both elapsed time and thread cycles. Both isolated changes separated on thread cycles. All eight recursive samples in the first combined window exceeded the wall-to-CPU contention threshold, with wall time reaching 76.3 seconds for two invocations. Those samples remain in the record. The four-pair repeat flagged three of eight samples. Its thread cycle ranges separated and elapsed ranges overlapped.

All four release CLIs measured 239,104 bytes stripped and 291,853 unstripped. The combined CLI changed `.text` from 190,672 to 190,592 bytes and `.rdata` from 32,424 to 32,328. The isolated WinHeap probe measured 114,800 bytes allocator-inclusive at publication in all four arms. The compiler change reduced requested bytes at publication from 85,586 to 85,526.

The GCC Release build passed `core-test`, `prelude-check`, `examples` and the four target layout checks. MSVC compiled `rb_vm.c` with `/W4 /WX` and passed an independent oracle over 832 signed products using the production portable handler. The extended build matrix was interrupted during sustained host contention.

## Phase 3 Fixnum division and local frame returns

The resolved builtin `Integer#/` uses the guarded arithmetic path for two Fixnums and an in-range quotient. The quotient rounds toward negative infinity. Zero divisors and results that need a BigInt go through the builtin frame. The diagnostic counted 399,999 fewer builtin frames in `numeric` and 95,999 fewer in `calls`, with both workloads executing the same number of Ruby and Proc activations.

The local return experiment continues within `vm_exec` when `OP_FINISH` can retire a lazy frame inside the current `rb_run` boundary. It publishes the result into the surviving registers and reloads the caller by index. The caller's first dispatch polls after publication. Active handlers, materialized environments, single-step execution and returns at the entry boundary use the transfer path.

The division A/B starts from the previous argument-slot and multiplication checkpoint. The local return A/B uses the division binary as its control. All three GCC/UCRT Release binaries use the same prelude image. Each workload ran in four balanced pairs with the uninstrumented steady-state driver and checked its checksum on every invocation.

| Change | Workload | Batch | Control → candidate wall ms [min–max] | Control → candidate thread cycles in billions [min–max] | Median cycles change |
|---|---|---:|---:|---:|---:|
| Division | `numeric` | 2 | 2295.3 [2082.0–2410.4] → 2246.6 [1933.3–2441.2] | 5.873 [5.388–6.107] → 5.450 [5.122–5.876] | −7.2% |
| Division | `calls` | 5 | 2101.2 [1970.4–2385.4] → 1971.3 [1862.1–2199.5] | 5.466 [5.237–5.653] → 5.200 [4.914–5.283] | −4.9% |
| Local return | `numeric` | 3 | 3075.7 [2942.8–3475.5] → 3005.2 [2936.7–3088.0] | 7.903 [7.753–8.633] → 7.749 [7.680–8.146] | −2.0% |
| Local return | `calls` | 6 | 2619.1 [2372.5–3061.4] → 2234.0 [2158.8–3860.2] | 6.279 [6.267–6.666] → 5.748 [5.696–6.110] | −8.4% |

The local return cycles separated in `calls` with the same instruction count. Each elapsed comparison had overlapping ranges. The recorded samples include the flagged periods of host contention.

The division CLI measured 239,104 bytes stripped and 291,853 unstripped. The local return candidate measured 239,616 stripped and 292,365 unstripped, with `.text` at 191,040 bytes and `.rdata` at 32,328. Both arms published 114,800 bytes allocator-inclusive on WinHeap. The GCC Release checks covered the core suite, the prelude snapshot, examples, all four layouts and the four Win64 ABI and execution tests. MSVC compiled the executor and safepoint test under `/W4 /WX`. GCC syntax-checked both with the cache and guarded Fixnums disabled and WIDE forced.

## Phase 3 runtime cost experiments

The control includes guarded division and local frame returns. Its frozen and rebuilt `ruby-steady` binaries have identical `.text`. Timings use the uninstrumented Windows x64 GCC 16.2.0/UCRT Release build, one compilation, two checked warmups and eight balanced pairs per candidate. Diagnostic counts come from separate binaries.

In `numeric_while`, a compact comparison followed by a conditional branch retired 850,000 pairs in one fused dispatch each. The independent arithmetic-and-local-store trial retired 1,250,000 pairs in one fused dispatch each. Both maintained 15,954,910 logical VM steps and the expected checksum. Both trials increased cycles and were removed. This result measures fusion with a look-ahead decode in the existing interpreter.

| Candidate | Workload | Iterations per batch | Wall ms, control → candidate | Thread cycles in billions, control → candidate | Median cycles change |
|---|---|---:|---:|---:|---:|
| Comparison and branch | `numeric_while` | 10 | 2373.9 [2307.4–2822.9] → 2401.9 [2315.3–3207.5] | 6.059 [6.051–6.123] → 6.244 [6.207–6.551] | +3.1% |
| Arithmetic and local store | `numeric_while` | 11 | 2651.0 [2464.9–3219.1] → 2894.2 [2677.5–4610.9] | 6.688 [6.648–6.816] → 6.796 [6.752–6.870] | +1.6% |

The Hash trial reuses the two boot-rooted Symbol selectors while dispatching the same callbacks. In `records`, intern calls fell from 707,002 to 100,002 and examined slots fell from 98,262,138 to 11,820,138. The 607,000 String callback frames and the 10,763,980 logical VM steps per invocation matched the control.

The parameter-only trial skipped duplicate-slot validation in previously sealed methods. It removed 2,474,997 comparisons per `numeric` invocation, while median cycles rose 0.8% in `numeric` and 3.8% in `calls`. The standalone change was removed. The direct-entry trial started from that parameter arm. It created 378,896 frames directly in one profiled invocation of `numeric` and 443,811 in `calls`. The logical step and activation totals matched. The production candidate places the fixed-arity eligibility bit on the sealed method and uses the general parameter validation for ordinary calls.

| Candidate | Workload | Iterations per batch | Wall ms, control → candidate | Thread cycles in billions, control → candidate | Median cycles change |
|---|---|---:|---:|---:|---:|
| Boot-rooted selectors, first window | `records` | 3 | 2515.7 [2481.2–3101.2] → 2199.8 [2174.1–2332.4] | 6.726 [6.685–6.978] → 5.888 [5.816–6.008] | −12.5% |
| Boot-rooted selectors, repeat | `records` | 3 | 2959.8 [2771.9–3381.1] → 2678.1 [2481.1–3134.6] | 6.869 [6.809–7.024] → 6.083 [5.964–6.244] | −11.4% |
| Checked parameter metadata | `numeric` | 3 | 2952.5 [2774.1–3106.7] → 2882.8 [2729.2–3227.9] | 7.635 [7.461–8.256] → 7.699 [7.308–8.407] | +0.8% |
| Checked parameter metadata | `calls` | 7 | 2681.6 [2360.1–3156.7] → 2747.6 [2451.3–3143.0] | 6.815 [6.430–7.296] → 7.074 [6.655–7.243] | +3.8% |
| Direct Ruby entry on parameter arm | `numeric` | 3 | 3427.0 [2815.9–4169.9] → 3149.9 [2547.7–3721.7] | 7.827 [7.591–8.429] → 7.293 [6.484–7.899] | −6.8% |
| Direct Ruby entry on parameter arm | `calls` | 6 | 3043.5 [2433.9–4724.8] → 2443.3 [1970.0–4380.2] | 6.241 [5.975–6.647] → 5.207 [4.831–5.994] | −16.6% |
| Direct Ruby entry on Hash arm | `numeric` | 3 | 2929.7 [2708.6–3727.7] → 2517.7 [2255.0–5765.8] | 7.707 [7.343–8.409] → 6.777 [6.151–7.394] | −12.1% |
| Direct Ruby entry on Hash arm | `calls` | 8 | 2964.2 [2798.1–3087.4] → 2493.2 [2222.4–2953.2] | 7.986 [7.478–8.434] → 6.700 [6.064–8.051] | −16.1% |

The direct-entry repeat uses ordinary parameter validation and compares against the Hash candidate. Most samples in the first direct-entry window were flagged for contention. The repeat recorded lower medians in wall time and thread cycles on both workloads, with overlapping ranges. All samples remain in the logs.

The first combined build reduced `records` cycles by 16.1%. Its `numeric_while` and `wide` cycles rose 1.3% and 2.8% in separated ranges. GCC inlined frame preparation into `vm_exec`. The follow-up puts that preparation in the frame module and keeps the send and first callee dispatch in the same VM loop.

The first combined CLI measured 241,664 bytes stripped and 294,462 unstripped, with 193,408 bytes of `.text` and 32,328 of `.rdata`. The published WinHeap total was 114,800 bytes allocator-inclusive, including 85,542 requested bytes. The prelude snapshot and generated image matched.

The first combined build ran in the same warmed reference window as Ruby 4.0.7 with `--disable-yjit` and LuaJIT 2.1.1788460057 with `-joff`. Median elapsed milliseconds per invocation follow, with all checksums verified. The full-process window for that build measured Ruby Core against its own control separately.

| Workload | Core control | First combined build | MRI | LuaJIT | Core / MRI | Core / LuaJIT |
|---|---:|---:|---:|---:|---:|---:|
| `numeric` | 964.41 | 835.69 | 141.70 | 61.26 | 5.90× | 13.64× |
| `numeric_while` | 222.07 | 225.38 | 39.47 | 20.63 | 5.71× | 10.92× |
| `calls` | 350.83 | 328.78 | 45.57 | 19.47 | 7.22× | 16.89× |
| `records` | 811.94 | 697.87 | 95.02 | 24.84 | 7.34× | 28.10× |
| `ivars` | 90.32 | 88.90 | 8.91 | — | 9.98× | — |

The full-process wall medians for the first combined build were 858.2 ms on `numeric`, 337.5 ms on `calls`, 801.1 ms on `records`, 48.7 ms on `wide` and 109.1 ms on `ivars`. The respective control values were 983.2, 371.1, 842.4, 48.7 and 111.1 ms. Raw samples are under `out/p3-cost` in the local validation workspace.

### Out-of-line frame preparation

An additional Windows x64 GCC/UCRT Release comparison tests the combined build that calls `rb_push_cached_method` from the frame module. Each row uses eight balanced pairs of checksum-checked, uninstrumented batches. The Hash baseline includes the rooted selectors and the general method-entry path. The original control predates both changes.

| Baseline | Workload | Wall ms, baseline → candidate | Thread cycles in billions, baseline → candidate | Median cycles change | Contended batches |
|---|---|---:|---:|---:|---:|
| Original | `numeric_while` | 2751.1 [2565.6–3806.0] → 2915.0 [2650.6–3342.5] | 6.150 [6.126–6.540] → 6.344 [6.311–6.469] | +3.2% | 14/16 |
| Original | `wide` | 2352.7 [2296.9–2599.5] → 2442.5 [2404.3–2663.2] | 5.463 [5.390–5.755] → 5.722 [5.695–5.739] | +4.7% | 12/16 |
| Original | `numeric` | 3722.4 [3411.7–4274.8] → 3295.8 [2777.0–3808.6] | 8.069 [7.701–8.494] → 7.162 [6.543–8.163] | −11.2% | 16/16 |
| Original | `calls` | 3000.7 [2907.9–3713.3] → 2621.7 [2475.6–2997.2] | 6.980 [6.816–7.430] → 6.049 [5.828–6.638] | −13.3% | 12/16 |
| Original | `records` | 3130.9 [2917.7–3309.8] → 2856.4 [2561.2–3621.3] | 7.043 [6.885–7.227] → 6.090 [6.026–6.221] | −13.5% | 12/16 |
| Original | `ivars` | 3184.7 [2301.6–6190.6] → 2988.0 [2503.0–8279.8] | 6.201 [5.951–6.692] → 6.047 [5.976–6.710] | −2.5% | 15/16 |
| Hash | `numeric` | 3791.2 [3058.4–4627.6] → 3865.5 [2820.7–5675.9] | 8.019 [7.565–8.536] → 7.011 [6.536–8.178] | −12.6% | 13/16 |
| Hash | `calls` | 2973.4 [2669.8–4126.1] → 2768.3 [2258.8–10846.0] | 7.169 [6.641–7.485] → 6.273 [5.518–7.162] | −12.5% | 8/16 |
| Hash | `numeric_while` | 2638.3 [2475.2–3839.4] → 2575.3 [2512.3–3934.5] | 6.147 [6.129–6.390] → 6.319 [6.304–6.386] | +2.8% | 7/16 |
| Hash | `wide` | 2426.3 [2172.4–3576.6] → 2451.5 [2254.7–3209.2] | 5.452 [5.441–5.497] → 5.696 [5.686–5.715] | +4.5% | 11/16 |

Host contention affected 120 of 160 timed batches by the wall/CPU threshold. All timed batches reached 1.5 s of thread CPU time. The `wide` cycle ranges separated against the Hash baseline, with a higher cost in the combined build. Separate diagnostic runs recorded zero direct Ruby entries in `wide` and `numeric_while`. Moving frame preparation preserved the cycle gains on call-heavy workloads and retained the cross-workload slowdowns. The rooted Hash selectors qualify independently. Direct entry remains an experiment for a subsequent version of the send path.

The out-of-line build passed the GCC normal, general and forced-WIDE profiles, MSVC, Clang ASan and the four layout checks. Logs for these comparisons are `steady-control.txt`, `steady-hash.txt` and `steady-hash-cross.txt` under `out/p3-cost/outlined`.

## Windows x64: warm Fixnum addition

`RB_WIN64_ADD=ON` enables a guarded builtin-addition handler **only after** the six-handler trial has already entered Assembly. The counted process measures retired additions by the change in invocation serial inside the call-free slice. Cold or colliding sites, sweep, method mutation, other operators and results requiring allocation go back to the same C handler. Cache-disabled and fast-Fixnum-disabled builds do not assemble the handler.

| Workload | Checksum | VM steps | Additions in Assembly | Assembly instructions | Calls into Assembly | Remaining compact `+` handoffs |
|---|---:|---:|---:|---:|---:|---:|
| Numeric | 245382 | 48,329,871 | 1,472,147 | 31,502,024 | 11,228,763 | 457,747 |
| Calls | 269037 | 14,003,982 | 405,140 | 8,733,121 | 3,132,273 | 110,859 |
| Records | 165370 | 12,397,978 | 221,002 | 5,211,984 | 1,941,008 | 69,997 |
| Wide loop | 935003 | 2,000,025 | 0 | 7 | 3 | 0 |
| Instance variables | 450314970 | 2,190,034 | 178,723 | 1,198,736 | 570,011 | 1,277 |

In these five separate processes, 2,277,012 additional instructions retired in Assembly, all of them sends. VM steps and checksums matched the six-handler trial on every workload; there were zero empty entries. Numeric coverage rose from 62.14% to 65.18% and mean instructions per entry from 2.50 to 2.81. The 1,472,147 hits plus 457,747 remaining `+` handoffs account for the original 1,929,894. Their split is process-dependent (see [the guard inventory](#windows-x64-compact-send-handoffs)).

**Footprint (decimal bytes):** the Assembly routine grew from 390 to 848 bytes. Its PE unwind record describes five saved registers, with 16-byte body alignment checked natively. CLI `.text` grew from 192,064 to 192,512; `.rdata` remained 32,424. Both Assembly CLIs still occupied 240,640 bytes stripped and 293,602 unstripped. Same-revision C was 239,104 stripped, 291,853 unstripped (`.text` 190,672; `.rdata` 32,424). The trial's Windows heap probe measured 114,800 bytes allocator-inclusive and 85,586 requested at publication.

**Full processes:** native Windows x64, Celeron G1840, GCC 16.2.0/UCRT Release, same prelude and 64-entry call cache. Run `benchmarks/compare-cli.ps1 -Baseline $six -Candidate $add -Reference $currentC,$phase2C -Workload numeric,calls,records,wide,ivars`. The SHA-256 prefixes in command order were `bcd7b4bdd721` (six handlers at `e36793a`, `.text`/`.rdata` identical to `54c6210`), `61afafaffc80` (addition at `03f59c7`), `9657dde99ddf` (current C), and `185d8436950c` (Phase 2 C, `44d9ccf`). The script checked the result line, exit code and stderr on all 160 launches. Each arm occupied each position twice. Medians [min–max] below are milliseconds; timing runs did not include the observer or the heap probe.

| Elapsed | Phase 2 C | Current C | Six handlers | With addition |
|---|---:|---:|---:|---:|
| Numeric | 2029.4 [1933.6–3546.7] | 2088.2 [1985.7–2865.9] | 2118.2 [1965.1–2652.8] | 2114.3 [1982.6–2484.4] |
| Calls | 757.6 [645.8–864.4] | 670.1 [589.7–1295.9] | 836.5 [747.1–1053.9] | 791.2 [557.7–1171.5] |
| Records | 1052.6 [954.1–1412.7] | 1133.2 [968.0–5006.7] | 1190.0 [987.7–2424.9] | 1175.4 [974.6–2335.9] |
| Wide loop | 64.9 [59.0–81.8] | 63.2 [61.1–66.9] | 56.2 [54.0–58.0] | 57.5 [54.5–66.5] |
| Instance variables | 128.5 [125.0–298.2] | 134.6 [122.4–215.7] | 133.0 [128.0–200.2] | 134.7 [131.5–168.3] |

| Child CPU | Phase 2 C | Current C | Six handlers | With addition |
|---|---:|---:|---:|---:|
| Numeric | 1265.6 [1062.5–1359.4] | 1265.6 [1218.8–1390.6] | 1328.1 [1234.4–1453.1] | 1296.9 [1171.9–1406.3] |
| Calls | 500.0 [421.9–640.6] | 507.8 [406.3–531.3] | 500.0 [406.3–546.9] | 492.2 [390.6–593.8] |
| Records | 906.3 [828.1–937.5] | 906.3 [781.3–953.1] | 898.4 [859.4–937.5] | 914.1 [828.1–984.4] |
| Wide loop | 46.9 [31.3–62.5] | 62.5 [46.9–62.5] | 46.9 [46.9–62.5] | 46.9 [31.3–62.5] |
| Instance variables | 109.4 [78.1–156.3] | 125.0 [93.8–156.3] | 125.0 [93.8–125.0] | 125.0 [109.4–140.6] |

**Repeat and decision:** the largest apparent benefit over six handlers was calls (5.4% lower elapsed median); numeric changed by only −0.2%. A second window used six balanced triples per workload, 36 more checked launches. Numeric elapsed medians [min–max] were 1655.5 [1562.1–2560.4] / 1535.8 [1458.0–2140.6] / 1637.0 [1243.1–2901.8] ms for six / addition / current C. Calls were 602.4 [592.3–791.8] / 679.6 [558.5–762.2] / 656.1 [558.4–733.2] ms: the candidate was now **12.8% slower** than six. Child CPU medians in the same order were 1164.1 / 1187.5 / 1187.5 ms for numeric and 453.1 / 468.8 / 445.3 ms for calls. The ranges overlap; the WIDE workload executed no additions. Keep the handler available for native qualification, off by default. The additional retired sends are reproducible as a mechanism, but these runs do not establish a general elapsed-time improvement over either C baseline.

## Windows x64: compact SEND handoffs

On the six-handler trial, **1,929,894 of 7,474,995** productive numeric runs ended at `+` (25.82%). Five fresh processes agreed on every selector total, checksum `245382`, 48,329,871 VM steps and zero empty calls. The table separates the first process's warm C guard hits from sends that needed lookup. The range is the warm-hit count over all five processes; the fixed cache hashes the code address, so slot collisions vary between launches.

| Selector | Handoffs | Warm inline, first run [five-run range] | Immediate after lookup, first run | Builtin frame |
|---|---:|---:|---:|---:|
| `+` | 1,929,894 | 1,426,777 [1,426,777–1,919,911] | 503,117 | 0 |
| `-` | 1,420,103 | 1,220,240 [1,185,059–1,414,341] | 199,863 | 0 |
| `*` | 1,225,000 | 1,193,853 [797,076–1,219,044] | 31,147 | 0 |
| `%` | 849,999 | 821,271 [422,107–845,883] | 28,728 | 0 |
| `<` | 825,000 | 614,464 [423,393–821,442] | 210,536 | 0 |
| `>` | 824,999 | 821,816 [422,914–821,816] | 3,183 | 0 |
| `/` | 399,999 | 0 | 0 | 399,999 |
| `!=` | 1 | 0 | 0 | 1 |
| **Total** | **7,474,995** | **6,098,421 [5,365,118–6,818,490]** | **976,574** | **400,000** |

The first rejected guard in that process was a cold/mismatched cache key 951,667 times, sweep 26,445 times and an ineligible resolved target 398,462 times. No lookup ran just to collect statistics. All six arithmetic/comparison selectors above ultimately returned an immediate; `/` and `!=` always entered a builtin frame. Other workloads ended at `+` 515,999 times (calls), 290,999 (records), 180,000 (ivars) and zero (wide). The WIDE workload's single compact send handoff was `wide_sum`, a Ruby method.

To reproduce, run `slice-observed --sends benchmarks/lua_compare/numeric.rb 245382` in a native Release test build with `RB_CHECK_WIN64_ABI=ON`. This counts only compact sends immediately following a nonempty slice that returned short of its poll budget. Each row reports the selector, the first guard decision, the actual builtin on inline success, and the setup route on a miss. It excludes boot and sends that start in C. The probe compiled out of both Release CLIs: `.text` and `.rdata` matched the `54c6210` builds byte-for-byte. **Candidate:** test a warm, public, resolved Fixnum addition inside an existing slice. The selector spelling alone is insufficient: `+` aliased to `-` selected subtraction at the same PC.

## Windows x64: register-backed local reads

Adding a compact depth-zero `GET` to the guarded trial moved 11,378,975 more instructions into Assembly across the five workloads. VM step counts and results matched the [five-handler run](#windows-x64-skipping-empty-assembly-calls); neither trial made an empty call. The change specifically excludes locals with a cell and values other than Fixnums, `nil` and booleans.

| Workload | Assembly instructions with `GET` | Calls into Assembly | Mean instructions per call, before → after |
|---|---:|---:|---:|
| Numeric | 30,029,877 | 11,999,997 | 1.60 → 2.50 |
| Calls | 8,327,981 | 3,143,997 | 1.56 → 2.65 |
| Records | 4,990,982 | 1,996,997 | 1.50 → 2.50 |
| Wide loop | 7 | 3 | 2.33 → 2.33 |
| Instance variables | 1,020,013 | 570,011 | 1.41 → 1.79 |

The numeric share rose from 46.88% to 62.14% of all VM steps. Instance-variable code made 60,002 *more* calls into Assembly because more starting instructions became eligible. The WIDE loop's coverage did not change. Footprint: 240,640 bytes stripped (+512 over the guarded five), 293,602 unstripped; current C is 239,104 bytes stripped. Both heap probes measured 114,800 bytes allocator-inclusive and 85,586 requested at publication. The 390-byte Assembly routine uses the same three saved registers and PE unwind record format.

**Full-process comparison:** the same eight balanced quartets per workload, 160 checked launches, on the Windows x64 GCC Release setup below. Use `-Baseline $guardedFive -Candidate $withGet -Reference $currentC,$phase2C`. SHA-256 prefixes in command order: `44dbcd2fc281` (`ea717cf`), `c90519892337`, `24e5f41d2b22`, `185d8436950c` (`44d9ccf`). Each cell is a median [min–max] in milliseconds, from this window only.

| Elapsed | Phase 2 C | Current C | Guarded five | With `GET` |
|---|---:|---:|---:|---:|
| Numeric | 1169.0 [1142.4–1362.8] | 1202.4 [1148.0–1337.9] | 1277.3 [1202.2–1412.5] | 1236.8 [1192.5–1368.2] |
| Calls | 461.9 [440.5–496.9] | 464.7 [437.9–496.2] | 508.0 [474.0–658.6] | 474.8 [457.5–499.4] |
| Records | 930.7 [911.3–955.8] | 961.5 [940.6–1123.0] | 958.0 [944.1–1005.0] | 959.7 [934.1–1161.3] |
| Wide loop | 59.6 [58.3–67.0] | 61.5 [59.8–72.4] | 54.4 [52.6–62.3] | 54.3 [53.1–58.2] |
| Instance variables | 123.8 [119.1–129.9] | 123.7 [119.5–133.8] | 127.6 [124.2–138.7] | 128.4 [125.3–134.0] |

| Child CPU | Phase 2 C | Current C | Guarded five | With `GET` |
|---|---:|---:|---:|---:|
| Numeric | 1101.6 [1062.5–1171.9] | 1164.1 [1078.1–1234.4] | 1210.9 [1171.9–1281.3] | 1171.9 [1140.6–1265.6] |
| Calls | 453.1 [437.5–468.8] | 437.5 [375.0–484.4] | 468.8 [453.1–500.0] | 460.9 [421.9–500.0] |
| Records | 851.6 [843.8–921.9] | 906.3 [828.1–937.5] | 914.1 [843.8–953.1] | 906.3 [828.1–984.4] |
| Wide loop | 46.9 [31.3–62.5] | 54.7 [46.9–62.5] | 46.9 [31.3–62.5] | 46.9 [46.9–62.5] |
| Instance variables | 109.4 [93.8–125.0] | 109.4 [109.4–140.6] | 125.0 [109.4–125.0] | 125.0 [109.4–125.0] |

**Decision:** keep `GET` in the Windows trial. Compared with five handlers, median elapsed time fell 3.2% on numeric and 6.5% on calls; the ranges overlapped and the other three medians changed by less than 1%. Phase 2 C still had the lower median on all four workloads whose Assembly coverage grew. WIDE's lower elapsed time versus C cannot be credited to `GET`: both Assembly builds ran the same seven instructions there. A compact `SEND` ended 7,474,995 numeric slices; classify those handoffs before choosing the next handler.

## Windows x64: skipping empty Assembly calls

The five handlers at `bf644c5` are unchanged. The new dispatcher first decodes the instruction in C and enters Assembly only for a compact load, move or forward branch it can execute. In separate counted runs this removed **21,950,992 empty calls** across the five workloads. Every workload retired exactly as many instructions in Assembly as before.

| Workload | Calls before → after | Instructions executed in Assembly |
|---|---:|---:|
| Numeric | 25,274,983 → 14,124,996 | 22,654,886 |
| Calls | 7,679,987 → 3,875,996 | 6,035,991 |
| Records | 6,577,984 → 2,390,996 | 3,578,991 |
| Wide loop | 2,000,017 → 3 | 7 |
| Instance variables | 1,320,021 → 510,009 | 720,010 |

**Full-process comparison.** On the same Windows x64 host and release toolchain as the [first trial](#phase-3-windows-x64-instruction-trial), four executables ran in one timing window: merged Phase 2 C (`44d9ccf`, rebuilt from its Git archive), current C, the original always-call trial (`bf644c5`), and the guarded trial. SHA-256 prefixes in that order: `185d8436950c`, `f8759c3600a6`, `6789737ef11b`, `44dbcd2fc281`. The [comparison script](../../benchmarks/compare-cli.ps1) checked the exit status, single exact result line and empty stderr on all 160 launches. Each arm occupied each position twice across eight quartets per workload. Numbers are medians [min–max], in milliseconds; compare arms within this window.

| Elapsed | Phase 2 C | Current C | Always call | Guarded |
|---|---:|---:|---:|---:|
| Numeric | 3718.2 [1888.3–5882.9] | 2905.3 [2022.5–5806.9] | 4475.4 [3361.6–9812.7] | 3198.7 [2061.4–5770.9] |
| Calls | 1446.6 [1000.3–1817.0] | 1339.6 [770.3–1632.4] | 1269.5 [1115.0–2152.3] | 1468.6 [1111.4–2575.9] |
| Records | 2627.1 [2031.0–3918.9] | 2817.7 [2173.3–4041.5] | 2697.5 [2269.1–4494.3] | 2645.3 [2002.4–4256.9] |
| Wide loop | 168.4 [127.7–459.8] | 181.0 [131.2–247.0] | 261.4 [215.1–882.8] | 147.3 [111.2–174.0] |
| Instance variables | 348.0 [265.4–824.1] | 334.4 [297.8–742.0] | 394.9 [284.6–520.1] | 331.6 [298.4–638.1] |

| Child CPU | Phase 2 C | Current C | Always call | Guarded |
|---|---:|---:|---:|---:|
| Numeric | 1132.8 [1000.0–1281.3] | 1226.6 [1062.5–1265.6] | 1257.8 [1109.4–1375.0] | 1343.8 [1281.3–1468.8] |
| Calls | 445.3 [359.4–593.8] | 492.2 [421.9–578.1] | 515.6 [437.5–546.9] | 484.4 [375.0–578.1] |
| Records | 1007.8 [937.5–1062.5] | 921.9 [828.1–984.4] | 921.9 [828.1–1109.4] | 1000.0 [921.9–1093.8] |
| Wide loop | 54.7 [31.3–93.8] | 46.9 [31.3–78.1] | 78.1 [46.9–109.4] | 46.9 [15.6–93.8] |
| Instance variables | 109.4 [46.9–171.9] | 117.2 [78.1–203.1] | 148.4 [78.1–171.9] | 125.0 [78.1–156.3] |

The wide loop appeared 43.6% faster than always-call by median elapsed time, but this did **not** repeat. A second window ran six balanced triples per workload. Wide elapsed medians (always-call / guarded / current C) were 212.6 / 231.5 / 170.4 ms; numeric medians were 2356.6 / 2727.5 / 2450.3 ms. Both comparisons reversed direction and their ranges overlapped. Child CPU medians in the same order were 62.5 / 54.7 / 78.1 ms (wide) and 1179.7 / 1148.4 / 1218.8 ms (numeric).

**Decision:** retain the guard in the experimental executable and keep C as the shipping executor. The eliminated calls are reproducible; an elapsed-time advantage is not. The guarded CLI is 240,128 bytes stripped (+512 over always-call), versus 239,104 for current C. Published boot heap remains 114,800 bytes allocator-inclusive (85,586 requested). The numeric loop still returned to C on a `GET` 4,125,000 times after a productive Assembly run. A depth-zero local read is the next candidate for lengthening those runs.

To repeat the four-arm window in PowerShell, use `benchmarks/compare-cli.ps1 -Baseline $always -Candidate $guarded -Reference $currentC,$phase2C -Workload numeric,calls,records,wide,ivars`. Use the native Release settings below for all builds and keep instruction counters and heap probes out of timed runs.

## Phase 3 Windows x64 instruction trial

The first five handlers are `CONST`, `MOVE`, `JUMP`, `BRANCH_FALSE` and `BRANCH_TRUE`. The experimental CLI uses an Assembly VM object in front of the same C archive as the reference CLI. Both have the same runtime operand checks, prelude, 64-entry cache and poll cadence. Windows x64, Intel Celeron G1840, MinGW GCC 16.2.0/UCRT, CMake Release, ordinary mixed optimization; Clang cross-assembles Windows COFF. The 300-byte Assembly routine has a PE unwind record describing its three nonvolatile pushes.

| Footprint (decimal bytes) | C | Trial |
|---|---:|---:|
| Stripped CLI | 239,104 | 239,616 |
| Unstripped CLI | 291,853 | 292,578 |
| `.text` / `.rdata` | 190,608 / 32,392 | 191,104 / 32,392 |
| Published boot (allocator-inclusive / requested) | 114,800 / 85,586 | 114,800 / 85,586 |

The `memory winheap` probes measured the same requested startup peak (95,231 bytes) and 869 live blocks at publication. The shipping CLI remains the C reference.

**Dispatch counts.** `slice-observed <source.rb> <expected-integer>` instruments the handoff, checks the result and excludes boot. VM steps include builtin steps. Empty entries hand their first instruction back to C. Counts are from separate processes from the timings.

| Workload | Assembly instructions / VM steps | Empty entries / all entries |
|---|---:|---:|
| Numeric | 22,654,886 / 48,329,871 | 11,149,987 / 25,274,983 |
| Calls | 6,035,991 / 14,003,982 | 3,803,991 / 7,679,987 |
| Records | 3,578,991 / 12,397,978 | 4,186,988 / 6,577,984 |
| Wide | 7 / 2,000,025 | 2,000,014 / 2,000,017 |
| Instance variables | 720,010 / 2,190,034 | 810,012 / 1,320,021 |

The numeric run handed 9,899,992 compact `GET`s and 8,299,994 compact `SEND`s back to C; the wide loop stopped at 1,900,011 WIDE slots. Those are distinct opportunities: avoiding a call into Assembly on a known miss and extending the operations that can safely stay there.

**Release comparison.** [`compare-cli.ps1`](../../benchmarks/compare-cli.ps1) ran four balanced pairs (AB, BA, BA, AB) per workload, sequentially in fresh processes. Each run checked the exact output, empty stderr and exit status. Elapsed and child CPU milliseconds are medians [min–max] from process creation through exit. CPU time on this host is quantized in 15.625 ms increments. SHA-256 prefixes for the uninstrumented C and trial executables are `bd54a08d7f23` and `6789737ef11b` respectively.

| Workload (checksum) | C elapsed | Trial elapsed | C CPU | Trial CPU |
|---|---:|---:|---:|---:|
| Numeric (245382) | 1312.6 [1254.7–1487.9] | 1442.4 [1326.3–1516.8] | 1117.2 [1000.0–1281.3] | 1156.3 [1125.0–1250.0] |
| Calls (269037) | 512.2 [483.4–562.7] | 541.4 [528.0–567.0] | 460.9 [453.1–500.0] | 453.1 [421.9–531.3] |
| Records (165370) | 1007.8 [993.9–1044.4] | 1014.9 [1000.1–1056.7] | 882.8 [859.4–906.3] | 859.4 [796.9–890.6] |
| Wide loop (935003) | 68.5 [67.4–147.5] | 86.2 [82.1–90.0] | 62.5 [46.9–62.5] | 39.1 [31.3–62.5] |
| Instance variables (450314970) | 134.9 [131.1–150.2] | 141.8 [139.2–149.1] | 117.2 [109.4–125.0] | 140.6 [125.0–140.6] |

**Decision at `bf644c5`:** keep the five-handler path experimental. All five elapsed medians were higher, all elapsed ranges overlap, and none of the programs averaged one completed Assembly instruction per entry. The experiment establishes the handoff and safepoint contract; it does not establish a speedup. The [next trial](#windows-x64-skipping-empty-assembly-calls) changes the entry policy on the same five loads.

To reproduce, configure a native GCC build with `-DCMAKE_BUILD_TYPE=Release -DRB_BUILD_TESTS=ON -DRB_CHECK_WIN64_ABI=ON`, build `ruby-core` and `ruby-core-win64`, and pass the executables to `benchmarks/compare-cli.ps1 -Baseline ... -Candidate ... -Workload numeric,calls,records,wide,ivars`. Run the inventory and `memory winheap` probes separately from the timing window.

## Phase 2 prelude review follow-up

The audit follow-up preserves the observed MRI 3.4.1 packet and Range edge cases. Comparable's comparison body is rooted outside method lookup. `Range#each` uses the original `Range#size` code by a size flag, replacing a size Proc and captured cells for each Enumerator.

| MinGW GCC 16.2.0/UCRT Windows x64 | Submitted for review | After review |
|---|---:|---:|
| Prelude image | 13,176 B | 13,389 B |
| CLI unstripped | 290,243 B | 291,853 B |
| CLI stripped | 237,568 B | 239,104 B |
| `.text` | 189,776 B | 190,544 B |
| `.rdata` | 32,072 B | 32,360 B |
| Boot published allocator-inclusive | 114,800 B | 114,800 B |
| Boot requested at publication | 85,628 B | 85,586 B |

An embedding probe retained 2,000 results of `(1..3).each` over one shared receiver. It checked the retained count and the endpoint Enumerators' sizes, then forced two GCs. Requested heap above the respective boot baselines fell from 1,892,352 to 244,352 bytes, a reduction of 824 bytes per Enumerator.

The shared corpus passed 105 groups on MRI 3.4.1 with Prism and `parse.y`. The 198-case Integer/Float Range size differential also passed on the reviewed CLI. The expanded native prelude harness covers 506 transient and persistent allocation denials. Its retained cases park Hash traversal with the mutation guard active, suspend Range iteration and size, and resume the affected blocks after GC and native relocation.

The review A/B ran four balanced pairs with the same release toolchain, cache and checked workloads. All CPU ranges overlap.

| Workload | Submitted CPU ms | After review CPU ms |
|---|---:|---:|
| Numeric | 1171.9 [1078.1–1250.0] | 1218.8 [1062.5–1265.6] |
| Calls | 398.4 [359.4–437.5] | 429.7 [390.6–437.5] |
| Records | 906.3 [843.8–921.9] | 882.8 [859.4–921.9] |
| Wide loop | 46.9 [31.3–62.5] | 54.7 [46.9–62.5] |
| Instance variables | 109.4 [93.8–125.0] | 109.4 [109.4–109.4] |

## Phase 2 prelude qualification

The Step 5 image submitted for review contains 13,176 bytes. Its Windows x64 release CLI is 237,568 bytes stripped. Isolated allocator-inclusive published boot uses 114,800 bytes, with 85,628 requested at publication and a requested startup peak of 95,353 bytes. The Core-Minimal ceilings are 320,000 and 128,000 bytes.

The submitted image and the review follow-up passed `prelude-check` and `prelude-test` under GCC, MSVC and Clang ASan. GCC passed `test` (13/13), `test-general` (12/12) and `test-wide` (12/12). MSVC passed 13/13 and Clang ASan passed 12/12. The four target layouts, all 41 examples with the C11 bootstrap, and the embedding fixture passed. At submission, the shared corpus matched MRI 3.4.1 with both parsers across 98 groups, and the separate Integer/Float Range size differential matched 198 cases.

The closing library A/B compares the Range checkpoint against the final image with `Hash#any?`, restored C `Hash#to_a` and the exclusive Float Range rounding correction. Each workload ran four balanced subprocess pairs with the same compiler, cache size, checksum and exit checks.

| Workload | Range checkpoint CPU ms | Final CPU ms |
|---|---:|---:|
| Numeric | 1109.4 [1031.3–1250.0] | 1140.6 [984.4–1203.1] |
| Calls | 429.7 [359.4–453.1] | 453.1 [406.3–453.1] |
| Records | 828.1 [812.5–843.8] | 875.0 [859.4–906.3] |
| Wide loop | 46.9 [46.9–62.5] | 46.9 [46.9–62.5] |
| Instance variables | 101.6 [78.1–125.0] | 109.4 [93.8–125.0] |

Records used 5.7% more median CPU in this window. The other CPU ranges overlap. The existing workloads reflect process and VM behavior with the prelude installed. The targeted Hash pair-materialization trial below records the cost of moving the conversion itself.

The phase-level A/B uses the preserved Windows x64 release binary from the first Phase 2 checkpoint, `46db6d5`, and the final release. Four balanced pairs per workload checked the same exit status and checksum. This window includes the bytecode, executor, GC, lookup and prelude changes since that checkpoint.

| Workload | `46db6d5` CPU ms | Final CPU ms |
|---|---:|---:|
| Numeric | 2367.2 [2296.9–2390.6] | 1117.2 [984.4–1187.5] |
| Calls | 781.3 [750.0–812.5] | 406.3 [390.6–421.9] |
| Records | 1046.9 [1015.6–1062.5] | 859.4 [734.4–921.9] |
| Wide loop | 93.8 [78.1–109.4] | 46.9 [15.6–62.5] |

Median CPU fell by 52.8% for numeric, 48.0% for calls, 17.9% for records and 50.0% for wide. See the separate [LuaJIT comparison](#interpreter-comparison) for the cross-interpreter ratio.

## Phase 2 Range iteration and size

This window adds Range iteration with raw Integer stepping and Ruby successor dispatch, deferred Enumerator size, `Range#to_a`, and `Integer#succ`/`next`. Both arms used the same experimental `Hash#to_a` described below. MinGW GCC 16.2.0/UCRT release builds ran four balanced checked pairs on the same Windows x64 host with 64 cache entries.

| Workload | Control CPU ms | Candidate CPU ms |
|---|---:|---:|
| Numeric | 1031.3 [1000.0–1234.4] | 1187.5 [1125.0–1265.6] |
| Calls | 460.9 [421.9–484.4] | 453.1 [421.9–468.8] |
| Records | 898.4 [859.4–906.3] | 835.9 [796.9–875.0] |
| Wide loop | 54.7 [46.9–62.5] | 62.5 [62.5–62.5] |
| Instance variables | 117.2 [93.8–125.0] | 125.0 [109.4–140.6] |

All CPU ranges overlap or touch. The prelude grew from 9,367 to 12,803 bytes, the stripped CLI from 232,448 to 236,032 bytes, and allocator-inclusive boot from 106,608 to 114,800 bytes.

## Phase 2 Hash pair materialization trial

An experimental Ruby `Hash#to_a` used the internal ordered C iterator to invoke a prelude block once per pair. Four balanced pairs each converted a Hash of 128 entries 1,500 times and checked the checksum `192000`. Whole-process wall time rose from **75.2 [72.5–78.6] ms** with C materialization to **199.2 [161.8–247.2] ms** with the prelude loop on the same Windows x64 host. The release CLI stayed at 232,448 bytes stripped, while allocator-inclusive boot went from 102,512 to 106,608 bytes. Keep pair materialization in C. The prelude uses that ordered iterator for the pattern and block forms of `Hash#any?`, where the method already invokes a callback for each tested entry.

## Phase 2 Array and Enumerable mapping

The control includes `Comparable` and `Integer#times`. The candidate installs `map` and `collect` for Enumerable and Array. MinGW GCC 16.2.0/UCRT release builds ran four balanced checked pairs on Windows x64 with 64 cache entries. These workloads check changes in the existing corpus after installing the methods at boot.

| Workload | Control CPU ms | Candidate CPU ms |
|---|---:|---:|
| Numeric | 1203.1 [1156.3–1250.0] | 1101.6 [1062.5–1109.4] |
| Calls | 414.1 [375.0–421.9] | 437.5 [375.0–453.1] |
| Records | 875.0 [796.9–921.9] | 812.5 [750.0–906.3] |
| Wide loop | 54.7 [31.3–62.5] | 54.7 [31.3–62.5] |
| Instance variables | 101.6 [93.8–125.0] | 125.0 [109.4–140.6] |

Numeric used 8.4% less median CPU in this window. The other CPU ranges overlap. The prelude grew from 8,134 to 9,085 bytes, the stripped CLI from 231,424 to 232,448 bytes, and published allocator-inclusive boot from 98,416 to 102,512 bytes. Requested boot allocation was 77,335 bytes. The GCC default suite passed and 84 prelude groups matched MRI 3.4.1 with Prism and `parse.y`.

## Phase 2 Comparable and Integer iteration

The control includes `Enumerable#each_with_object`. The candidate installs `Comparable` and `Integer#times`. MinGW GCC 16.2.0/UCRT release builds ran four balanced checked pairs on Windows x64 with the same 64-entry cache. Results for the existing workloads include changes in dispatch and boot state. The workloads do not isolate the cost of the new methods.

| Workload | Control CPU ms | Candidate CPU ms |
|---|---:|---:|
| Numeric | 1148.4 [1093.8–1234.4] | 1132.8 [1078.1–1218.8] |
| Calls | 437.5 [390.6–453.1] | 414.1 [406.3–437.5] |
| Records | 804.7 [703.1–843.8] | 882.8 [859.4–937.5] |
| Wide loop | 54.7 [46.9–62.5] | 39.1 [15.6–62.5] |
| Instance variables | 101.6 [62.5–140.6] | 109.4 [109.4–125.0] |

Records used 9.7% more median CPU in this window. The other CPU ranges overlap. The prelude grew from 3,770 to 8,134 bytes, the stripped CLI from 225,280 to 231,424 bytes, and published allocator-inclusive boot from 86,128 to 98,416 bytes. Requested boot allocation was 74,659 bytes. The GCC default suite passed and 79 prelude groups matched MRI 3.4.1 with Prism and `parse.y`.

## Phase 2 receiver-sized Enumerators

The control includes `grep` and `grep_v`. The candidate adds `Enumerable#each_with_object`, a checked receiver `size` for its Enumerator, and unknown size for Enumerators derived by supplying extra arguments to `each`. Both builds use the 64-entry cache and MinGW GCC 16.2.0/UCRT release optimization on the same Windows x64 host. Four balanced subprocess pairs per workload checked their checksums and exit status.

| Workload | Control CPU ms | Candidate CPU ms |
|---|---:|---:|
| Numeric | 1156.3 [1078.1–1171.9] | 1109.4 [1078.1–1109.4] |
| Calls | 421.9 [421.9–437.5] | 382.8 [375.0–437.5] |
| Records | 828.1 [812.5–828.1] | 820.3 [812.5–843.8] |
| Wide loop | 62.5 [46.9–78.1] | 46.9 [46.9–62.5] |
| Instance variables | 109.4 [109.4–109.4] | 101.6 [93.8–109.4] |

The CPU ranges overlap or touch in every comparison. A separate probe constructed 1,500 Enumerators over a 64-element Array, consumed each with a fresh accumulator and queried its size. Ruby Core and MRI 3.4.1 returned `291000`. Three instrumented candidate runs counted 2,562 to 4,000 lookup collisions on that probe.

The prelude image grew from 3,482 to 3,770 bytes. Both stripped CLIs measured 225,280 bytes. Allocator-inclusive boot increased from 82,032 to 86,128 bytes and requested boot allocation from 64,525 to 65,549 bytes. Both published budgets remain within Core-Minimal.

## Phase 2 prelude pattern filters

The first step 5 candidate adds `Enumerable#grep` and `grep_v` with a C append shared by `Array#<<`. The control is the end of step 4 with 64 cache entries. MinGW GCC 16.2.0/UCRT release builds on the same Windows x64 host ran four balanced pairs per workload. Each run checked the full checksum and status. The methods increase the prelude image from 2,502 to 3,482 bytes.

| Workload | Control CPU ms | Candidate CPU ms |
|---|---:|---:|
| Numeric | 1085.9 [1078.1–1156.3] | 1101.6 [1078.1–1187.5] |
| Calls | 414.1 [390.6–437.5] | 421.9 [406.3–437.5] |
| Records | 828.1 [812.5–843.8] | 843.8 [812.5–875.0] |
| Wide loop | 54.7 [31.3–62.5] | 46.9 [46.9–62.5] |
| Instance variables | 109.4 [93.8–109.4] | 109.4 [93.8–109.4] |

CPU ranges overlap in all five workloads. A dedicated probe called each filter 1,500 times on a 160-element Array with a Ruby `===` method. Ruby Core and MRI 3.4.1 returned `243000`. The three instrumented candidate runs on that probe counted 2,863 to 5,036 collisions. Instrumented runs of the existing `numeric` and `calls` workloads also varied by process. The cache still uses the 64-entry configuration from step 4.

The stripped CLI grew from 223,744 to 225,280 bytes. Published allocator-inclusive heap rose from 77,936 to 82,032 bytes, and requested boot allocation rose from 62,040 to 64,525 bytes. Both published budgets remain within Core-Minimal.

## Phase 2 guarded sends and object shapes

The first step 4 implementation is the candidate in this historical window. Its shaped tables allocated a separate inline tail. The review follow-up uses the existing table payload and keeps the dictionary allocation size after conversion.

The dispatch comparisons start with the safepoint checkpoint at `e976665`. The first candidate keys `OP_SEND` cache entries by code and logical PC while sharing the existing 32-entry budget. The second candidate adds same-frame public Fixnum sends and guarded multiplication and modulo. The full candidate also includes instance-variable bytecode and storage.

The shape comparison uses the same full candidate with `RB_IVAR_SHAPES=OFF` as its dictionary control. The checked workload retains 30,000 four-field records through construction and a separate read pass. Each `compare-cli.ps1` window runs four balanced fresh-process pairs on Windows x64 with an Intel Celeron G1840, MinGW GCC 16.2.0/UCRT and release optimization. Each run checks stdout, stderr and the process exit status.

The isolated dispatch windows measured median CPU milliseconds, with each comparison using its own control samples.

| Workload | Safepoints to site cache | Site cache to guards |
|---|---:|---:|
| Numeric | 1710.9 → 1750.0 | 1773.4 → 1289.1 |
| Calls | 562.5 → 593.8 | 570.3 → 460.9 |
| Records | 984.4 → 921.9 | 945.3 → 875.0 |
| Wide loop | 125.0 → 62.5 | 93.8 → 62.5 |

The site-cache window was mixed. The guard window reduced median CPU by 27.3% for numeric, 19.2% for calls and 7.4% for records. The short wide loop is sensitive to the 15.625 ms CPU timer granularity.

The full candidate versus `e976665` measured milliseconds as median [min–max].

| Workload (checksum) | Control wall | Candidate wall | Control CPU | Candidate CPU |
|---|---:|---:|---:|---:|
| Numeric (245382) | 3108.8 [2528.9–3625.3] | 1846.7 [1724.9–1976.4] | 1750.0 [1656.3–1812.5] | 1304.7 [1265.6–1359.4] |
| Calls (269037) | 826.6 [731.8–926.4] | 762.7 [590.8–1041.0] | 593.8 [578.1–609.4] | 476.6 [453.1–515.6] |
| Records (165370) | 1435.1 [1325.2–2132.6] | 1276.9 [1043.3–1942.3] | 960.9 [921.9–1078.1] | 882.8 [828.1–921.9] |
| Wide loop (935003) | 136.6 [99.5–151.5] | 90.3 [72.9–123.5] | 93.8 [78.1–93.8] | 62.5 [46.9–62.5] |

For the instance-variable workload (450314970), the dictionary and shape arms recorded 2,190,074 instructions and 12 collections each. The whole-state requested peak fell from **5,848,118 to 4,890,198 bytes** (16.4%). Median CPU went from 132.8 [93.8–156.3] to 109.4 [78.1–125.0] ms with overlapping ranges. Median wall went from 228.1 [157.7–301.0] to 150.2 [114.5–302.8] ms.

The stripped CLI grew from **218,624 to 223,232 bytes**. The full candidate is 275,660 bytes unstripped with `.text` at 186,736 and `.rdata` at 21,128. Published boot used **77,936 bytes allocator-inclusive**, with 59,736 requested and 63,990 at startup requested peak. The shape registry is allocated on demand during instance-variable writes. Both published budgets are within the Core-Minimal ceilings of 320,000 and 128,000 bytes.

The GC pressure observer reported 81 completed cycles, 65,676 polls and a maximum of 256 work units per step in both arms. Requested peak rose by eight bytes in this fixture. Whole-poll p99 was 2.4 µs in the control and 2.2 µs in the candidate. Lookup instrumentation still reported 72 bytes per entry and a 32-entry capacity.

In a separate six-pair window, the first step 4 candidate and MRI 4.0.9 x64/UCRT without YJIT both returned `450314970` for `ivars.rb`. Whole-process median wall time was 117.85 ms for Ruby Core and 268.52 ms for MRI. Median compile and evaluation time after initialization was 97.25 ms and 13.55 ms respectively. These windows used the same source and separately sampled their own boundaries.

The Windows working set with 30,000 rooted records was 10.60 MiB for Ruby Core and 19.91 MiB for MRI. From the published-process startup snapshot, the median per-process increase was 5.71 MiB and 3.15 MiB respectively. The corresponding private commitment increases were 5.89 MiB and 4.85 MiB. The working set includes shared pages. `ObjectSpace.memsize_of` reported 80 bytes per MRI record and 302,712 bytes for the array. These figures describe their respective measurement boundaries and aggregate workload costs.

```powershell
cmake --preset release -B build/ivar-dictionary -DRB_IVAR_SHAPES=OFF
cmake --build build/ivar-dictionary
cmake --build --preset release
./benchmarks/compare-cli.ps1 -Baseline build/ivar-dictionary/ruby-core.exe -Candidate build/release/ruby-core.exe -Workload ivars
```

### Step 4 review follow-up

The same 30,000-record probe measured whole-state requested peak bytes. A second run added a fifth field with value zero and read it into the checksum, exercising conversion on each shaped record. Every arm returned `450314970`.

| Fields per record | First step 4 candidate | Revised shapes | Revised dictionaries |
|---|---:|---:|---:|
| Four | 4,890,198 | 3,930,166 | 5,848,118 |
| Five | 8,730,281 | 7,770,313 | 7,768,265 |

Four-field shapes save 32 bytes per table against the first candidate and cover the first record too. The five-field delta between the revised shapes and dictionary builds is the 2,048-byte registry. Both arms in each revised workload match on instruction and collection counts. The revised stripped executable is 223,744 bytes and allocator-inclusive published boot is 77,936 bytes.

Four balanced pairs against the first step 4 candidate produced these median CPU milliseconds. The ranges overlap or touch in all five workloads.

| Workload | First step 4 | Review follow-up |
|---|---:|---:|
| Numeric | 1242.2 | 1226.6 |
| Calls | 445.3 | 437.5 |
| Records | 867.2 | 890.6 |
| Wide loop | 54.7 | 54.7 |
| Instance variables | 109.4 | 109.4 |

The revised lookup observer counted complete workload executions with results checked and counters reset after boot.

| Workload | Hits | Misses | Collisions | Sweep bypasses |
|---|---:|---:|---:|---:|
| Numeric | 4,918,785 | 3,350,182 | 3,341,949 | 31,029 |
| Calls | 1,656,189 | 658,874 | 655,488 | 12,935 |
| Instance variables | 380,699 | 58,911 | 58,836 | 10,395 |

Collisions are a subset of misses. These counts describe the shared 32-entry cache in the revised build. Measuring the effect of the site key or cache capacity requires a separate A/B.

The revised build and the portable MRI 3.4.1 x64/UCRT release were also checked in six balanced pairs with YJIT disabled on MRI. For `ivars.rb`, median compile and evaluation time after initialization was 92.79 [90.17–98.15] ms for Ruby Core and 23.09 [22.84–24.60] ms for MRI. Whole-process wall medians were 116.23 [109.64–155.29] ms and 1545.77 [1530.91–1585.80] ms respectively in this window. The separately measured whole-process boundary includes initialization and teardown of each specific executable.

### Call-cache capacity

The step 4 follow-up held the source, compiler, optimization flags and prelude constant and built with 32, 64, 128 and 256 entries. On the same Windows x64 host, each workload ran in eight fresh processes per capacity. The four capacities occupied each position twice in a balanced order. All 160 runs returned the expected checksum. Median process CPU time in milliseconds is shown below.

| Workload | 32 | 64 | 128 | 256 |
|---|---:|---:|---:|---:|
| Numeric | 1289.1 | 1109.4 | 1125.0 | 1062.5 |
| Calls | 437.5 | 406.3 | 421.9 | 414.1 |
| Records | 875.0 | 812.5 | 820.3 | 828.1 |
| Wide loop | 46.9 | 46.9 | 54.7 | 62.5 |
| Instance variables | 109.4 | 109.4 | 117.2 | 109.4 |

The 64-entry build reduced median CPU by 13.9% for numeric and 7.1% each for calls and records. The corresponding wall medians went from 1519.2 to 1259.7 ms, 503.8 to 478.3 ms, and 919.3 to 863.4 ms. CPU ranges overlapped in those three comparisons. The short wide and instance-variable cases are sensitive to the 15.625 ms CPU timer resolution.

In three separate instrumented runs per capacity, median collisions as a share of non-bypassed lookups were 37.10%, 19.27%, 9.64% and 1.21% for numeric, and 28.82%, 10.31%, 1.03% and less than 0.01% for calls. For instance variables, counts varied across processes. The 32-entry build had 2 to 58,835 collisions and the 64-entry build had 58,832 to 117,666, with equal CPU medians in the timing window.

The default is 64. It adds 2,304 requested bytes over 32 entries and published allocator-inclusive boot stayed at 77,936 bytes. The 128- and 256-entry builds measured 86,128 and 94,320 bytes at that boundary and gave mixed median CPU results relative to 64. All four stripped binaries measured 223,744 bytes. To reproduce a capacity in a separate optimized build, configure `cmake --preset tools -B build/cache-64 -DRB_CALL_CACHE_SIZE=64`. Existing CMake build directories retain their cached setting until reconfigured.

## Phase 2 VM safepoints

The control is the Step 3a remembered-register build, freshly rebuilt and matched to its previous release `.text` hash. Both arms used the `tools` preset with release optimization on Windows x64, Intel Celeron G1840, MinGW GCC 16.2.0/UCRT. The runtime source delta was the polling schedule in `src/rb_vm.c`. The generated prelude matched byte for byte. The observer saw every scheduled poll through the existing collector linkage.

`benchmarks/compare-cli.ps1` validated all 32 child processes in four sequential pairs per workload (AB, BA, BA, AB). Times are whole-process milliseconds, median [min–max]. Child CPU time has 15.625 ms resolution.

| Workload (checksum) | Control wall | Safepoint wall | Control CPU | Safepoint CPU |
|---|---:|---:|---:|---:|
| Numeric (245382) | 1977.8 [1961.5–1989.7] | 1874.7 [1870.4–2046.5] | 1867.2 [1812.5–1937.5] | 1804.7 [1796.9–1906.3] |
| Calls (269037) | 701.7 [675.7–943.1] | 648.6 [634.0–664.8] | 632.8 [625.0–640.6] | 617.2 [562.5–640.6] |
| Records (165370) | 1220.4 [993.7–2982.1] | 1007.4 [964.3–1424.9] | 976.6 [890.6–1109.4] | 953.1 [906.3–1046.9] |
| Wide loop (935003) | 112.2 [101.7–171.4] | 112.1 [105.8–117.2] | 85.9 [78.1–93.8] | 93.8 [78.1–93.8] |

Median CPU fell 2.4–3.3% in numeric, calls and records. The wide workload's median CPU rose by less than one timer tick and its wall median was nearly identical. CPU ranges overlapped in all four workloads. Only the calls wall ranges separated in this window.

All eight `ruby-measure timing` workloads kept the same instruction counts. Idle polls fell from 204,653 to 49,001 in `prelude_find` and from 465,748 to 444,428 in the observer's `numeric` workload. The requested peak rose from 142,176 to 163,192 bytes in `keywords_forwarding`, from 115,144 to 130,811 in `binding_fiber_enumerator_native` and from 96,159 to 112,375 in `prelude_find`. These are transient workload peaks. The published boot heap stayed at **77,936 allocator-inclusive bytes** (59,728 requested and 63,982 at startup peak).

The heap-ring `pressure` driver polls explicitly and uses the same schedule in both arms. Both completed 81 cycles in 65,676 polls with a longest completed-cycle gap of 1,136 polls, a 521,360-byte requested peak and at most 256 work units per step. Whole-poll p99 was 2.3 µs in both arms. The observed maximum moved from 62.1 to 1,172.3 µs and completed-cycle wall p99 from 489.8 to 2,143.1 µs in this window. The CLI footprint was **218,624 bytes stripped** and 270,315 unstripped in both arms, with 182,288 bytes of `.text` and 20,936 of `.rdata`.

## Phase 2 remembered Fiber registers

The control is the Step 2a C11 `switch` executor. Both arms used the `tools` preset with release optimization on Windows x64, Intel Celeron G1840, MinGW GCC 16.2.0/UCRT. The control CLI's `.text` matched the prior release, and the candidate generated the same prelude. The candidate defers shading for plain active registers during roots and mark and drains remembered Fibers during remark. Both arms poll per step and keep the same call and unwind paths.

`benchmarks/compare-cli.ps1` validated all 32 child processes in four pairs per workload (AB, BA, BA, AB). Times are whole-process milliseconds, median [min–max]. Child CPU time has 15.625 ms resolution.

| Workload (checksum) | Control wall | Remembered wall | Control CPU | Remembered CPU |
|---|---:|---:|---:|---:|
| Numeric (245382) | 2611.6 [2426.4–3548.0] | 3066.3 [2193.3–4238.6] | 1898.4 [1765.6–2031.3] | 1843.8 [1765.6–1906.3] |
| Calls (269037) | 798.8 [753.0–1566.2] | 924.1 [717.7–1360.7] | 609.4 [562.5–671.9] | 585.9 [546.9–687.5] |
| Records (165370) | 1272.8 [1061.6–2000.1] | 1040.3 [991.0–1088.8] | 984.4 [968.8–1031.3] | 914.1 [859.4–1031.3] |
| Wide loop (935003) | 113.1 [109.3–165.6] | 102.6 [100.4–154.3] | 101.6 [93.8–109.4] | 93.8 [62.5–93.8] |

Median CPU fell in all four workloads. Wall medians were mixed and each workload's ranges overlapped on both metrics. The eight `ruby-measure timing` workloads kept the same instruction counts. Rescans increased total GC work from 537,865 to 548,804 units in `containers` and from 363,607 to 375,282 in `keywords_forwarding`. The latter's requested peak rose from 137,528 to 142,176 bytes.

The separate heap-ring `pressure` run completed 81 cycles in 65,676 polls in both arms, with a longest completed-cycle gap of 1,136 polls, 16 injected recoveries and a maximum step of 256 units. The requested peak went from 521,344 to 521,360 bytes. Whole-poll p99 was 2.3 µs in both arms and the observed maximum went from 93.3 to 120.6 µs. Completed-cycle wall p99 went from 516.7 to 500.3 µs. These are measurements of this run.

The stripped CLI went from 217,600 to **218,624 bytes**, the unstripped CLI from 269,291 to 270,315 and `.text` from 181,712 to 182,288. `.rdata` was 20,936 bytes in both. The published allocator-inclusive boot heap was **77,936 bytes** in both arms. Published requested heap went from 59,712 to 59,728 and startup requested peak from 63,966 to 63,982.

## Phase 2 computed goto trial

The two `tools` builds used MinGW GCC 16.2.0/UCRT on the same Windows x64 Celeron G1840 host. The labels-as-values prototype shared the handlers and decoder with the C11 `switch`, with a fetch and indirect jump at each dispatch site in source. Both arms preserved the call trampoline, barriers and per-step GC polling. The `switch` build matched the Step 2a executable's `.text` hash. Its generated prelude matched the labels arm byte for byte.

`benchmarks/compare-cli.ps1` validated all 32 child processes in the same four-pair order (AB, BA, BA, AB). Numbers are whole-process milliseconds, median [min–max]. CPU time is quantized in 15.625 ms increments.

| Workload (checksum) | Switch wall | Labels wall | Switch CPU | Labels CPU |
|---|---:|---:|---:|---:|
| Numeric (245382) | 3054.6 [2519.4–3586.4] | 3194.2 [2398.7–3567.0] | 1835.9 [1750.0–1937.5] | 1882.8 [1859.4–2000.0] |
| Calls (269037) | 723.5 [696.7–1192.0] | 823.4 [788.6–834.5] | 617.2 [593.8–671.9] | 601.6 [593.8–640.6] |
| Records (165370) | 1315.7 [1185.9–1474.7] | 1232.1 [1135.4–1936.5] | 976.6 [875.0–1015.6] | 929.7 [906.3–968.8] |
| Wide loop (935003) | 125.5 [107.2–204.2] | 131.3 [106.5–172.3] | 78.1 [78.1–125.0] | 93.8 [62.5–109.4] |

The labels prototype passed all 13 GCC CTest checks, including an added trial fixture that exercises a reserved opcode and out-of-range opcodes after an ordinary instruction. Both arms published a boot heap of 77,936 allocator-inclusive bytes. Deterministic counts matched in all eight `timing` and three `fast` observer workloads.

The timing ranges overlap for both metrics on all four workloads. The trial increased the stripped CLI from 217,600 to 232,960 bytes, the unstripped CLI from 269,291 to 284,829, `.text` from 181,712 to 196,176 and `.rdata` from 20,936 to 21,256. The **C11 switch remains the executor**. Revisit the dispatch extension after the collector's polling changes can be measured independently.

## Phase 2 portable C dispatch

Control and candidate were freshly built with the `tools` preset (release optimization) on Windows x64, Intel Celeron G1840, MinGW GCC 16.2.0/UCRT. Both use the live 32-bit instruction slots and generate byte-identical prelude images. The runtime source delta is the `switch` loop in `src/rb_vm.c`. Call resolution, logical PCs, the existing decoder, barriers and per-step GC polling follow the same paths in both arms.

`benchmarks/compare-cli.ps1` ran four sequential pairs (AB, BA, BA, AB) per workload and checked all 32 processes for the expected terminated output line, empty stderr and zero exit. Times are whole-process milliseconds, median [min–max]. Child CPU is measured in 15.625 ms increments on this host.

| Workload (checksum) | Control wall | Loop wall | Control CPU | Loop CPU |
|---|---:|---:|---:|---:|
| Numeric (245382) | 2225.3 [2213.3–2500.9] | 1913.5 [1896.7–1973.8] | 2117.2 [2046.9–2281.3] | 1796.9 [1781.3–1828.1] |
| Calls (269037) | 747.8 [728.1–1076.1] | 642.5 [631.4–662.9] | 695.3 [687.5–703.1] | 585.9 [578.1–609.4] |
| Records (165370) | 1032.8 [1019.4–1070.6] | 982.8 [955.6–1009.7] | 992.2 [968.8–1046.9] | 921.9 [906.3–937.5] |
| Wide loop (935003) | 126.7 [122.9–207.5] | 100.0 [98.8–110.4] | 125.0 [109.4–125.0] | 85.9 [78.1–93.8] |

The loop reduced median wall and CPU time on all four workloads in this window. The wide workload's short CPU times make the percentage sensitive to quantization. The eight GC-observer `timing` workloads matched on instruction and GC counts, including idle poll samples. The three lookup-observer `fast` workloads matched on their deterministic counters, including cache and guard events.

The stripped CLI went from 217,088 to **217,600 bytes**, unstripped from 268,743 to 269,291, `.text` from 181,392 to 181,712 and `.rdata` stayed at 20,936. The isolated allocator-inclusive published boot heap was **77,936 bytes** in both arms, with 59,712 requested bytes at publication and 63,966 at startup peak. Sizes are decimal bytes. This comparison measures the portable C dispatch delta on one Windows host.

## Phase 2 live bytecode

The 32-bit slots now run in the C interpreter. The control is the previous `phase-2` commit `46db6d5`, with uniform-width packing and the same control-flow checks. Windows x64, Intel Celeron G1840, MinGW GCC 16.2.0/UCRT; same release preset, optimization flags, prelude and dispatch settings in both arms. Only the instruction representation changed; neither arm uses a closed dispatch loop.

**Actual memory.** `ruby-measure-control frontend crt` (`test` preset) sampled the runtime allocator during compilation or image load. Peak is requested bytes for the whole state, including boot and the input source if applicable. Held is the whole state after collection with the compiled code rooted. Each case starts in a fresh state. Arrows are **uniform → slots**, in decimal bytes.

| Input | Peak | Held |
|---|---:|---:|
| `examples/hash_defaults.rb` (highest peak of 41) | 65,156 → 64,556 | 62,055 → 61,455 |
| `benchmarks/long/records.rb` (highest of seven benchmark files) | 77,800 → 76,040 | 71,873 → 70,113 |
| `symbols4096` | 701,096 → 699,752 | 489,158 → 487,814 |
| `locals300` | 114,086 → 113,766 | 90,574 → 90,254 |
| `branch512` | 170,357 → 170,789 | 93,117 → 93,549 |
| `benchmarks/bytecode/wide.rb` | 76,993 → 75,653 | 65,605 → 64,265 |
| Prelude image load | 66,968 → 66,320 | 66,024 → 65,376 |

The 41 example code trees occupy **8,536 instruction bytes** (was 9,848); the seven benchmark programs occupy **9,616** (was 15,236). Actual storage matches the prototype below plus four bytes per code object that has a WIDE tail: the 47 grammar cases occupy 9,324 bytes and the three synthetic cases 53,812. The synthetic aggregate improves even though `branch512` alone grows. Boot changed from 60,036 to **59,712 requested bytes** and its startup requested peak from 64,290 to **63,966**. The isolated allocator-inclusive published heap stayed **77,936**. The stripped release CLI grew 1,024 bytes to **217,088**; unstripped 268,743, `.text` 181,392, `.rdata` 20,936.

**Checked execution.** [`benchmarks/compare-cli.ps1`](../../benchmarks/compare-cli.ps1) launches fresh processes sequentially in four pairs (AB, BA, BA, AB) per workload. Each must return its exact checksum, one terminated line, no stderr and exit zero. Times include startup, compile, execute, output and teardown. Milliseconds; each cell is median [min–max]. Child CPU on this host has 15.625 ms granularity. The three original programs use their full default counts; the additional `wide` program performs 100,000 iterations with temporaries above register 255 (28 paired WIDE and four WIDE16 slots in the compiled program).

| Workload (checksum) | Uniform wall | Slots wall | Uniform CPU | Slots CPU |
|---|---:|---:|---:|---:|
| Numeric (245382) | 3845 [2885–4893] | 2962 [2637–3534] | 2320 [2234–2453] | 2008 [1922–2125] |
| Calls (269037) | 871 [861–886] | 823 [789–862] | 758 [719–781] | 688 [641–719] |
| Records (165370) | 1338 [1198–1402] | 1194 [1146–1419] | 1063 [1016–1078] | 1008 [984–1063] |
| Wide loop (935003) | 132 [117–244] | 138 [134–167] | 102 [94–109] | 117 [109–141] |

**Decision:** replace the uniform packer. Instruction storage fell on the example and benchmark corpora, and the three original workloads used less median CPU in this window. Frequent WIDE fetches cost more on the dedicated loop; keep it in future comparisons. Wall ranges overlap on three workloads. This is an encoding A/B on one machine, not a LuaJIT ratio or a general speed guarantee. Reproduce with `./benchmarks/compare-cli.ps1 -Baseline <old-release.exe> -Candidate <new-release.exe>` and the `frontend crt` commands below.

## Phase 2 bytecode experiment

First Phase 2 checkpoint (`46db6d5`), Windows x64, MinGW GCC 16.2.0/UCRT, `test` preset (minimum word width one). `ruby-measure-control frontend crt` first compiled using uniform-width packing. After recording the compile peak, it encoded the reachable code objects in tool-owned memory and decoded every instruction back to its original opcode and three operands. The unit of comparison below is **bytes of instruction storage**, including all extension words; headers, constants, metadata, temporary buffers and allocator backing are separate.

| Inputs | Logical instructions | Uniform packer | 32-bit prototype |
|---|---:|---:|---:|
| All 41 examples | 2,134 | 9,848 | 8,536 |
| Seven Ruby benchmark programs (`long/`, `lua_compare/`) | 2,404 | 15,236 | 9,616 |
| 47 shared Phase 1 grammar cases | 2,308 | 13,260 | 9,312 |
| Loaded two-file prelude, including installation wrapper | 260 | 1,364 | 1,040 |
| `symbols4096`, `locals300`, `branch512` together | 6,759 | 54,072 | 53,800 |

The candidate stores one 32-bit slot per instruction. Branch and metadata operands count instructions and 16-byte records respectively. Large operands use a `WIDE` slot pointing into a tail after the last addressable instruction. The first trial spent two tail words on every wide 16-bit triple and grew the synthetic group to **76,972 bytes**. In 5,793 of those instructions only two 16-bit fields were needed. Carrying the opcode in the slot and the pair in one tail word brought the group down to **53,800**. None of the 41 examples needed extensions. Repeat with the following commands from the repository root (expand the globs into file arguments on shells that don't do this automatically):

```sh
build/test/ruby-measure-control frontend crt examples/*.rb
build/test/ruby-measure-control frontend crt benchmarks/long/*.rb benchmarks/lua_compare/*.rb
```

With the uniform packer the highest requested compile peak among the examples was **65,156 bytes** (`hash_defaults.rb`); `symbols4096` reached **701,096**, and loading the prelude reached **66,968**. These are whole-state high-water marks, including the source where applicable. The prototype was outside that allocation interval and did not execute timed workloads.

The production release CLI with the shared sealing checks measured **216,064 bytes stripped**, 267,657 unstripped (`.text` 180,560 / `.rdata` 20,904), using the Phase 1 strip procedure. The isolated published boot heap was **77,936 bytes** (60,036 requested), as in Phase 1.

## Phase 1 Windows x64 measurement

MinGW GCC 16.2.0/UCRT, Ninja release preset, same flags and boundaries as the Phase 0 table. The two-file v2 prelude image is **2,502 bytes** and is included in the CLI.

| Measurement | Phase 1 bytes | Change from Phase 0 |
|---|---:|---:|
| Whole CLI, GNU `objcopy --strip-all` | 215,040 | +30,208 |
| CLI before stripping | 266,266 | +33,017 |
| `.text` / `.rdata` | 179,632 / 20,824 | +26,080 / +3,888 |
| `boot_published` requested | 60,036 | +8,476 |
| `boot_published` isolated allocator-inclusive | 77,936 | +8,192 |

`ruby-measure-control memory winheap` reported 624 live allocations, 77,824 committed bytes plus 112 bytes of tracker context. Startup transient requested peak was **64,290 bytes**. The measured stripped CLI and allocator-inclusive boot are within the Core-Minimal ceilings of 320,000 and 128,000 bytes respectively. No Phase 1 timing comparison was made.

In the separate retained-graph workload, `parked_again` held 176,489 requested bytes (221,296 allocator-inclusive). After dropping handles and closing the application scope, the live state held 65,057 requested bytes; the private allocator still retained its committed backing. These are workload measurements, not boot costs. No JIT code pages were allocated.

## Phase 0 Windows x64 baseline

Native MinGW GCC 16.2.0/UCRT, Ninja, CMake release preset: C11, `-O2` hot, `-Os` for `rb_compile.c` and `rb_image.c`, cache 32, fast Fixnum on, minimum word width one. The CLI includes the runtime frontend and the 633-byte logical prelude image. No sanitizer, observer, ASM or JIT. The following are measurements, not predictions for other compilers/ABIs.

| Measurement | Bytes | Boundary |
|---|---:|---|
| Shipping CLI after GNU `objcopy --strip-all` | 184,832 | Entire PE file, not just loadable sections |
| CLI before stripping | 233,249 | Release executable; debug-profile artifacts are separate |
| `.text` / `.rdata` | 153,552 / 16,936 | Individual PE section sizes (`size -A`) |
| `boot_published` requested | 51,560 | Published state, not peak or post-workload retention |
| `boot_published` isolated allocator-inclusive | 69,744 | Committed private-heap mappings **plus tracker context** |

The historical selected CLI was **235,473 whole-file bytes** in its own build. It is not a stripped Phase 0 budget baseline. Use the same compiler/linker/profile for deltas. For ELF report `.text`/`.rodata`; for Mach-O identify the corresponding code/constant sections and count the complete target-architecture executable. If a profile requires a separate module, count its stripped shipping size too. Record linked platform services, debug symbols and strip tool. The [profile ceilings](PLAN.md) are decimal bytes, not KiB.

```sh
cmake --preset test
cmake --build --preset test
build/test/ruby-measure-control memory crt
build/test/ruby-measure-control frontend crt examples/*.rb
build/test/ruby-measure pressure
build/test/ruby-measure-lookup fast
```

CTest supplies the complete example argument list without shell globbing. On Windows add `.exe` where required. `ruby-measure-control memory winheap` walks an isolated moving heap, including resize overlap, retained free capacity and mappings. `memory crt` reports requested and allocator-reported usable bytes; usable bytes **do not** measure hidden shared allocator backing. No POSIX isolated-heap-equivalence claim is made. `--stats` reports requested bytes only. The retained scenario grows stacks, parks Fiber/Enumerator graphs, resumes and re-parks them, drops roots, collects and closes. Startup peak and parked/after-close backing are separate from the published boot number. The measurement process's static sample buffers and native stack are not part of the runtime allocator.

`ruby-measure` contains GC hooks; `ruby-measure-lookup` contains lookup/Fixnum hooks. Neither is the performance control. Run pressure under sustained allocation and mutation; the fixture injects recovery at the next marking opportunity after each scheduled threshold. Record completed cycles, work units, longest progress gap and whole-poll/cycle distributions. A work budget is not a bound on elapsed pause time. Timing with ASan, heap walks or observations is diagnostic; do not substitute it for uninstrumented timings. `process-startup` measures Windows child creation through exit; `timing` and `frontend crt` use the native monotonic clock on POSIX.

## Interpreter comparison

The [paired corpus](../../benchmarks/lua_compare/README.md) contains authored numeric, calls and records programs. LuaJIT must use `-joff`; each Lua program additionally checks disabled JIT status. Define `R = median Ruby Core wall / median LuaJIT -joff wall` within a workload: a value of 2 means Ruby Core took twice as long. Pin executable versions, work counts, checksums, CPU architecture, compiler/profile and commit. Time the actual CLI, not a package-manager shim. Keep deterministic counters in separate runs.

The review follow-up and the submitted Phase 2 release both used MinGW GCC 16.2.0/UCRT and 64 cache entries on Windows x64, against LuaJIT 2.1.1788460057 with `-joff`. Each window ran four balanced pairs per workload and checked the default checksums. Wall time in milliseconds includes process creation, compilation, execution, output and teardown. The review follow-up measured the following.

| Workload | Ruby Core median [range] | LuaJIT `-joff` median [range] | R |
|---|---:|---:|---:|
| Numeric | 1285.6 [1233.7–1309.4] | 89.8 [86.0–96.5] | 14.32 |
| Calls | 554.2 [470.5–1296.9] | 59.5 [40.3–138.8] | 9.32 |
| Records | 1004.7 [979.7–1106.2] | 51.5 [49.5–56.6] | 19.50 |

The submitted release ran in a separate window.

| Workload | Ruby Core median [range] | LuaJIT `-joff` median [range] | R |
|---|---:|---:|---:|
| Numeric | 1290.8 [1228.0–1355.9] | 95.5 [87.9–117.1] | 13.52 |
| Calls | 480.7 [474.5–541.1] | 45.0 [41.7–110.9] | 10.69 |
| Records | 1025.7 [955.6–1117.3] | 62.3 [49.5–91.8] | 16.45 |

The final ratios remain above the `2–4` hypothesis on all three workloads. The [same-engine A/B](#phase-2-prelude-qualification) quantifies the accumulated CPU improvements over `46db6d5` without using the LuaJIT denominator.

The Phase 2 step 4 candidate ran in a separate Windows x64 window against LuaJIT 2.1.1788460057 with `-joff`. Four balanced pairs per workload checked the default checksums. Wall time in milliseconds includes process creation, compile, execution, output and teardown.

| Workload | Ruby Core median [range] | LuaJIT `-joff` median [range] | R |
|---|---:|---:|---:|
| Numeric | 1609.1 [1296.7–2790.7] | 87.1 [82.3–216.5] | 18.47 |
| Calls | 504.7 [460.2–554.4] | 49.3 [43.0–123.5] | 10.24 |
| Records | 1399.2 [1271.8–1475.4] | 68.4 [49.5–165.9] | 20.46 |

The historical Windows x64 window below used the **lazy-environment** revision and three balanced rounds per workload and arm. The windows used different binaries and run conditions.

| Workload (default checksum) | Ruby Core median [range] | LuaJIT 2.1 `-joff` median [range] | R |
|---|---:|---:|---:|
| Numeric (245382) | 4017.2 [3266.5–4084.2] | 181.1 [130.3–214.1] | 22.2 |
| Calls (269037) | 1034.6 [976.7–1071.0] | 121.4 [94.0–139.1] | 8.5 |
| Records (165370) | 1378.0 [1331.8–1428.8] | 75.7 [73.6–84.8] | 18.2 |

Ruby/Lua lifecycle and scheduling costs were material; the legacy Lua numeric/calls/records count-one to full-time proxies were 31.7%, 57.5% and 164.5%. They are not startup corrections. Ruby dispatch, mutable strings, ordered Hashes and block semantics differ from Lua; checksum agreement is not identical work at the machine-instruction level. A prior short Assembly pilot and split-C comparison did not demonstrate a representative speed gain. Preserve those negative results.

For new comparisons, choose counts and a small balanced order before timing. Check each result/exit, run sequentially, report **all** medians/ranges and any invalid or inconclusive window; separate wall from CPU and cold startup from warm VM work. Do not pool languages, silently replace samples, or use CI timing as the performance gate. Keep the original recursive pairs; introduce separately named idiomatic `while` pairs for Phase 2. The [long suite](../../benchmarks/long/README.md) supplies independent Ruby-level search/sort/record/pipeline checksums. It does not establish universal MRI compatibility or LuaJIT/YJIT parity.
