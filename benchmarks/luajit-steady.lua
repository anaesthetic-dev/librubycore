-- Optional Linux reference. Keep the checked-in interpreter fixtures unchanged.
local ffi = require("ffi")
local path, marker, expected, count, mode, cpu_clock, wall_clock = unpack(arg)
expected, count = assert(tonumber(expected)), assert(tonumber(count))
assert(#arg == 7 and (mode == "on" or mode == "off") and count >= 1 and count % 1 == 0)
local enabled = mode == "on"
assert(jit.status() == enabled, "unexpected LuaJIT mode")

ffi.cdef[[
struct timespec { long tv_sec; long tv_nsec; };
int clock_gettime(int clock, struct timespec *ts);
]]
local ts = ffi.new("struct timespec[1]")
local function ticks(clock)
    assert(ffi.C.clock_gettime(clock, ts) == 0)
    return tonumber(ts[0].tv_sec) * 1000 + tonumber(ts[0].tv_nsec) / 1e6
end
cpu_clock, wall_clock = assert(tonumber(cpu_clock)), assert(tonumber(wall_clock))
local file = assert(io.open(path, "rb"))
local source = file:read("*a"):gsub("\r\n", "\n")
file:close()
local guard = 'assert(not jit.status(), "comparison requires LuaJIT -joff")'
local first, last = source:find(guard, 1, true)
assert(first and not source:find(guard, last + 1, true), "expected exactly one mode check")
if enabled then
    source = source:sub(1, first - 1) .. 'assert(jit.status())' .. source:sub(last + 1)
end
local split = assert(source:find("\n" .. marker, 1, true), "missing body marker")
assert(not source:find("\n" .. marker, split + 1, true), "duplicate body marker")
local suffix, replaced = source:sub(split + 1):gsub("\nprint%(checksum%)%s*$", "\nreturn checksum\nend\n")
assert(replaced == 1, "expected final checksum print")
local factory = assert(loadstring(source:sub(1, split) .. "return function()\n" .. suffix, "@" .. path))
local body = factory()
for _ = 1, 2 do assert(body() == expected, "warmup checksum mismatch") end
local cpu, wall = ticks(cpu_clock), ticks(wall_clock)
for _ = 1, count do assert(body() == expected, "checksum mismatch") end
wall, cpu = ticks(wall_clock) - wall, ticks(cpu_clock) - cpu
assert(jit.status() == enabled)
-- Traces can be discarded or never formed. Keep those windows too.
print(string.format("%d %d %.6f %.6f", expected, count, cpu, wall))
