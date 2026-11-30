# Measurements and evidence boundaries

## Phase 2 bytecode experiment

First Phase 2 checkpoint, Windows x64, MinGW GCC 16.2.0/UCRT, `test` preset (minimum word width one). `ruby-measure-control frontend crt` first compiles using the production packer. After recording the compile peak, it encodes the reachable code objects in tool-owned memory and decodes every instruction back to its original opcode and three operands. The unit of comparison below is **bytes of instruction storage**, including all extension words; headers, constants, metadata, temporary buffers and allocator backing are separate.

| Inputs | Logical instructions | Current packer | 32-bit candidate |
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

With the production packer the highest requested compile peak among the examples was **65,156 bytes** (`hash_defaults.rb`); `symbols4096` reached **701,096**, and loading the prelude reached **66,968**. These are whole-state high-water marks, including the source where applicable. The candidate has not yet run inside that allocation interval or executed a timed workload.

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
