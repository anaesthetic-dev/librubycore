# Optional LuaJIT interpreter comparison

Three project-authored Ruby/Lua pairs do the same bounded arithmetic and visit leaves of a balanced recursive span in the same order. The fourth pair, `numeric_while`, runs the numeric work in explicit loops. Direct execution of the Lua fixtures requires `-joff`. The separate [dual-mode Linux driver](../README.md#luajit-with-and-without-tracing-on-linux) checks each requested mode in memory.

| Pair | Outer count | Checksum at count 1 / 3 | Default checksum |
|---|---:|---:|---:|
| `numeric_while` | 25,000 | 16004 / 104608 | 245382 |
| `numeric` | 25,000 | 16004 / 104608 | 245382 |
| `calls` | 12,000 | 2948 / 989323 | 269037 |
| `records` | 1,000 | 17264 / 554103 | 165370 |

From the repository root, use PATH or select the executables explicitly:

```sh
"${RUBY_CORE_BIN:-ruby-core}" benchmarks/lua_compare/numeric.rb
"${LUAJIT_BIN:-luajit}" -joff benchmarks/lua_compare/numeric.lua
```

PowerShell: `& $env:RUBY_CORE_BIN benchmarks/lua_compare/numeric.rb` and `& $env:LUAJIT_BIN -joff benchmarks/lua_compare/numeric.lua`; alternatively use `ruby-core` and `luajit` from PATH. Substitute `calls` or `records` for the other pairs.

Ruby sends/blocks and Lua lexical functions differ; ordered Ruby Hashes/mutable strings are not Lua tables/interned strings. All numeric intermediates fit exactly. Use identical counts, compare complete output and keep all rounds. The [benchmark record](../../docs/BENCHMARKS.md) explains the historical gap and why these pairs do not measure universal interpreter speed.
