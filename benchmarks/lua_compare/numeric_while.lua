-- Same numeric leaves as numeric.lua, without its recursive iterator.
assert(not jit.status(), "comparison requires LuaJIT -joff")
local bench_iterations = 25000

local checksum = 0
local iteration = 0
while iteration < bench_iterations do
  local value = iteration % 97 + 1
  local total = 0
  local step = 0
  while step < 16 do
    value = (value * 17 + step * 13 + 7) % 1009
    if value < 504 then
      total = total + value * 3 + step
    else
      total = total + value * 2 - step
    end
    step = step + 1
  end
  checksum = (checksum * 131 + total + value + iteration) % 1000003
  iteration = iteration + 1
end
print(checksum)
