# Build and run

Use a 64-bit C toolchain, CMake 3.22 or newer, and Ninja for the presets.
No installed Ruby, Python, downloaded parser, or interpreter-generated tables
are needed to build, generate gem images, or run the ordinary tests.

```sh
cmake --preset release
cmake --build --preset release -j2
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
limited to 8 MiB. The [41 examples](../examples/) have exact output checks.

## Built-ins and file loading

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
files accessible to the host process. See the [loading guide](LOADING.md).

## Direct bootstrap with `cc`

From the repository root, in a shell/compiler combination supporting wildcards:

```sh
cc -std=c11 -O2 src/*.c tools/ruby_core.c -lm -o ruby-core
./ruby-core examples/optional_only.rb
# 42
```

On Windows, MinGW GCC also accepts `-o ruby-core.exe`. With GNU-driver Clang
targeting the Microsoft CRT, add `-D_CRT_SECURE_NO_WARNINGS`. The command
uses the empty built-in gem registry and skips generation.
It intentionally uses a single optimization level for simplicity; use the
release preset for comparable size and performance measurements.

## Development presets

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
cmake --build --preset test -j2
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
use native [GitHub Actions jobs](../.github/workflows/ci.yml).

## Configuration

| CMake setting | Default | Meaning |
|---|---:|---|
| `RB_GEM_PROFILE` | `core` | Built-in gem set, also accepts `standard` and `none` |
| `RB_GEMS` | unset | Explicit list of gems overriding profile selection |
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
The mixed target profile is `-O2` hot and `-Os` for the frontend and
image loader (`/O2` and `/O1` on MSVC). The host generator is independently
compiled at `-O2`/`/O2`, without built-in gems and with private compiler intrinsics.

## Experimental JIT

Native code generation currently requires Linux x86-64.

```sh
nice -n 10 cmake -S . -B build/jit -DCMAKE_BUILD_TYPE=Release -DRB_ENABLE_JIT=ON
nice -n 10 cmake --build build/jit --target ruby-core -j2
RB_JIT=direct RB_JIT_PROFILE=1 nice -n 10 build/jit/ruby-core benchmarks/lua_compare/numeric_while.rb
```

The CLI and `ruby-steady` default to interpretation even in a JIT build.
Set `RB_JIT=direct` to enable native compilation or `RB_JIT=copy` to try the optional
templates in a build configured with `-DRB_JIT_TEMPLATES=ON`. `RB_JIT_PROFILE=1` adds a diagnostic report on stderr and works
independently of compilation. The CLI result stays on stdout.
`RB_JIT_CODE_LIMIT` sets the executable page budget per state in bytes
(4,096 through 1,048,576, default 1,048,576). Zero, invalid settings and
unavailable backends leave execution in the interpreter.

The JIT can pack several regions into a 4 KiB executable page. The
[publication and retirement rules](ARCHITECTURE.md#publication-and-retirement)
describe how code is shared, invalidated and evicted.
The [specialization benchmarks](../benchmarks/README.md#loop-specialization-and-cache-pressure)
exercise branch exits, changing divisors and a one-page cache.

Embedders can call `rb_set_jit_limit(state, bytes)` after `rb_open` to enable
the direct backend. The API ignores environment variables and returns
`RB_LIMIT` for unavailable configurations or invalid nonzero budgets.
Passing zero releases the cache. See the [measurement guide](../benchmarks/README.md#native-loop-comparison-on-linux)
for checked runs against both LuaJIT modes.

## Gem profiles and cross compilation

The default Core profile includes Math. The [Standard profile](GEMS.md)
adds numeric, String, Array, reflection, IO, File and thread functionality at startup.
Load StringIO with `require "stringio"`. Use the `standard`, `standard-test`
or `standard-asan` preset for these builds.

C-only gems need no host image compiler. For gems with optional Ruby sources,
cross builds require `-DRB_PRELUDE_TOOL=<host-executable>`, `-DHOST_CC=<native-compiler>`
or a matching checked-in gem image. Native builds generate images in the build
tree with the project's C frontend.
