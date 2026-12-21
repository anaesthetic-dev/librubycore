# Master plan — Ruby Core

Build an embeddable Ruby 3.4 interpreter from scratch in C11/Assembly with an authored Ruby core library. The priority order is promised Ruby behavior, memory/state/native-boundary correctness, structural compactness, then speed. Dogfooding means improving the engine when Ruby library code is slow, not weakening observable semantics to fit a benchmark.

## Contract and budgets

No external Ruby or Python for bootstrap, regeneration, compilation or ordinary tests. The host C compiler builds our frontend/generator; the target toolchain builds and statically verifies target layouts. Do not borrow interpreter implementation code, parsers or generated tables from MRI, mruby, Prism, Lua or LuaJIT. Published standards data must have recorded provenance and a C-only transformation. Runtime `eval`/Binding, open classes and replaceable operators, authoritative closure cells, Fibers/Enumerators, incremental collection with OOM recovery, nonlocal transfers and the opaque public C boundary are mandatory. C, Assembly and optional JIT must implement one observable machine. Replace old mechanisms rather than accumulating production variants.

Budgets use **decimal bytes**. Measure the stripped shipping CLI including mandatory frontend, prelude and any required module. Report unstripped size and code/read-only sections separately. Published boot heap is allocator-inclusive, after `rb_open` and before application work. Report startup peak, allocator profile, retained bytes and native/JIT memory separately.

| Profile | Stripped CLI ceiling | Published boot ceiling | Maintenance estimates (not gates) | Performance hypothesis |
|---|---:|---:|---|---|
| Core-Minimal, no full Unicode/Regexp/JIT | 320,000 | 128,000 | 14–20k core C lines; 1–3k Ruby | Phase 2 `R=2–4` |
| Full-Interpreter, Regexp/Unicode/Assembly | 1,000,000 (900,000 stretch) | 256,000 | +4–6k C; ~3.5–5k Assembly per ISA; 3–10k+ Ruby | Phase 3 `R=1–1.5`; Phase 4 adds surface |
| Full + optional JIT | 1,250,000 | 256,000 | +6–12k JIT lines; same prelude | Phase 5 `R<1`; 3–10× faster than our Assembly baseline |

`R = median Ruby Core elapsed / median LuaJIT -joff elapsed` for the same checked workload, configuration and lifecycle boundary. Lower is better. Report individual workloads and ranges. Missing a hypothesis calls for measurement and revision, not a compatibility exception. Beating LuaJIT with tracing off is not evidence of YJIT parity.

## Phase 0 — repository and repeatable baseline

Keep the accepted sources and behavioral fixtures. Build one static production library per configuration, plus a host bootstrap and explicitly instrumented diagnostic objects. Use CMake/CTest for native, fallback, width-two, ASan, host snapshot checks, 41 examples, probes and target-compiled layouts. Verify direct `cc`, a parent-project embedder, snapshot-only cross compilation and incremental no-op builds. Generated files live outside source; snapshot updates are explicit. Preserve unfiltered transient/persistent OOM sweeps, parked graphs, native reentry and optional pinned MRI observations. See [compatibility](COMPATIBILITY.md) for the unreplayed ledger.

Initial acceptance requires a clean tree and a green native GitHub run for Linux x64, Linux ARM64, Windows x64 and Apple ARM64 on the published revision. Windows includes GCC, real MSVC `/W4 /WX` and Clang/MSVC ABI ASan. Daily development is native Windows x64; no WSL or local VM prerequisite. Git commits, reviewed PRs and release tags replace directory clones and per-feature reports. Preserve durable evidence with the release revision, toolchain, flags and measurement boundaries; keep decisions in these four living documents.

## Phase 1 — everyday grammar and image v2

Add interpolation, escape sequences, basic heredocs, command calls and unparenthesized headers with correct parse-order local recognition, compound operators, ranges, `case`/`when`, `defined?`, inline and implicit rescue, and backtraces. Complete optional/rest/post/keywords and nested parameter destructuring. Exercise lexical cells, cleanup and native reentry at new grammar boundaries. Extend the logical image to multiple prelude sources with deterministic ordering, loops, handlers, keyword metadata and numeric/string constants. Verify images and failure publication before installing definitions; image versioning is independent of in-memory instruction format.

The implementation and evidence boundaries are recorded in [architecture](ARCHITECTURE.md), the [compatibility ledger](COMPATIBILITY.md), and the [Phase 1 measurements](BENCHMARKS.md). Run `ctest --preset test` for the grammar, v2 multi-file execution, failure recovery and snapshot checks. Optional MRI replay uses the same grammar inputs. Phase 1 used a width-two diagnostic; Phase 2 runs the general and forced-WIDE profiles, sanitizer and platform-specific checks.

