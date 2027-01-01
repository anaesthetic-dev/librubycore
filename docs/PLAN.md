# Roadmap

librubycore aims to make Ruby practical as a scripting language inside game
engines and server applications. The runtime targets Ruby 3.4 behavior and
has its own C interface. Compatibility is still partial.

## Available today

- A C11 frontend, bytecode compiler, interpreter and non-moving generational
  collector. The host application controls the lifetime of each VM.
- Core and Standard [gem profiles](GEMS.md), source loading and
  [compiled libraries](LOADING.md).
- An opt-in [JIT for Linux x86-64](BUILDING.md#experimental-jit). Unsupported
  operations can return to the interpreter.

## Open work

| Area | What remains |
| --- | --- |
| Ruby semantics | Expand syntax, reflection and exception behavior. Test observable differences against Ruby 3.4. |
| Standard libraries | Broaden String, encoding, regular expression, IO and File support. |
| Concurrency | Extend Thread behavior and define the ownership rules needed for more concurrency features. |
| Native integration | Expand the C API and document compatibility guarantees for host applications. |
| Performance | Reduce the cost of compiling short-lived code and measure larger workloads, including startup and memory. |

The [compatibility matrix](COMPATIBILITY.md) lists individual gaps.
A script that runs in CRuby can still encounter missing methods or syntax.

## Development history

The [original plan](history/PLAN.md) records earlier targets, experiments
and tradeoffs. Its phase numbers describe engineering milestones. The
[measurement archive](history/BENCHMARKS.md) keeps the results for each
revision, including experiments that were reverted.
