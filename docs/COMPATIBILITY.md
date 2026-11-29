# Ruby 3.4 compatibility ledger

Target: MRI Ruby 3.4.x core language; pinned observations below use **3.4.1**. This is a subset, not a percentage-complete Ruby, a CRuby extension ABI, or a full standard library. “Covered” means specific supported forms have executable fixtures. The C and Ruby sources are project-authored.

| Area | Covered today | Pending / known limits |
|---|---|---|
| Frontend | Runtime compilation and eval; literals, lexical locals, classes/modules/methods, blocks/lambdas, `if`/`unless`, prefix/modifier/post-test `while`/`until`, scalar `for` | General command calls, interpolation/escapes/heredocs, ranges, compound assignment, `case`, `defined?`, broader grammar and diagnostics |
| Parameters and control | Positional/keyword/default/rest/post call paths, splats/forwarding, strict vs lenient invocation, block-local scopes, multiple control operands and selected `to_ary` decompositions; redo skips converted headers/defaults | Full combinations of optional/rest/post and keyword formals during block conversion, nested destructuring and anonymous control forwarding. Parser-dependent shadow/duplicate names below |
| Dynamic scope | `Binding#eval`, shared captured locals and dynamic Binding names, escaped Proc/lambda, non-local return/break, reentrant native callbacks | Broader binding reflection, instance/module/class eval forms, complete backtrace/source metadata |
| Object model | Open classes, modules, singleton methods/classes, scoped constants, include/prepend, super, alias/remove/undef, method notifications, missing dispatch and visibility | Wider constant paths/hooks, refinements, `Method`/`UnboundMethod`, full reflection, general `freeze`/copy and identity behavior |
| Exceptions | Typed rescue, retry/else/ensure, raised cleanup, OOM unwinding and recovery, Fiber/Enumerator termination | General implicit body/modifier rescue, full MRI messages/backtraces/cause/API and catch/throw coverage |
| Numeric | Fixnums and larger Integers, promotion, multiword multiplication/division, remainder, Float/coercion and rounded binary64 decimal literals | Full Numeric methods/formatting, bit operations, powers, Rational/Complex; promoted-then-in-range Integer identity can differ |
| Collections | Mutable byte strings, fundamental Array storage/index/scalar assignment, ordered Hash with defaults, callback-aware lookup/rehash, identity and recursive structures | Full String/Array constructors and slicing, complete Hash mutation/conversion/error behavior; comparison-mode changes in callbacks have documented restart differences |
| Iteration | Fiber resume/yield, external Enumerator next/peek/feed/rewind/result, internal iteration; prelude `Enumerable#find` and alias `detect` | Enumerable/Comparable completion, Enumerator constructors/lazy/chains and running-producer rewind semantics, wider Fiber storage/context |
| Text and I/O | Length-aware strings, embedded NULs, basic encoding identifiers; small file/eval CLI | Project-owned Regexp, full encodings/Unicode, Ruby `IO`/`File`, Range, Struct and pattern matching |
| Other runtime surface | Single-owner states, opaque runtime values, public C handles | Threads/Ractors need an explicit concurrency contract; tracing, finalizers and weak references need lifetime/observability contracts. Stdlib packages/gems and CRuby native extensions are separate scope |
| Engines | Portable C11 interpreter and general dispatch reference | Closed-loop C, ISA executors and optional JIT are roadmap items, not current features |

## Evidence and provenance

**Historical, unreplayed ledger:** the selected legacy tree reported **3,436/3,453** matching observations for the 3.4.1 default parser and **2,562/2,804** for `parse.y`. The underlying per-case transcripts and the full comparison harness were not available in the migration inputs. The final optional-only group contributed 426/428 and 423/428 respectively. Seventeen default-parser differences concern shadow locals; legacy `parse.y` observations also record duplicate underscore formal behavior. A missing observation is not a passing or failing Ruby result. Do not use either fraction as a measure of overall conformance.

The repository retains the complete C suite (26 test translation units and their fixture includes), all 41 file-backed examples, and the ten surviving optional reference scripts. These are distinct evidence sets. The C tests run with no installed Ruby and include target-side OOM, suspended native/Binding graphs and post-failure recovery. The host generator separately fault-tests compilation and image loading. Reference scripts observe MRI; they do not turn a historical transcript into a fresh project differential result.

All ten scripts passed on Windows x64 with both MRI 3.4.1 parsers during Phase 0. This replay isolated three differences **between the parsers**. For bare `super` in the first of two optional defaults, Prism forwards two `nil` slots; `parse.y` forwards no arguments. For `sink(...)` evaluated in a forwarding method's Binding, Prism raises `SyntaxError`; `parse.y` forwards the keyword argument. A `next` in `ensure` can preserve a pending break/return/raise under Prism but replace it under `parse.y`, including after Fiber suspension. The reference scripts check the observed values for each parser; the interpreter fixtures retain the default-parser expectations.

To run the surviving observations, set `RUBY_BIN` to MRI 3.4.1 (or use `ruby` on PATH):

```sh
cmake -DPARSER=prism -P cmake/run_reference.cmake
cmake "-DPARSER=parse.y" -P cmake/run_reference.cmake
```

Run each script in a fresh process. Dispatch/prelude/keyword group subprocesses reuse the pinned binary and parser. Preserve parser-specific observations and known differences rather than replacing the oracle with a newer Ruby. `spec/check_machine.c` and the target-side layout assertions validate representation; only native suite runs qualify execution on a platform.
