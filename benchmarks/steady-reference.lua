-- LuaJIT reference for numeric, calls and records, with their setup run once.
assert(not jit.status(), "comparison requires LuaJIT -joff")
local ffi = require("ffi")
ffi.cdef[[
int QueryPerformanceCounter(int64_t *value);
int QueryPerformanceFrequency(int64_t *value);
]]
local kernel = ffi.load("kernel32")
local counter = ffi.new("int64_t[1]")
assert(kernel.QueryPerformanceFrequency(counter) ~= 0)
local frequency = tonumber(counter[0])
local function ticks()
    assert(kernel.QueryPerformanceCounter(counter) ~= 0)
    return tonumber(counter[0])
end

local path, marker, checksum, iterations = unpack(arg)
local expected, count = tonumber(checksum), tonumber(iterations)
assert(#arg == 4 and marker ~= "" and expected and count and count >= 1 and count == math.floor(count),
       "usage: luajit -joff steady-reference.lua source.lua body-line-prefix checksum iterations")
local file = assert(io.open(path, "rb"))
local source = file:read("*a"):gsub("\r\n", "\n")
file:close()
local split = assert(source:find("\n" .. marker, 1, true), "missing body marker")
assert(not source:find("\n" .. marker, split + 1, true), "duplicate body marker")
local suffix, replaced = source:sub(split + 1):gsub("\nprint%(checksum%)%s*$", "\nreturn checksum\nend\n")
assert(replaced == 1, "expected final checksum print")
source = source:sub(1, split) .. "return function()\n" .. suffix
local started = ticks()
local code = assert(loadstring(source, "@" .. path))
local compile_ms = (ticks() - started) * 1000 / frequency
started = ticks()
local body = code()
local setup_ms = (ticks() - started) * 1000 / frequency
for _ = 1, 2 do assert(body() == expected, "warmup checksum mismatch") end
started = ticks()
for _ = 1, count do assert(body() == expected, "checksum mismatch") end
local wall_ms = (ticks() - started) * 1000 / frequency
print(string.format("checksum=%d iterations=%d warmups=2 compile_ms=%.6f setup_ms=%.6f wall_ms=%.6f",
                    expected, count, compile_ms, setup_ms, wall_ms))
