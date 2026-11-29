# Wrapper, two affine sends and one actual reusable lambda invocation.
bench_iterations = 12000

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

def bench_affine(value, bias)
  value * 3 + bias
end

def bench_apply(value, callback)
  callback.call(bench_affine(value, 5))
end

callback = ->(value) { bench_affine(value, 7) % 1009 }
checksum = 0
completed = 0
bench_span(0, bench_iterations) { |iteration|
  seed = iteration % 97
  total = 0
  bench_span(0, 8) { |step|
    total = total + bench_apply(seed + step * 11, callback)
  }
  checksum = (checksum * 131 + total + iteration) % 1000003
  completed = completed + 1
}
if completed != bench_iterations
  raise('calls repetition mismatch')
end
checksum
