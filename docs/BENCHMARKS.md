# Measurements and evidence boundaries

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

**Checked execution.** [`benchmarks/compare-cli.ps1`](../benchmarks/compare-cli.ps1) launches fresh processes sequentially in four pairs (AB, BA, BA, AB) per workload. Each must return its exact checksum, one terminated line, no stderr and exit zero. Times include startup, compile, execute, output and teardown. Milliseconds; each cell is median [min–max]. Child CPU on this host has 15.625 ms granularity. The three original programs use their full default counts; the additional `wide` program performs 100,000 iterations with temporaries above register 255 (28 paired WIDE and four WIDE16 slots in the compiled program).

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

The [paired corpus](../benchmarks/lua_compare/README.md) contains authored numeric, calls and records programs. LuaJIT must use `-joff`; each Lua program additionally checks disabled JIT status. Define `R = median Ruby Core wall / median LuaJIT -joff wall` within a workload: a value of 2 means Ruby Core took twice as long. Pin executable versions, work counts, checksums, CPU architecture, compiler/profile and commit. Time the actual CLI, not a package-manager shim. Keep deterministic counters in separate runs.

The last comparable historical Windows x64 window was the **lazy-environment** revision, not the final migrated tree. Three balanced rounds per workload/arm; times are milliseconds, including process creation, parse, execution, output and teardown. No new speed claim follows from Phase 0.

| Workload (default checksum) | Ruby Core median [range] | LuaJIT 2.1 `-joff` median [range] | R |
|---|---:|---:|---:|
| Numeric (245382) | 4017.2 [3266.5–4084.2] | 181.1 [130.3–214.1] | 22.2 |
| Calls (269037) | 1034.6 [976.7–1071.0] | 121.4 [94.0–139.1] | 8.5 |
| Records (165370) | 1378.0 [1331.8–1428.8] | 75.7 [73.6–84.8] | 18.2 |

Ruby/Lua lifecycle and scheduling costs were material; the legacy Lua numeric/calls/records count-one to full-time proxies were 31.7%, 57.5% and 164.5%. They are not startup corrections. Ruby dispatch, mutable strings, ordered Hashes and block semantics differ from Lua; checksum agreement is not identical work at the machine-instruction level. A prior short Assembly pilot and split-C comparison did not demonstrate a representative speed gain. Preserve those negative results.

For new comparisons, choose counts and a small balanced order before timing. Check each result/exit, run sequentially, report **all** medians/ranges and any invalid or inconclusive window; separate wall from CPU and cold startup from warm VM work. Do not pool languages, silently replace samples, or use CI timing as the performance gate. Keep the original recursive pairs; introduce separately named idiomatic `while` pairs for Phase 2. The [long suite](../benchmarks/long/README.md) supplies independent Ruby-level search/sort/record/pipeline checksums. It does not establish universal MRI compatibility or LuaJIT/YJIT parity.
