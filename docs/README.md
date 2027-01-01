# librubycore documentation

## Run Ruby

| I want to… | Start here |
| --- | --- |
| Build the CLI or enable the JIT | [Build and run](BUILDING.md) |
| Check whether a script will work | [Ruby 3.4 compatibility](COMPATIBILITY.md) |
| Choose Core or Standard and add a C gem | [Built-in gems](GEMS.md) |
| Load Ruby files or precompile bytecode | [Library loading and `.rbc` files](LOADING.md) |
| Run Ruby inside an application | [Embedding guide](EMBEDDING.md) and [C API](../include/ruby_core.h) |

## Work on the runtime

- [Architecture](ARCHITECTURE.md) covers object lifetimes, dispatch, compilation and recovery.
- [Benchmarks](BENCHMARKS.md) explains what the numbers measure and how to reproduce them.
- [Roadmap](PLAN.md) lists open work and links to the original development notes.
- [Contributing](../CONTRIBUTING.md) covers bug reports, tests and changes.

The [development history](history/PLAN.md) and [measurement archive](history/BENCHMARKS.md)
preserve earlier experiments. Their build instructions and budgets vary by revision.
