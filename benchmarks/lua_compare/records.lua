-- Fixed ASCII names, 32 records and eight string-key totals per batch.
assert(not jit.status(), "comparison requires LuaJIT -joff")
local bench_iterations = 1000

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

local function bench_records(seed)
  local labels = {'ash', 'birch', 'cedar', 'dogwood', 'elm', 'fir', 'ginkgo', 'hazel'}
  local rows = {}
  bench_span(0, 32, function(index)
    local name = (labels[index % 8 + 1] .. ':') .. labels[(index + 3) % 8 + 1]
    table.insert(rows, {['name'] = name, ['score'] = (index * 17 + seed) % 997})
  end)
  local totals = {}
  local score_sum = 0
  local name_sum = 0
  local unique = 0
  bench_span(0, 32, function(index)
    local row = rows[index + 1]
    row['name'] = row['name'] .. '!'
    row['score'] = row['score'] * 2 + 1
    if row['absent'] ~= nil then
      error('record missing-key mismatch')
    end
    local name = row['name']
    local score = row['score']
    local old = totals[name]
    if old == nil then
      old = 0
      unique = unique + 1
    end
    totals[name] = old + score
    score_sum = score_sum + score
    name_sum = name_sum + #name
  end)
  local reduced = 0
  bench_span(0, 8, function(index)
    local name = ((labels[index + 1] .. ':') .. labels[(index + 3) % 8 + 1]) .. '!'
    reduced = reduced + totals[name]
  end)
  if reduced ~= score_sum or unique ~= 8 or #rows ~= 32 or name_sum ~= 360 then
    error('record reduction mismatch')
  end
  return reduced + name_sum + unique
end

local checksum = 0
local completed = 0
bench_span(0, bench_iterations, function(iteration)
  checksum = (checksum * 131 + bench_records(iteration % 16) + iteration) % 1000003
  completed = completed + 1
end)
if completed ~= bench_iterations then
  error('records repetition mismatch')
end
print(checksum)
