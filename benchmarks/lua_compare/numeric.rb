# Authored bounded integer work; paired with numeric.lua, not an idiomatic-for test.
bench_iterations = 25000

def bench_span(first, last, &body)
  width = last - first
  if width > 1
    middle = first + (width - width % 2) / 2
    bench_span(first, middle, &body)
    bench_span(middle, last, &body)
  else
    if first < last
      yield(first)
    end
  end
end

checksum = 0
completed = 0
bench_span(0, bench_iterations) { |iteration|
  value = iteration % 97 + 1
  total = 0
  bench_span(0, 16) { |step|
    value = (value * 17 + step * 13 + 7) % 1009
    if value < 504
      total = total + value * 3 + step
    else
      total = total + value * 2 - step
    end
  }
  checksum = (checksum * 131 + total + value + iteration) % 1000003
  completed = completed + 1
}
if completed != bench_iterations
  raise('numeric repetition mismatch')
end
checksum
