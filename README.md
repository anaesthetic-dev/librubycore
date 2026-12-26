# Ruby Core

A small, embeddable Ruby interpreter written from scratch in C11, targeting
Ruby 3.4 semantics on little-endian x86-64 and AArch64. The runtime includes
its own lexer, compiler, bytecode interpreter, incremental collector, and a
small core-library [prelude](prelude/) written in Ruby.

It runs real Ruby programs today, but implements a subset of Ruby 3.4.
`eval`, `Binding`, open classes, method replacement, shared closure cells,
Fiber switches, external Enumerators, and exception unwinding are part of
the machine contract. The default executor is written in C. An experimental
[JIT](docs/ARCHITECTURE.md#native-integer-loops) can compile hot integer loops
on Linux x86-64. A loop can stay native when an unvisited branch contains
unsupported code. The interpreter resumes at that branch if it is taken.
See the [compatibility matrix](docs/COMPATIBILITY.md) before choosing a workload.

## Build and run

Use a 64-bit C toolchain, CMake 3.22 or newer, and Ninja for the presets.
No installed Ruby, Python, downloaded parser, or interpreter-generated tables
are needed to build, regenerate the prelude, or run the ordinary tests.

```sh
cmake --preset release
cmake --build --preset release
build/release/ruby-core examples/binding.rb
# 41
build/release/ruby-core -e 'n=40; proc { n+2 }.call'
# 42
build/release/ruby-core --stats
```

In PowerShell use `./build/release/ruby-core.exe`. The CLI evaluates one file
or `-e` expression and prints its final value: Integers as decimal, Floats
with `%.17g`, Strings by explicit byte length, and other objects as `(object)`.
It reports evaluation errors on stderr and exits nonzero. Source input is
limited to 8 MiB. The [41 examples](examples/) have exact output checks.

### Built-ins and file loading

`Math` is installed when a state opens. Application files run on demand.
The standalone `rubyc` executable compiles a file without running its Ruby code.
Both executables build with the same C toolchain.

```sh
build/release/ruby-core -e 'Math.sqrt(144)'
# 12
build/release/rubyc compile examples/binding.rb -o build/release/binding.rbc
build/release/ruby-core build/release/binding.rbc
# 41
build/release/ruby-core -I build/release -e 'require "binding"; $LOADED_FEATURES.length'
# 1
```

Use `-I dir` for a library directory or `require_relative "helper"` for a
sibling file. The initial search path is empty. Within each directory,
`require "helper"` tries `helper.rb` before `helper.rbc`. An explicit suffix
selects that exact file. The runtime never writes a cache next to the source.
Run trusted programs only. Both source and compiled files can load other
files accessible to the host process. See the [loading guide](docs/LOADING.md).

### Direct bootstrap with `cc`

From the repository root, in a shell/compiler combination supporting wildcards:

```sh
cc -std=c11 -O2 src/*.c tools/ruby_core.c -lm -o ruby-core
./ruby-core examples/optional_only.rb
# 42
```

On Windows, MinGW GCC also accepts `-o ruby-core.exe`. With GNU-driver Clang
targeting the Microsoft CRT, add `-D_CRT_SECURE_NO_WARNINGS`. The command
uses the checked-in prelude snapshot and does not run any generator.
It intentionally uses a single optimization level for simplicity; use the
release preset for comparable size and performance measurements.

### Development presets

| Preset | Purpose |
|---|---|
| `release` / `default` | Optimized `ruby-core`, `rubyc` and static `rubycore` library |
| `test` | Mixed optimization with debug information, tests and measurement tools |
| `test-general` | Same suite with both the weak call cache and guarded Fixnums disabled |
| `test-wide` | Same suite with every target instruction stored in a full WIDE record |
| `asan` | Clang AddressSanitizer, including core, generator, probes, and executable links |
| `tools` | Optimized CLI plus standalone probes, without the test executable |

```sh
cmake --preset test
cmake --build --preset test
ctest --preset test
cmake --build build/test --target check-layouts
```

Replace `test` in the first three commands with `test-general`, `test-wide`,
or `asan` to run that profile. `check-layouts` requires Clang; it compiles the
machine assertions for four targets without an SDK or a target emulator.
These checks complement the native CI jobs; they do not execute target code.

On Windows, configure the ordinary presets with `-DCMAKE_C_COMPILER=gcc` for
MinGW, or `-DCMAKE_C_COMPILER=cl` in an x64 developer shell for Microsoft C11.
With localized MSVC diagnostics, run `chcp 65001` in that shell before configuring
and building so Ninja can parse `/showIncludes`. `ninja -C <build-dir> -t deps`
lists the project headers tracked for each object.
The `asan` preset uses LLVM Clang with the Microsoft SDK/CRT on Windows.
Use separate build directories when switching compilers. All four platforms
use native [GitHub Actions jobs](.github/workflows/ci.yml).

### Configuration

| CMake setting | Default | Meaning |
|---|---:|---|
| `RB_CALL_CACHE_SIZE` | `256` | Weak cache shared by bytecode sites and general dispatch. Zero disables it, one uses a single entry, larger powers of two use paired entries |
| `RB_FAST_FIXNUM` | `1` | Enable guarded small-integer operations, fast Hash keys and direct leaf builtins. Set to `0` to test their general paths |
| `RB_CODE_FORCE_WIDE` | `OFF` | Exercise the full-width extension path on every target instruction |
| `RB_IVAR_SHAPES` | `ON` | Share small instance-variable layouts. `OFF` uses name-pair dictionaries |
| `RB_ENABLE_JIT` | `OFF` | Build the optional site counters and, on supported targets, the native loop compiler |
| `RB_JIT_TEMPLATES` | `OFF` | Include a copy-and-patch backend for comparisons in JIT builds |
| `RB_BUILD_TESTS` | top-level only | Register native CTest coverage |
| `RB_BUILD_TOOLS` | `OFF` | Build measurement and diagnostic executables |
| `RB_ENABLE_ASAN` | `OFF` | Instrument the selected toolchain |
| `HOST_CC` | native compiler | Explicit distinct host compiler; also accepted from the environment |
| `RB_PRELUDE_TOOL` | unset | Use this existing host generator (takes precedence over `HOST_CC`) |

The target compiler is `CMAKE_C_COMPILER`, initialized from `CC` if supplied.
The legacy mixed target profile is `-O2` hot and `-Os` for the frontend and
image loader (`/O2` and `/O1` on MSVC). The host generator is independently
compiled at `-O2`/`/O2`, without a prelude and with private compiler intrinsics.

### Experimental integer loops

```sh
nice -n 10 cmake -S . -B build/jit -DCMAKE_BUILD_TYPE=Release -DRB_ENABLE_JIT=ON
nice -n 10 cmake --build build/jit --target ruby-core -j2
RB_JIT=direct RB_JIT_PROFILE=1 nice -n 10 build/jit/ruby-core benchmarks/lua_compare/numeric_while.rb
```

The CLI and `ruby-steady` default to interpretation even in a JIT build.
Set `RB_JIT=direct` to enable native loops or `RB_JIT=copy` to try the optional
templates. `RB_JIT_PROFILE=1` adds a diagnostic report on stderr and works
independently of compilation. The CLI result stays on stdout.
`RB_JIT_CODE_LIMIT` sets the executable page budget per state in bytes
(4,096 through 1,048,576, default 1,048,576). Zero, invalid settings and
unavailable backends leave execution in the interpreter.

Each compiled loop occupies one 4 KiB page. A site can replace its code
once before a lookup change or collection clears it. With a small budget,
a hotter loop can displace a colder one. The [specialization benchmarks](benchmarks/README.md#loop-specialization-and-cache-pressure)
exercise branch exits, changing divisors and a one-page cache.

Embedders can call `rb_set_jit_limit(state, bytes)` after `rb_open` to enable
the direct backend. The API ignores environment variables and returns
`RB_LIMIT` for unavailable configurations or invalid nonzero budgets.
Passing zero releases the cache. See the [measurement guide](benchmarks/README.md#native-loop-comparison-on-linux)
for checked runs against both LuaJIT modes.

### Prelude and cross compilation

Native CMake builds compile the Ruby sources in `prelude/` listed in `CMakeLists.txt` to a logical image in
the **binary tree**. Neither ordinary builds nor CTest update tracked files.
`prelude-check` compares the generator output with `src/rb_prelude_data.c`;
`prelude-test` also runs compiler/image allocation-failure recovery sweeps. `prelude-units`
executes a two-file fixture and checks that reversing the input order gives identical bytes.
To deliberately update the snapshot after editing the prelude or generator:

```sh
cmake --build build/test --target update-prelude
ctest --test-dir build/test -R prelude --output-on-failure
git diff -- src/rb_prelude_data.c
```

Use a CMake target toolchain file for cross compilation. Without an explicit
host tool or host compiler, a cross-build links the snapshot without executing
target binaries. To regenerate, supply `-DRB_PRELUDE_TOOL=<host-executable>`
or `-DHOST_CC=<native-compiler>` (the separate host configuration uses Ninja).
Native layout is never inferred by executing a host `sizeof` generator.

## Embed the interpreter

Link the CMake `rubycore` target from `add_subdirectory` or `FetchContent`.
Only the public `include/` directory is exported. The [standalone embedding
fixture](cmake/embedding/) builds in a parent CMake project and executes an
expression that uses both runtime compilation and the prelude.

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

Values are accessed through handles in LIFO scopes, not raw Ruby object
pointers. A native callback may synchronously reenter Ruby; propagate an
`RB_TRANSFER` outcome unchanged. An allocator callback must not reenter the
state. See [the public C11 API](include/ruby_core.h) for return and ownership
rules, and [architecture](docs/ARCHITECTURE.md) for their implementation. Use
`rb_eval_named` to supply a filename and first line for exception backtraces.

For a file entry point use `rb_eval_file`. Each call to `rb_add_load_path`
appends a directory to that state's search path. The [Math extension](src/rb_math.c)
and the [embedding test](tests/phase4.c) show how to register functions,
classes and GC-owned native payloads through `ruby_core.h`.

## Qualification and roadmap

The default suite includes retained Binding/Fiber graphs, relocating allocators,
transient and persistent OOM, weak cache invalidation, image verification,
numeric oracles, tools, and exact example output. External MRI **3.4.1** is
only an optional behavioral oracle. LuaJIT is only an optional benchmark peer.
Use `RUBY_BIN` and `cmake -DPARSER=prism -P cmake/run_reference.cmake` for
the ten surviving reference scripts and the Phase 1 grammar fixtures; repeat with `"-DPARSER=parse.y"`.

- [Architecture](docs/ARCHITECTURE.md): current ownership, GC, bytecode and native boundaries.
- [Compatibility](docs/COMPATIBILITY.md): implemented behavior, known differences and staged features.
- [Benchmarks](docs/BENCHMARKS.md): measurement boundaries, boot baseline and historical LuaJIT ratios.
- [Compare speed on GitHub Actions](benchmarks/README.md#compare-speed-on-github-actions) runs two revisions or compares a candidate with mruby 4.1.1 and CRuby 3.4.1.
- [Plan](docs/PLAN.md): Phase 3 results, the Phase 4 JIT budget and Phase 5 compatibility work.

Track changes as focused commits and PRs. Release tags identify qualified
revisions; attach measurements and logs to releases when they need long-term
retention. Build outputs belong under `build/` or `out/`.

Released under the [MIT License](LICENSE).
