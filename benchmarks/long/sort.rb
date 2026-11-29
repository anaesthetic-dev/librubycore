# Three-way Ruby quicksort; the C oracle uses insertion sort on exact half-units.
bench_iterations = 3344

def bench_span(first, last, &body)
  if last - first > 1
    middle = first + (last - first) / 2
    bench_span(first, middle, &body)
    bench_span(middle, last, &body)
  else
    if first < last
      yield(first)
    end
  end
end

def bench_quicksort(values)
  if values.length <= 1
    values
  else
    pivot = values[values.length / 2]
    lower = []
    equal = []
    higher = []
    values.each { |value|
      if value < pivot
        lower.push(value)
      else
        if value > pivot
          higher.push(value)
        else
          equal.push(value)
        end
      end
    }
    result = []
    bench_quicksort(lower).each { |value| result.push(value) }
    equal.each { |value| result.push(value) }
    bench_quicksort(higher).each { |value| result.push(value) }
    result
  end
end

input = []
bench_span(0, 192) { |index|
  value = (index * 73 + 19) % 257
  if index % 4 == 0
    value = value + 0.5
  end
  input.push(value)
}
checksum = 0
completed = 0
bench_span(0, bench_iterations) { |iteration|
  sorted = bench_quicksort(input)
  previous = -1
  position = 0
  sum = 0
  digest = 0
  sorted.each { |value|
    if previous > value
      raise('sort order mismatch')
    end
    previous = value
    position = position + 1
    scaled = (value.to_f * 2).to_i
    sum = sum + scaled
    digest = (digest + position * scaled) % 1000003
  }
  if position != 192 || sum != 48608 || digest != 270214 || input.length != 192
    raise('sort result mismatch')
  end
  checksum = (checksum * 131 + sum + digest + iteration) % 1000003
  completed = completed + 1
}
if completed != bench_iterations
  raise('sort repetition mismatch')
end
checksum
