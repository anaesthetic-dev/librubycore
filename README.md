# librubycore

A small, embeddable Ruby runtime written from scratch in C11. The goal is to
let game engines and servers run Ruby scripts for tasks such as updating
game rules or handling events inside a larger application.

**Work in progress.** The runtime implements a [subset of Ruby 3.4](docs/COMPATIBILITY.md).
Language features and standard libraries are still missing. It has its own
C API and cannot load CRuby native extensions. Run trusted scripts only.

## Try it

Use a 64-bit C compiler, CMake 3.22 or newer and Ninja. You can build the
runtime without installing Ruby.

```sh
cmake --preset release
cmake --build --preset release -j2
build/release/ruby-core -e 'health = 100; damage = 15; health - damage'
# 85
```

## Use it in your application

Link the `rubycore` CMake target and include `<ruby_core.h>`. The
[example C host](cmake/embedding/embedder.c) opens a VM, runs Ruby and
reads the result. See the [embedding guide](docs/EMBEDDING.md) for the build steps.

The default **Core** profile includes the compiler, bytecode interpreter,
generational garbage collector and Math. **Standard** adds selected libraries
including IO, File and Thread. An experimental JIT is available on Linux x86-64.

[Documentation](docs/README.md) · [Examples](examples/) · [Benchmarks](docs/BENCHMARKS.md) · [Contributing](CONTRIBUTING.md) · [MIT license](LICENSE)
