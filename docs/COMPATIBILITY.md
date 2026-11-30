# Ruby 3.4 compatibility ledger

Target: MRI Ruby 3.4.x core language; pinned observations below use **3.4.1**. This is a subset, not a percentage-complete Ruby, a CRuby extension ABI, or a full standard library. “Covered” means specific supported forms have executable fixtures. The C and Ruby sources are project-authored.

| Area | Covered today | Pending / known limits |
|---|---|---|
| Frontend | Runtime compilation and eval; lexical locals, classes/modules/methods, blocks/lambdas, conditionals and loops, scalar `for`; command calls (including `yield`/`super`), unparenthesized headers, local/attribute/index operator assignment, `case`/`when` with lists and splats, and `defined?` for supported expressions | Wider variable and assignment targets, full command grammar and MRI diagnostics; `defined?` inherits the frontend's expression and variable limits |
| Parameters and control | Positional/keyword/default/rest/post formals, splats/forwarding, strict vs lenient invocation, block-local scopes, keyword-sensitive `to_ary`, nested parameter patterns including rest and trailing targets. A body redo skips conversion, defaults and destructuring | General parallel assignment, anonymous control forwarding. Parser-dependent shadow/duplicate names below |
| Dynamic scope | `Binding#eval`, named eval with a first line, shared captured locals and dynamic Binding names, escaped Proc/lambda, non-local return/break, reentrant native callbacks | Broader Binding reflection and instance/module/class eval forms |
| Object model | Open classes, modules, singleton methods/classes, scoped constants, include/prepend, super, alias/remove/undef, method notifications, missing dispatch and visibility | Wider constant paths/hooks, refinements, `Method`/`UnboundMethod`, full reflection, general `freeze`/copy and identity behavior |
| Exceptions | Typed rescue, retry/else/ensure, modifier rescue and implicit method/class/`do`-block rescue; `Exception#backtrace` records the raising Fiber before unwinding. OOM recovery and Fiber/Enumerator termination | Statement-level locations; block, eval and native frame labels are not fully MRI-equivalent. Backtrace locations/overrides, full cause/messages and catch/throw |
| Numeric | Fixnums and larger Integers, promotion, multiword multiplication/division, remainder, Integer bit operators/shifts and nonnegative machine-Integer exponents, Float/coercion and rounded binary64 decimal literals | Full Numeric conversion/formatting and exponent domains, Rational/Complex; promoted-then-in-range Integer identity can differ |
| Collections | Mutable byte strings, fundamental Array storage/index/scalar assignment, ordered Hash with defaults, callback-aware lookup/rehash, identity and recursive structures | Full String/Array constructors and slicing, complete Hash mutation/conversion/error behavior; comparison-mode changes in callbacks have documented restart differences |
| Iteration | Fiber resume/yield, external Enumerator next/peek/feed/rewind/result, internal iteration; prelude `Enumerable#find`/`detect`; inclusive/exclusive, beginless and endless Range literals, endpoint comparison, scalar `cover?`/`===`, integer `each` | Range slicing, range-valued coverage, successor-based iteration and size; Enumerable/Comparable completion, Enumerator constructors/lazy/chains, wider Fiber storage/context |
| Text and I/O | Length-aware strings, embedded NULs, quoted Symbol/label interpolation; byte, octal, hex and Unicode escapes; basic quoted, indented and squiggly heredocs including CRLF; small file/eval CLI | Full encodings/Unicode, every escape/delimiter form, project-owned Regexp, Ruby `IO`/`File`, Struct and pattern matching |
| Other runtime surface | Single-owner states, opaque runtime values, public C handles | Threads/Ractors need an explicit concurrency contract; tracing, finalizers and weak references need lifetime/observability contracts. Stdlib packages/gems and CRuby native extensions are separate scope |
| Engines | Portable C11 interpreter and general dispatch reference | Closed-loop C, ISA executors and optional JIT are roadmap items, not current features |

## Evidence and provenance

**Historical, unreplayed ledger:** the selected legacy tree reported **3,436/3,453** matching observations for the 3.4.1 default parser and **2,562/2,804** for `parse.y`. The underlying per-case transcripts and the full comparison harness were not available in the migration inputs. The final optional-only group contributed 426/428 and 423/428 respectively. Seventeen default-parser differences concern shadow locals; legacy `parse.y` observations also record duplicate underscore formal behavior. A missing observation is not a passing or failing Ruby result. Do not use either fraction as a measure of overall conformance.

The repository retains the complete C suite (26 test translation units and their fixture includes), all 41 file-backed examples, and the ten surviving optional reference scripts. These are distinct evidence sets. The C tests run with no installed Ruby and include target-side OOM, suspended native/Binding graphs and post-failure recovery. The host generator separately fault-tests compilation and image loading. Reference scripts observe MRI; they do not turn a historical transcript into a fresh project differential result.

All ten scripts passed on Windows x64 with both MRI 3.4.1 parsers during Phase 0. This replay isolated three differences **between the parsers**. For bare `super` in the first of two optional defaults, Prism forwards two `nil` slots; `parse.y` forwards no arguments. For `sink(...)` evaluated in a forwarding method's Binding, Prism raises `SyntaxError`; `parse.y` forwards the keyword argument. A `next` in `ensure` can preserve a pending break/return/raise under Prism but replace it under `parse.y`, including after Fiber suspension. The reference scripts check the observed values for each parser; the interpreter fixtures retain the default-parser expectations.

Phase 1 adds [47 shared grammar cases](../tests/grammar_cases.inc). Each runs in a fresh stress-GC state in `core-test` and can be replayed in a fresh MRI process by [the optional driver](../spec/phase1_grammar.rb). Both must produce the Integer `42`. The cases check callback order, lazy writes, closure cells, Fiber suspension in interpolation/parameter conversion, and a named eval backtrace. These are additional observations, not additions to the historical counts above.

Phase 2's first checks concern the private machine. `core-test` rejects misaligned, end-of-code and wrapping targets during sealing, including in skipped instructions; it also checks rejected loop/redo records, Enumerator shim modes, and recovery after a denied pack on a moving allocator. The existing live-frame corruption tests still exercise runtime rejection. `frontend-crt` round-trips the measurement-only encoding against the production instructions. These checks add no Ruby language or speed claim.

To run the surviving observations and shared cases, set `RUBY_BIN` to MRI 3.4.1 (or use `ruby` on PATH):

```sh
cmake -DPARSER=prism -P cmake/run_reference.cmake
cmake "-DPARSER=parse.y" -P cmake/run_reference.cmake
```

Run each script in a fresh process. Dispatch/prelude/keyword group subprocesses reuse the pinned binary and parser. Preserve parser-specific observations and known differences rather than replacing the oracle with a newer Ruby. `spec/check_machine.c` and the target-side layout assertions validate representation; only native suite runs qualify execution on a platform.
