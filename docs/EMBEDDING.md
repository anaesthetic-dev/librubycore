# Embed Ruby in a C application

Link the CMake `rubycore` target from `add_subdirectory` or `FetchContent`.
Only the public `include/` directory is exported. The [standalone embedding
fixture](../cmake/embedding/) builds in a parent CMake project and executes a
Ruby expression through the public API.

From the repository root, build and test the example host.

```sh
cmake -S cmake/embedding -B build/host -G Ninja
cmake --build build/host -j2
ctest --test-dir build/host --output-on-failure
```

## Evaluate an expression

The function below returns 1 when the expression evaluates to 42. Keep
the state open across calls when the application needs to retain Ruby
objects and definitions.

```c
#include <ruby_core.h>

int answer(void) {
    rb_state *s;
    rb_handle_scope scope;
    rb_handle result;
    int64_t value;
    int ok = 0;
    if (rb_open(NULL, &s) != RB_OK) return 0;
    if (rb_scope_open(s, &scope) == RB_OK) {
        ok = rb_eval(&scope, "40+2", 4, NULL, &result) == RB_OK &&
             rb_get_integer(&scope, result, &value) == RB_OK && value == 42;
        rb_scope_close(&scope);
    }
    rb_close(s);
    return ok;
}
```

Use handles within their scopes and close scopes in reverse order.
A native callback may synchronously reenter Ruby. Propagate an
`RB_TRANSFER` outcome unchanged. An allocator callback must not reenter the
state. See [the public C11 API](../include/ruby_core.h) for return and ownership
rules, and [architecture](ARCHITECTURE.md) for their implementation. Use
`rb_eval_named` to supply a filename and first line for exception backtraces.

For a file entry point use `rb_eval_file`. Each call to `rb_add_load_path`
appends a directory to that state's search path. The [Math extension](../gems/math/math.c)
and the [embedding test](../tests/extension.c) show how to register functions,
classes and GC-owned native payloads through `ruby_core.h`.
