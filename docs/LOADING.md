# Native extensions and library loading

## Available when the interpreter opens

`rb_open` installs the built-in `Math` module in each state. It does not read a
file or add a feature to `$LOADED_FEATURES`. Both `Math.sqrt(144)` and an
implicit `sqrt(144)` inside a class that includes `Math` work immediately.

The module provides `PI`, `E`, `DomainError` and these functions for Integer and
Float inputs. Results are Floats from the C math library.

| Group | Functions |
| --- | --- |
| Roots and distances | `sqrt`, `cbrt`, `hypot` |
| Exponentials | `exp`, `log` with an optional base, `log2`, `log10` |
| Angles | `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2` |
| Hyperbolic | `sinh`, `cosh`, `tanh` |

## A host-provided extension

Compile against `include/ruby_core.h` and link the CMake `rubycore` target.
Call `rb_install_builtin(state, init_geometry)` once when setting up a state.

```c
#include <ruby_core.h>

static rb_status init_geometry(rb_handle_scope *scope) {
    rb_handle mod, sides;
    rb_status st = rb_define_module(scope, NULL, "Geometry", &mod);
    if (st == RB_OK) st = rb_make_integer(scope, 3, &sides);
    if (st == RB_OK) st = rb_define_constant(scope, &mod, "TRIANGLE", sides);
    return st;
}
```

The initializer's handles expire on return. A callback can use the current
scope to create values, call Ruby methods, raise an exception or return an
existing handle. Pass `RB_TRANSFER` back unchanged. A failed initializer can
leave earlier successful definitions in place. Discard the state if setup
needs to be atomic.

For a typed payload, define a direct subclass of Object and pass it to
`rb_wrap_data`. The host owns the payload until the call succeeds. Keep the
type descriptor and any native method contexts alive for the state's lifetime.
The optional traced reference can hold a Ruby collection. Never retain
scoped handles in a payload. `rb_get_data` checks descriptor identity and can
return a fresh handle to the reference. The release function frees native
resources once and must avoid VM calls. The host accounts for external payload
memory separately from the VM heap limit.

## Loading a library

```ruby
# lib/answer.rb
module Answer
  VALUE = 42
end
```

```ruby
# main.rb, run with ruby-core -I lib main.rb
autoload :Answer, "answer"
Answer::VALUE
```

| Operation | Behavior |
| --- | --- |
| `require "answer"` | Searches each directory in order. Tries `.rb` then `.rbc` in each. Returns true on first successful execution and false for a loaded or recursively requested file. |
| `require_relative "answer"` | Starts from the directory of the calling Ruby code. A relative request without a source location raises LoadError. |
| `load "answer.rb"` | Uses the exact name, searches the load path then the working directory, executes each time and returns true. An optional true or Module argument scopes definitions to an anonymous or supplied module. |
| `autoload :Answer, "answer"` | Registers a pending constant. Reading it runs the import. `autoload?(:Answer)` returns the pending path or nil. |
| `rb_eval_file(scope, path, out)` | Runs the exact source or compiled file as a program and returns its last expression. |

The arrays `$LOAD_PATH` (`$:`) and `$LOADED_FEATURES` (`$"`) belong to each
state. Append directories with `-I dir`, `rb_add_load_path` or
`$LOAD_PATH << "lib"`. Use `./` for an explicit working-directory import.
The loader uses resolved paths to compare features. A failed import may be
retried. Ruby side effects before a failure remain visible.

## Compiling for deployment

```sh
rubyc compile lib/answer.rb -o lib/answer.rbc
ruby-core -I lib -e 'require "answer.rbc"; Answer::VALUE'
```

Distribute the compiled files in the same relative layout as the sources.
Each image contains one program and its nested methods and blocks. Imports
remain separate files. Compiling does not execute the program. No Ruby
interpreter, installed parser or Python is required for the build.

The 16-byte v1 header contains `RBC\0`, a little-endian version, total byte
length and a 32-bit FNV-1a checksum of the payload. The portable payload uses
canonical unsigned LEB128 fields, typed literals, logical instruction quads,
parameters, handlers and statement locations. The runtime interns symbols and
rebuilds packed instructions, caches and frame templates. The checksum detects
accidental damage. It supplies no authentication. Treat compiled files with
the same trust as source. The interpreter has access to host files and is
unsuitable as a sandbox.

Source and image inputs have an 8 MiB limit each. The v1 reader bounds nesting
to 32 code levels, 4,096 locals, 65,536 registers and constants each, 262,144
instructions, 4 MiB of metadata and 4,096 handlers per unit. Unsupported or
malformed images raise `LoadError`. Recompile from source after an incompatible
version change.

## Scope

Paths are Strings and must designate regular files. This stage covers the
interpreter's existing Ruby subset, with per-state loading and cycle detection
on the active Fiber and its resumers. Concurrent initialization across
independently suspended Fibers is outside this contract. Wrapped loads scope
definitions using the module as `self`. Full MRI wrapper identity, path
coercion, inherited autoload reflection, package and version resolution,
automatic disk caches, and shared-library extensions remain open.
