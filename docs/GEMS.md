# Built-in gems

A build selects one registry for the entire library. Use separate build directories for Core and Standard. Core includes Math. Standard also loads numeric, string, array, reflection, IO, File and thread extensions at startup. Standard registers StringIO for `require "stringio"`. A direct `cc` build uses an empty registry.

```sh
nice -n 10 cmake --preset standard
nice -n 10 cmake --build --preset standard -j2
build/standard/ruby-std -e 'require "stringio"; StringIO.new("abc").read.length'
```

## Add a C gem

Create `gems/answer/answer.c`. CMake discovers the directory, includes it in Standard by default and calls its initializer once per state at startup.

```c
#include <ruby_gem.h>

rb_status rb_gem_answer_init(rb_handle_scope *sc) {
    rb_handle mod, value;
    RB_TRY(rb_define_module(sc, NULL, "Answer", &mod));
    RB_TRY(rb_make_integer(sc, 42, &value));
    return rb_define_constant(sc, &mod, "VALUE", value);
}
```

To install only on `require "answer"`, add `set(RB_GEM_REQUIRE_ONLY ON)` to `gems/answer/gem.cmake`. Set `RB_GEM_DEPENDS` for prerequisites and `RB_GEM_SOURCES` for extra C files. Startup gems cannot depend on demand-loaded gems. The build option `-DRB_GEMS="answer;math"` selects an explicit list and its transitive dependencies. See [CMake settings](../cmake/gems.cmake).

Optional Ruby sources in the gem directory are compiled by our host C frontend. Use `RB_GEM_RB_SOURCES` to specify the inputs explicitly. Ruby-only gems set `RB_GEM_NO_C_INIT ON`. No installed Ruby is needed. These are statically linked features. Package installation and dynamic CRuby extensions remain separate work.

## Status, ownership and callbacks

- Include [ruby_gem.h](../include/ruby_gem.h) for source helpers built on [ruby_core.h](../include/ruby_core.h). Return the last API call directly. Use `RB_TRY(expr)` only where an immediate return is safe. It evaluates the expression once and preserves all non-success statuses, including `RB_TRANSFER`, `RB_EXCEPTION`, `RB_LIMIT` and `RB_OOM`.
- After acquiring a scope, buffer, descriptor or lock, save the status, release resources on every path and then propagate it. A return from inside a macro cannot close a scope or unlock a mutex. Preserve pending exceptions across cleanup that can reenter the VM.
- Keep handles in their owning scope. Re-read lengths and borrowed byte views after conversions, block calls or other operations that can mutate a receiver. Copy bytes needed while the GVL is released. A worker running without the GVL must not access Ruby objects.
- Use `rb_gem_range_read` before taking a length snapshot and `rb_gem_slice` for clamped slices. Fill can extend a receiver and needs separate bounds.
- `rb_array_append_span` copies a valid interval and can repeat it, including a snapshot of the original range for self-concatenation. `rb_array_fill_span` shares the supplied value and pads gaps with nil for a nonempty fill. Both reserve before mutation, honor freezing and update GC barriers inside the runtime. `rb_string_bytes_array` returns unsigned bytes including embedded zeroes. These helpers do not call Ruby. Use the callback path for block forms.

## Verification

The Standard tests cover allocation refusal, aliasing, transfers, cyclic arrays, binary strings, IO buffering, interruption and mutex ownership. Native CI runs the Standard suites under Clang ASan and with UBSan plus the direct JIT on Linux x64. TSan covers IO and threads separately. Windows checks the allocator-inclusive boot budget for each profile. See [bulk measurements](history/BENCHMARKS.md#standard-bulk-operations).

## Standard reflection and collection helpers

Standard has two private optimizations for the shipped gems. The reflection gem seals a class or module attribute reader as `OP_IVAR_GET` followed by `OP_FINISH`. Its constant table keeps the field Symbol live across aliases and method capture. The writer stays a C method. The numeric gem supplies a read-only primitive for single-bit `Integer#[]` on two immediate integers. It returns a value directly without opening a handle scope. Other inputs use the ordinary callback. These internal hooks leave the public handle API unchanged.

The [reflection gem](../gems/reflection/) registers native method capture, attribute readers and writers, constant lookup, Struct construction, clock and byte matching helpers. Its optional Ruby unit supplies higher-level collection methods and formatting. CMake builds that unit with the host frontend, so Standard cross builds need a host tool or a gem image. The [compatibility ledger](COMPATIBILITY.md#standard-library-coverage) lists supported forms.
