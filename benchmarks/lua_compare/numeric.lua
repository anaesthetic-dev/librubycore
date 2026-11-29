-- Authored bounded integer work; paired with numeric.rb.
assert(not jit.status(), "comparison requires LuaJIT -joff")
local bench_iterations = 25000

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

local checksum = 0
local completed = 0
bench_span(0, bench_iterations, function(iteration)
  local value = iteration % 97 + 1
  local total = 0
  bench_span(0, 16, function(step)
    value = (value * 17 + step * 13 + 7) % 1009
    if value < 504 then
      total = total + value * 3 + step
    else
      total = total + value * 2 - step
    end
  end)
  checksum = (checksum * 131 + total + value + iteration) % 1000003
  completed = completed + 1
end)
if completed ~= bench_iterations then
  error("numeric repetition mismatch")
end
print(checksum)