## Phase 2 — C executor and first library expansion

1. Use sealed 32-bit instructions (`op:8,a:8,b:8,c:8` or `d:16`), with explicit `OP_WIDE` forms for large operands, branches and sentinels. Define a single logical PC for branches, handlers, defaults, redo, suspended frames, source maps and future deoptimization. Never branch into extension words. Verify compiler output, images **and VM-authored Enumerator shims** at sealing. Preserve runtime checks for dynamic state. Exercise 255/256 and 65,535/65,536, malformed transfers, moving buffers and failed sealing. Compare real width density and peak compilation memory before retiring packing.
2. Move ordinary execution into a closed C loop. Share handler bodies between strict C11 `switch` dispatch and an optional compiler-supported computed-goto mode. Keep PC/base/code hot but spill precise state at safepoints and reload by index after relocation. Use the trampoline for switching, native boundaries and unwinding. C fallback is the behavioral reference.
3. Remove eager barriers only on plain active-register writes. Maintain an allocation-free intrusive remembered-Fiber queue (a bit deduplicates membership); drain it and all newly discovered gray work to quiescence before sweep. Re-dirty writes behind a scan cursor, including remark interleavings, with a bounded progress strategy. Keep eager publication for cross-Fiber writes/open-cell owners, CLOSED cells, frame pointer edges, API/state roots, requests, error/transfer results and completion into the resumer. Preserve Symbol→NAME shading. No polls inside `rb_mem` or unpublished reserve transactions. Use published call/allocation/backedge safepoints plus a bounded countdown for long straight-line/native work. Qualify stress GC, partial-reserve OOM, active and parked stacks, progress and whole pauses.
4. Introduce guarded primitives, per-site weak ICs and object shapes with dictionary fallback. Bound shape/cache growth even under repeated `eval`; allocate lazily and fall back to ordinary dispatch/storage on optimization OOM. Preserve epoch invalidation before hooks, clearing before sweep/reuse, visibility and protected live-caller checks, lexical contexts and super origin. Failed guards must not replay operands, conversions or callbacks.
5. Move Comparable, Enumerable and Array/Hash/Integer/Range combinators into `prelude/` as their primitives become qualified. Test actual `each` dispatch, block exits, callbacks, redefinitions, packed yields and Enumerator identity/size. Keep raw storage, direct block invocation, arithmetic, encoding operations, ordered hashes, Fiber/native machinery and runtime compiler in C. Private intrinsics are for required internal operations, not an alternate public object model.

Gate: Core-Minimal footprint, semantic equivalence, published heap and measured movement toward the C interpreter ratio. Measure the effect of each change independently; speculative speed targets do not justify combining failures.

