# Performance and footprint

These snapshots use revision `d688126`. The results depend on the machine,
compiler, build profile and workload. See the [benchmark guide](../benchmarks/README.md)
for runners and the [measurement archive](history/BENCHMARKS.md) for earlier experiments.

## Binary size and startup

[Debian, GCC 14, Release with LTO](https://github.com/anaesthetic-dev/librubycore/actions/runs/52846849408/job/163594943663)

| Profile | Stripped CLI, bytes | Heap requested at startup, bytes |
| --- | ---: | ---: |
| Core | 445,320 | 98,187 |
| Core with direct JIT | 592,808 | 98,211 |
| Standard | 662,728 | 191,733 |
| Standard with direct JIT | 810,224 | 191,757 |

Startup measures allocations requested when opening a state. A running
application also needs memory for Ruby objects, VM stacks, allocator
overhead and any generated native code. To select a profile, see
[Build and run](BUILDING.md).

## A Ruby application

The [headless Optcarrot run](https://github.com/anaesthetic-dev/librubycore/actions/runs/52846849396)
exercised the NES emulator on Ubuntu 24.04 x86-64. All engines produced
the same pixel and CPU RAM checksum for 60 frames. Times are medians
from five rounds. Lower is faster.

| Workload | Interpreter | Direct JIT |
| --- | ---: | ---: |
| Full emulator, Standard, wall time | 2,363.67 ms | 2,468.46 ms |
| Isolated CPU, Core, thread CPU time | 30.73 ms | 20.16 ms |

The JIT accelerated the isolated CPU loop. The full run was slower with
the JIT enabled. It includes process startup, library loading, reset,
rendering, verification and shutdown. The isolated CPU test starts after
two warmups. The two rows measure different amounts of work.

[Full results and other Ruby engines](history/BENCHMARKS.md#full-nes-startup-and-rendering)
· [Run Optcarrot](../benchmarks/README.md#optcarrot-on-github-actions)

## Reproduce a measurement

- [Compare two revisions](../benchmarks/README.md#compare-speed-on-github-actions)
  on the same runner and verify outputs before interpreting timings.
- [Compare the JIT with LuaJIT](../benchmarks/README.md#native-loop-comparison-on-linux)
  with tracing enabled and disabled as separate controls.
- [Measure Standard library operations](../benchmarks/README.md#standard-bulk-operations)
  and review the [original paired measurements](history/BENCHMARKS.md#standard-bulk-operations).
- [Check VM behavior across execution modes](../benchmarks/README.md#reproduce-the-differential-corpus)
  when a change affects compilation or interpreter recovery.
