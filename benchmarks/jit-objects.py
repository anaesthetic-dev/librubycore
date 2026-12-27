#!/usr/bin/env python3
"""Compare objects or iterators on Linux, separately from the primary mean."""
import argparse
import math
from pathlib import Path
import shutil
from statistics import median
from tempfile import TemporaryDirectory

from benchmark_contract import BENCH, binary, digest, require, source_identity, write_json
from jit_common import core_sample, diagnostics, lua_sample, order

RUBY_MARKER = "# timed"
LUA_MARKER = "-- timed"
LUA_GUARD = 'assert(not jit.status(), "comparison requires LuaJIT -joff")'


def lua_class(name, fields="", args="", parent=None):
    table = f"setmetatable({{}}, {parent})" if parent else "{}"
    code = f"local {name} = {table}\n{name}.__index = {name}\n"
    if not parent:
        code += f"function {name}:new({args})\n  return setmetatable({{{fields}}}, self)\nend\n"
    return code


def objects():
    """Setup, timed body and a language-independent result for each engine."""
    ruby = (BENCH / "ivars.rb").read_text(encoding="utf-8")
    setup, body = ruby.split("records = []", 1)
    lua = lua_class("IvarRecord", "first=first, second=second, tag=1, flags=2", "first, second")
    lua += """function IvarRecord:value()
  return self.first + self.second + self.tag + self.flags
end"""
    lua_body = """local records = {}
local i = 0
while i < 30000 do
  records[#records+1] = IvarRecord:new(i, i % 17)
  i = i + 1
end
local total = 0
i = 1
while i <= #records do
  total = total + records[i]:value()
  i = i + 1
end
local checksum = total"""
    yield ("ivars", setup, "records = []" + body, lua, lua_body,
           sum(i + i % 17 + 3 for i in range(30000)), 4)

    for fields, name in ((0, "object_new"), (4, "object_init"), (5, "object_init_5")):
        n = 40000
        args = "i" if fields else ""
        ruby = "class Row\n"
        pairs = ", ".join(f"f{j}=i+{j}" if j else "f0=i" for j in range(fields))
        lua = lua_class("Row", pairs, args)
        if fields:
            ruby += "  def initialize(i)\n    @f0 = i\n"
            ruby += "".join(f"    @f{j} = i + {j}\n" for j in range(1, fields))
            ruby += "  end\n  def value\n    " + " + ".join(f"@f{j}" for j in range(fields)) + "\n  end\n"
            lua += "function Row:value()\n  return " + " + ".join(f"self.f{j}" for j in range(fields)) + "\nend"
        ruby += "end"
        body = f"""rows = []
i = 0
while i < {n}
  rows << Row.new({args})
  i = i + 1
end
if rows[0] == rows[{n-1}]
  raise('object identity')
end
rows.length"""
        lua_body = f"""local rows = {{}}
local i = 0
while i < {n} do
  rows[#rows+1] = Row:new({args})
  i = i + 1
end
if rows[1] == rows[{n}] then
  error('object identity')
end
local checksum = #rows"""
        expected = n
        if fields:
            for i in (0, n // 2, n - 1):
                body += f" + rows[{i}].value"
                lua_body += f" + rows[{i+1}]:value()"
                expected += sum(i + j for j in range(fields))
        yield name, ruby, body, lua, lua_body, expected, 3

    meter = """class Meter
  def initialize
    @a = 3
    @b = 5
    @c = 7
    @d = 11
  end
"""
    lua = lua_class("Meter", "a=3, b=5, c=7, d=11")
    n = 200000
    yield ("ivar_read", meter + """  def read(n)
    i = 0
    sum = 0
    while i < n
      sum = sum + @a + @b + @c + @d
      i = i + 1
    end
    sum
  end
end
obj = Meter.new""", f"obj.read({n})", lua + """function Meter:read(n)
  local i, sum = 0, 0
  while i < n do
    sum = sum + self.a + self.b + self.c + self.d
    i = i + 1
  end
  return sum
end
local obj = Meter:new()""", f"local checksum = obj:read({n})", 26 * n, 4)
    yield ("ivar_write", meter + """  def write(n)
    i = 0
    while i < n
      @a = i
      @b = i + 1
      @c = i + 2
      @d = i + 3
      i = i + 1
    end
    @a + @b + @c + @d
  end
end
obj = Meter.new""", f"obj.write({n})", lua + """function Meter:write(n)
  local i = 0
  while i < n do
    self.a = i
    self.b = i + 1
    self.c = i + 2
    self.d = i + 3
    i = i + 1
  end
  return self.a + self.b + self.c + self.d
end
local obj = Meter:new()""", f"local checksum = obj:write({n})", 4 * (n - 1) + 6, 4)

    n = 120000
    for name, levels in (("method_call", 0), ("inheritance", 4), ("super_call", 1)):
        ruby = """class Base
  def initialize(bias)
    @bias = bias
  end
  def score(x)
    x + @bias
  end
end
"""
        lua = lua_class("Base", "bias=bias", "bias") + """function Base:score(x)
  return x + self.bias
end
"""
        parent = "Base"
        for i in range(1, levels + 1):
            child = f"Child{i}"
            ruby += f"class {child} < {parent}\n"
            lua += lua_class(child, parent=parent)
            if name == "super_call":
                ruby += "  def score(x)\n    super(x) + 1\n  end\n"
                lua += f"function {child}:score(x)\n  return {parent}.score(self, x) + 1\nend\n"
            ruby += "end\n"
            parent = child
        value = 2 if name == "super_call" else 3
        ruby += f"obj = {parent}.new({value})"
        lua += f"local obj = {parent}:new({value})"
        yield (name, ruby, f"""i = 0
sum = 0
while i < {n}
  sum = sum + obj.score(i)
  i = i + 1
end
sum""", lua, f"""local i, sum = 0, 0
while i < {n} do
  sum = sum + obj:score(i)
  i = i + 1
end
local checksum = sum""", n * (n - 1) // 2 + 3 * n, 4)

    for classes in (1, 2, 4, 8):
        ruby = lua = ""
        for i in range(1, classes + 1):
            name = f"Type{i}"
            ruby += f"""class {name}
  def initialize(x)
    @x = x
  end
  def value
    @x + {i}
  end
end
"""
            lua += lua_class(name, "x=x", "x") + f"""function {name}:value()
  return self.x + {i}
end
"""
        ruby += "items = []\n"
        lua += "local items = {}\n"
        for j in range(8):
            t = j % classes + 1
            ruby += f"items << Type{t}.new({100+j-t})\n"
            lua += f"items[{j}] = Type{t}:new({100+j-t})\n"
        yield (f"poly_{classes}", ruby, f"""i = 0
sum = 0
while i < {n}
  sum = sum + items[i % 8].value
  i = i + 1
end
sum""", lua, f"""local i, sum = 0, 0
while i < {n} do
  sum = sum + items[i % 8]:value()
  i = i + 1
end
local checksum = sum""", n // 8 * sum(range(100, 108)), 4)

    n = 100000
    yield ("object_gc", """class Cell
  def initialize(x, y)
    @x = x
    @y = y
  end
  def value
    @x + @y
  end
end""", f"""ring = []
i = 0
sum = 0
while i < {n}
  item = Cell.new(i, i+1)
  ring[i % 256] = item
  sum = sum + item.value
  i = i + 1
end
sum + ring[0].value + ring[255].value""", lua_class("Cell", "x=x, y=y", "x, y") + """function Cell:value()
  return self.x + self.y
end""", f"""local ring = {{}}
local i, sum = 0, 0
while i < {n} do
  local item = Cell:new(i, i+1)
  ring[i % 256] = item
  sum = sum + item:value()
  i = i + 1
end
local checksum = sum + ring[0]:value() + ring[255]:value()""",
           n * n + sum(2 * (n - 1 - (n - 1 - j) % 256) + 1 for j in (0, 255)), 3)

    yield ("object_graph", """class Node
  def initialize(weight, link)
    @weight = weight
    @link = link
  end
  def connect(other)
    @link = other
  end
  def weight
    @weight
  end
  def step
    @link
  end
end
tail = Node.new(0, nil)
head = tail
j = 1
while j < 1024
  head = Node.new(j, head)
  j = j + 1
end
tail.connect(head)""", """p = head
sum = 0
i = 0
while i < 131072
  sum = sum + p.weight
  p = p.step
  i = i + 1
end
if p != head
  raise('broken cycle')
end
sum""", lua_class("Node", "w=weight, link=link", "weight, link") + """function Node:connect(other)
  self.link = other
end
function Node:weight()
  return self.w
end
function Node:step()
  return self.link
end
local tail = Node:new(0, nil)
local head = tail
local j = 1
while j < 1024 do
  head = Node:new(j, head)
  j = j + 1
end
tail:connect(head)""", """local p = head
local sum, i = 0, 0
while i < 131072 do
  sum = sum + p:weight()
  p = p:step()
  i = i + 1
end
if p ~= head then
  error('broken cycle')
end
local checksum = sum""", 128 * sum(range(1024)), 3)


def iterators():
    n = 100000
    ruby = f"a=[]; i=0; while i<{n}; a.push(i); i=i+1; end"
    lua = f"local a = {{}}\nfor i = 1, {n} do a[i] = i-1 end"
    for name, receiver, start in (("integer_times", f"{n}.times", 0),
                                  ("range_each", f"(-50...{n-50}).each", -50),
                                  ("array_each", "a.each", 0)):
        body = f"s=1; {receiver} {{ |x| s=(s+(x+50)*5)%1000003 }}; s"
        array = name == "array_each"
        loop = "for i=1,#a do local x = a[i]" if array else f"for x={start},{start+n-1} do"
        lua_body = f"local s=1\n{loop}\n  s=(s+(x+50)*5)%1000003\nend\nlocal checksum = s"
        expected = (1 + sum((x + 50) * 5 for x in range(start, start + n))) % 1000003
        yield name, ruby if array else "", body, lua if array else "", lua_body, expected, 5

    body = ("s=0; b=a.map { |x| y=(x*3+7)%1009; s=s+y; y }; "
            f"s+b.length+b[0]+b[{n//2}]+b[-1]")
    lua_body = f"""local b, s = {{}}, 0
for i = 1, #a do
  local y = (a[i]*3+7)%1009
  s = s+y
  b[i] = y
end
local checksum = s+#b+b[1]+b[{n//2+1}]+b[#b]"""
    values = [(x * 3 + 7) % 1009 for x in range(n)]
    expected = sum(values) + n + values[0] + values[n // 2] + values[-1]
    yield "array_map", ruby, body, lua, lua_body, expected, 5

    # The control includes the Ruby prelude block and a nonlocal return.
    # Lua's loop breaks directly. Neither runtime can omit the search.
    last = n - 2
    yield ("enumerable_find", ruby, f"a.find {{ |x| x >= {last} }}", lua,
           f"""local checksum
for i = 1, #a do
  if a[i] >= {last} then checksum = a[i] break end
end""", last, 2)


def fixtures(directory, suite):
    cases = iterators if suite == "iterators" else objects
    for name, ruby, body, lua, lua_body, expected, count in cases():
        rb_file = directory / (name + ".rb")
        lua_file = directory / (name + ".lua")
        rb_file.write_text(f"{ruby.rstrip()}\n\n{RUBY_MARKER}\n{body.strip()}\n", encoding="utf-8")
        lua_file.write_text(f"{LUA_GUARD}\n{lua.rstrip()}\n\n{LUA_MARKER}\n{lua_body.strip()}\n"
                            "print(checksum)\n", encoding="utf-8")
        yield name, dict(source=str(rb_file), lua_source=str(lua_file), marker=RUBY_MARKER,
                         lua_marker=LUA_MARKER, checksum=expected), count


def measure(name, entry, count, programs, rounds):
    identity = source_identity(entry)
    samples, steps, previous_steps = [], set(), set()
    for i in range(rounds):
        row = {}
        for key in order(list(programs), i):
            program, mode = programs[key]
            if mode in ("on", "off"):
                row[key] = lua_sample(program, mode, entry, count)
            else:
                result, stderr, _ = core_sample(program, mode, entry, count)
                require(not stderr, f"{name} {key}: unexpected output {stderr[:240]!r}")
                counts = previous_steps if key == "previous" else steps
                counts.add(result["vm_steps"])
                row[key] = result
            require(row[key]["cpu_ms"] > 0, f"{name} {key}: invalid CPU time")
        samples.append(row)
    exe, mode = programs["direct"]
    result, stderr, _ = core_sample(exe, mode, entry, count, profile=True)
    steps.add(result["vm_steps"])
    require(len(steps) == 1, f"{name}: inconsistent Core step counts {steps}")
    # The updated prelude changes Array#find dispatch and shifts the boot heap
    # slightly, which can move GC sweep boundaries on allocating workloads
    # (changing how many Class#new calls take a builtin step). Candidate idle
    # and direct must still match exactly on every workload.
    allocating = {"enumerable_find", "ivars", "object_new", "object_init", "object_init_5", "object_gc"}
    if previous_steps:
        require(len(previous_steps) == 1 and (name in allocating or steps == previous_steps),
                f"{name}: inconsistent previous step counts {previous_steps} vs {steps}")
    require(identity == source_identity(entry), f"{name}: source changed during measurement")
    for key in ("source", "lua_source"):
        identity[key] = Path(identity[key]).name
    data = dict(source=identity, rounds=samples, diagnostics=diagnostics(stderr, mode))
    for clock in ("cpu_ms", "wall_ms"):
        data[clock] = {k: median(row[k][clock] / count for row in samples) for k in programs}
    cpu = data["cpu_ms"]
    data["ratios"] = {key: cpu["direct"] / cpu[key] for key in programs if key != "direct"}
    print(name, *(f"{k}={ms:.3f}ms" for k, ms in cpu.items()), flush=True)
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", type=Path, required=True, help="Release build with RB_ENABLE_JIT=ON")
    parser.add_argument("--previous", type=Path, help="previous build with a direct backend")
    parser.add_argument("--suite", choices=["objects", "iterators"], default="objects")
    parser.add_argument("--luajit", type=Path, default=shutil.which("luajit"))
    parser.add_argument("--rounds", type=int, default=10)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    require(args.rounds > 0 and not args.out.exists(), "check rounds and output path")
    require(args.luajit, "LuaJIT is required")
    exe, lua = binary(args.candidate / "ruby-steady"), binary(args.luajit)
    programs = {"idle": (exe, "idle"), "direct": (exe, "direct"),
                "lj_on": (lua, "on"), "lj_off": (lua, "off")}
    if args.previous:
        programs["previous"] = (binary(args.previous / "ruby-steady"), "direct")
    paths = {k: spec[0] for k, spec in programs.items()}
    paths.update(generator=Path(__file__), lua_runner=BENCH / "luajit-steady.lua",
                 helpers=BENCH / "jit_common.py", ivars=BENCH / "ivars.rb")
    hashes = {k: digest(path) for k, path in paths.items()}
    with TemporaryDirectory() as directory:
        workloads = {name: measure(name, entry, count, programs, args.rounds)
                     for name, entry, count in fixtures(Path(directory), args.suite)}
    require(hashes == {k: digest(path) for k, path in paths.items()}, "inputs changed during measurement")
    means = {k: math.exp(sum(math.log(w["ratios"][k]) for w in workloads.values()) / len(workloads))
             for k in programs if k != "direct"}
    print(args.suite, "geometric means", *(f"direct/{k}={r:.3f}" for k, r in means.items()))
    write_json(dict(suite=args.suite, sha256=hashes, workloads=workloads, geometric_means=means), args.out)


if __name__ == "__main__":
    main()