**Bytecode checkpoint.** The compiler, image loader and VM-authored code use sealed 32-bit instruction slots. The shared control-flow checks run before encoding. See the [live comparison](BENCHMARKS.md#phase-2-live-bytecode) for compile high-water, retained bytes and checked execution timings.

**C executor checkpoint.** The C11 `switch` loop executes consecutive instructions in one frame. Calls and stack changes route through the trampoline. The [dispatch comparison](BENCHMARKS.md#phase-2-portable-c-dispatch) uses the same bytecode and GC cadence in both arms. The [computed goto trial](BENCHMARKS.md#phase-2-computed-goto-trial) had overlapping timing ranges and increased code size. Keep the switch as the reference for the remembered-Fiber queue and safepoint work in step 3.

**Remembered registers checkpoint.** Plain active register writes remember a Fiber during roots or mark when a potentially white referent needs a rescan. Remark drains the list and uses eager shading for new register writes. The [barrier comparison](BENCHMARKS.md#phase-2-remembered-fiber-registers) isolates this change at the same per-step polling cadence.

**Safepoints checkpoint.** Dispatch polls at published frame boundaries, after allocating handlers and taken backedges, and on a 64-instruction countdown. Stress mode retains per-step polling. The [safepoint comparison](BENCHMARKS.md#phase-2-vm-safepoints) measures this cadence over the remembered-register control.

**Dispatch and object storage checkpoint.** Bytecode sends use a bounded weak cache keyed by call site. A public Fixnum guard can finish arithmetic and comparisons inside the interpreter loop. Instance variables use bounded shared shapes with a name-pair dictionary fallback. The [dispatch and shape comparisons](BENCHMARKS.md#phase-2-guarded-sends-and-object-shapes) measure these changes separately.

**First library expansion.** `Enumerable#grep` and `grep_v` run in the prelude through the receiver's `each` and the pattern's `===`. They share packed block invocation and the same C append as `Array#<<`. `each_with_object` keeps its accumulator in the normal argument packet and its Enumerator checks the receiver's live `size`. The [filter measurements](BENCHMARKS.md#phase-2-prelude-pattern-filters) and [Enumerator measurements](BENCHMARKS.md#phase-2-receiver-sized-enumerators) record the footprint and check dispatch on the existing corpus.

**Comparison and Integer iteration.** The prelude implements `Comparable` relations, `between?`, `clamp` and `Integer#times`. Shared cases check recursive equality, private comparison callbacks, Range bounds and sized Integer Enumerators against MRI 3.4.1. The [isolated comparison](BENCHMARKS.md#phase-2-comparable-and-integer-iteration) records the boot and workload costs.

**Mapping.** `Enumerable#map` uses the receiver's `each`. `Array#map` reads live storage and honors changes in length during iteration. Their independent `collect` aliases retain the selector in their sized Enumerators. Shared cases check packet arity, redefinitions, block exits, `feed` and `rewind`. The [isolated comparison](BENCHMARKS.md#phase-2-array-and-enumerable-mapping) records footprint and timing ranges.

**Hash and Range.** `Hash#any?` combines ordered C traversal with Ruby pattern dispatch, block invocation and early exit. `Range#each` preserves the raw Integer path and supports Ruby successors. Its Enumerator defers size calculation, and `Range#to_a` collects packets from the current `each`. `Integer#succ` and `next` share the C increment used by the Integer Range path.

**Step 5 qualification.** The prelude passed the native matrix and the shared MRI 3.4.1 corpus. The [review follow-up](BENCHMARKS.md#phase-2-prelude-review-follow-up) records the additional compatibility checks and allocation reductions. Published footprint remains within Core-Minimal. The [phase-level comparison](BENCHMARKS.md#phase-2-prelude-qualification) shows lower CPU time on all four checked loads since `46db6d5`. The [LuaJIT ratio](BENCHMARKS.md#interpreter-comparison) remains above the `2–4` hypothesis.

## Phase 3 — Assembly executor

Use Windows x64 to qualify a materially faster interpreter without JIT before porting the full executor. Start with PE unwind metadata and local ABI tests. Once the design shows a repeatable improvement against C11 on representative workloads, port it to System V x86-64, then AArch64 Linux and Apple ARM64. Cross-assemble locally and execute on native CI. Generate shared offsets from definitions and verify them with target `_Static_assert`. Keep slow paths in C. Differentially test backtraces, native boundaries, saved registers and stack alignment, frame relocation, exceptions and GC against the C engine. Optional Termux qualification is supplemental.

**Start point:** Phase 2 landed on `main` at `44d9ccf` via [PR #2](https://github.com/anaesthetic-dev/librubycore/pull/2), with [nine native jobs green](https://github.com/anaesthetic-dev/librubycore/actions/runs/46515073890). Use that C executor and its [measured workload ratios](BENCHMARKS.md#interpreter-comparison) as the baseline.

**Windows x64 ABI checkpoint:** `win64-abi` exercises a native callback through an Assembly frame with PE unwind metadata. It checks the published Ruby PC, stack alignment, nonvolatile registers, relocation and reentry against the C path.

**First instruction checkpoint:** the Windows trial executes compact loads, moves and forward branches. `win64-slice-diff` compares register contents and the published PC at GC polls, error handoffs and named backtraces against C. The [five-workload comparison](BENCHMARKS.md#phase-3-windows-x64-instruction-trial) found no elapsed-time win.

**Guarded entry checkpoint:** a read-only C check eliminated every empty Assembly call in the five workloads while preserving instruction coverage and poll traces. The [comparison with both C builds and the previous trial](BENCHMARKS.md#windows-x64-skipping-empty-assembly-calls) found no repeatable wall-time advantage.

**Depth-zero `GET` checkpoint:** the sixth handler reads uncaptured immediate locals; lexical outers, open/closed cells and traced stores go through C. The [native differential and full runs](BENCHMARKS.md#windows-x64-register-backed-local-reads) raised the mean numeric run from 1.60 to 2.50 instructions per entry. C remains the shipping executor.

**`SEND` selection checkpoint:** the [selector and guard inventory](BENCHMARKS.md#windows-x64-compact-send-handoffs) accounts for every one of the 7,474,995 numeric handoffs. It selected warm public Fixnum addition for a trial.

**Guarded addition checkpoint:** `RB_WIN64_ADD=ON` allows a resolved builtin addition to continue an existing slice. The [counted comparison](BENCHMARKS.md#windows-x64-warm-fixnum-addition) moved 2,277,012 sends into Assembly across five workloads. The native differential checks exact poll state, mutation, aliases, overflow, allocation failure and sweep; Windows also checks the linked slice's stack alignment and PE unwind data.

**Admission decision.** Retain the six-handler Windows trial by default for the experimental executable and keep addition separately selectable. The `calls` elapsed median changed from 5.4% faster to 12.8% slower than the six handlers on repeat. C remains the shipping engine.

**Next performance checkpoint.** Measure steady-state execution of precompiled workloads and keep balanced full-process runs as a separate comparison. Profile slice entry and exit, sends, calls and returns, allocations and GC. Use the results to choose the next structural change. Test whether the hot path can keep sends, calls and returns in longer runs and amortize the C boundary. If profiling identifies calls, allocation or GC as the larger cost, prioritize reducing that work. Require a material, repeatable gain over same-revision C11 on representative, checksum-checked workloads before starting the full ports. Report CPU and elapsed time separately, including ranges and repeated timing windows.

**Steady-state baseline.** The [Windows driver and diagnostic counts](BENCHMARKS.md#windows-x64-steady-state-checkpoint) separate compile and setup costs from repeated execution. The repeated A/B leaves the C executor as the reference. The recorded division frames and symbol scans give two separate candidates for measuring the cost of runtime work.

**C11 arithmetic checkpoint.** The compiler reuses evaluated argument slots for simple sends and the guarded Fixnum product checks overflow without division. The [isolated and combined comparisons](BENCHMARKS.md#phase-3-single-argument-sends-and-fixnum-multiplication) show lower thread cycles for each change in the allocation-free numeric loop.

**C11 call and return checkpoint.** Guarded Fixnum division avoids a builtin frame when the quotient fits. An ordinary return from a lazy frame can resume the caller within the executor. The [separate comparisons](BENCHMARKS.md#phase-3-fixnum-division-and-local-frame-returns) show fewer builtin activations for division and separated cycle ranges in `calls` for the local return.

**C11 runtime cost checkpoint.** Hash lookup and insertion reuse the boot-rooted `hash` and `eql?` selectors. The direct-entry trial lets fixed-arity Ruby methods enter a reserved frame from a warm send. The [runtime cost experiments](BENCHMARKS.md#phase-3-runtime-cost-experiments) qualify the Hash change and record the direct-entry tradeoff across workloads. Direct entry remains experimental after out-of-line frame preparation retained the slowdown on `wide` and `numeric_while`.

**C11 depth-zero local checkpoint.** Uncaptured depth-zero `OP_GET` and `OP_SET` access `f->values[base + c]` directly in `vm_exec` and share the existing `rb_register_store` tail, keeping captured cells and outer scopes in `env_get`/`env_set`. The [Linux x86-64 validation](BENCHMARKS.md#depth-zero-local-fast-path-linux-x86-64) qualified repeatable CPU reductions across `numeric_while`, `numeric`, `wide`, `records`, `ivars`, and full-process CLI `numeric_while` while shrinking `.text` by 320 bytes.

**System V ABI fixture.** A small native Linux x64 fixture can proceed when it enables useful profiling or resolves a question about the C/Assembly boundary. Check target offsets, stack alignment, callee-saved registers, ELF unwind through a reentrant callback, relocation and partial reserve failure against C. Passing this fixture qualifies the ABI boundary. The full executor ports follow the performance checkpoint.

## Phase 4 — full interpreter profile

Implement a modular project-owned Regexp engine and compact encodings/Unicode with C-generated, versioned data. Expand prelude iteration, Range/Struct and Object/Kernel helpers; complete IO/File, Rational/Complex, Method, freezing, refinements and pattern matching. Track grammar/core language, standard library and any extension ABI claims separately. Threads/Ractors, tracing, weak references and finalizers require explicit compatibility and ownership decisions. Gate on the Full-Interpreter budgets and covered MRI behavior.

## Phase 5 — optional native JIT

No JIT or runtime native code generation in Phases 0–4. Starting in Phase 2 preserve the bytecode/frame/IC/shape and safepoint contracts needed for a later optional backend. In Phase 5 keep `RB_ENABLE_JIT=OFF` as a buildable reference. Evaluate lazy basic block versioning/method compilation with guarded prelude block inlining. Deopt must restore indexed frames, authoritative cells, precise GC roots, current exception and nonlocal target, including during reentrant calls. Invalidate dependencies immediately on mutation and handle code still on stack. Provide platform unwind metadata, instruction-cache synchronization on AArch64, W^X transitions (including Apple JIT mapping/write rules), lazy pages and a configurable code-memory limit. Refused or failed compilation resumes interpretation. Report code-page commitment, cold/warm times and equivalence under GC, OOM, exceptions and invalidation separately from steady-state speed.
