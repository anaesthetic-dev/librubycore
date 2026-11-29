-- Same wrapper, two affine calls and reusable callback as calls.rb.
assert(not jit.status(), "comparison requires LuaJIT -joff")
local bench_iterations = 12000

local function bench_span(first, last, body)
  local width = last - first
  if width > 1 then
    local middle = first + (width - width % 2) / 2
    bench_span(first, middle, body)
    bench_span(middle, last, body)
  elseif first < last then
    body(first)
  end
end

local function bench_affine(value, bias)
  return value * 3 + bias
end

local function bench_apply(value, callback)
  return callback(bench_affine(value, 5))
end

local callback = function(value) return bench_affine(value, 7) % 1009 end
local checksum = 0
local completed = 0
bench_span(0, bench_iterations, function(iteration)
  local seed = iteration % 97
  local total = 0
  bench_span(0, 8, function(step)
    total = total + bench_apply(seed + step * 11, callback)
  end)
  checksum = (checksum * 131 + total + iteration) % 1000003
  completed = completed + 1
end)
if completed ~= bench_iterations then
  error("calls repetition mismatch")
end
print(checksum)
