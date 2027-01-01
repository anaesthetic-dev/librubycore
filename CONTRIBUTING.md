# Contributing to librubycore

Small Ruby programs that expose a missing feature, a crash or a difference
from Ruby 3.4 are especially useful. Start with the
[compatibility matrix](docs/COMPATIBILITY.md) and the [examples](examples/).

## Report a problem

Include a minimal script, the expected and actual results, and the revision
you tested. Mention the operating system, CPU architecture, compiler, build
profile and JIT settings. For a compatibility issue, include the CRuby
version and its output if available.

## Test a change

Use CMake 3.22 or newer, Ninja and a 64-bit C compiler. From the repository root
run the Core tests with these commands.

```sh
cmake --preset test
cmake --build --preset test -j2
ctest --preset test -j2
```

For Standard libraries, use `standard-test` in all three commands. See
[build configurations](docs/BUILDING.md#development-presets) for sanitizer,
general dispatch and bytecode options.

## Open a pull request

Explain the behavior you changed and how you checked it. Include a focused
regression test for fixes and update the relevant guide when behavior changes.
For speed or memory claims, include the baseline revision, the command,
the verified result and the measurement conditions. The
[benchmark guide](benchmarks/README.md) describes how to compare runs.
