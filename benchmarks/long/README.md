# Long Ruby workloads

Run a release build of Ruby Core; no external interpreter or runner is required.
Set `RUBY_CORE_BIN` to the CLI path, or put `ruby-core` on PATH. From the repository root:

```sh
"${RUBY_CORE_BIN:-ruby-core}" benchmarks/long/search.rb
```

In PowerShell: `& $env:RUBY_CORE_BIN benchmarks/long/search.rb`, or use `ruby-core` from PATH.

| File | Fixed work per process | Expected line |
|---|---|---:|
| `search.rb` | 71 eight-queens searches, 92 solutions each | 412303 |
| `sort.rb` | 3,344 mixed Integer/Float quicksorts of 192 items | 425495 |
| `records.rb` | 9,362 batches of 64 String/Hash records | 72853 |
| `pipeline.rb` | 8,623 32-event Enumerator/Fiber pipelines | 261690 |

Each checks its own work and returns a single number for the CLI to print. These programs preserve their original recursive/block structure and iteration counts. New `while` comparisons get new names. Run one process at a time for timing. Passing the checksums is not evidence for a throughput claim; see [measurement boundaries](../../docs/BENCHMARKS.md).
