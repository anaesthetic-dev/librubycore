# Bounded 64-record batches: copied String keys, replacement, misses and callbacks.
bench_iterations = 9362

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

def bench_records(seed)
  labels = ['ash', 'birch', 'cedar', 'dogwood', 'elm', 'fir', 'ginkgo', 'hazel']
  rows = []
  bench_span(0, 64) { |index|
    name = labels[index % 8] + ':' + labels[(index + 3) % 8]
    score = (index * 17 + seed) % 997
    if index % 4 == 0
      score = score + 0.5
    end
    rows.push({'name' => name, 'score' => score})
  }
  totals = {}
  score_sum = 0
  name_sum = 0
  missing_sum = 0
  rows.each { |row|
    row['name'] = row['name'] + '!'
    row['score'] = (row['score'] + 0.5) * 2
    if row.key?('absent')
      raise('record missing-key mismatch')
    end
    missing = row.fetch('absent') { |key| row['name'].bytesize }
    score = row['score'].to_i
    score_sum = score_sum + score
    name_sum = name_sum + row['name'].bytesize
    missing_sum = missing_sum + missing
    totals[row['name']] = totals.fetch(row['name'], 0) + score
  }
  reduced = 0
  totals.each { |name, score| reduced = reduced + score }
  if reduced != score_sum || totals.size != 8 || rows.length != 64 || name_sum != 720 || missing_sum != 720
    raise('record reduction mismatch')
  end
  result = reduced + name_sum + missing_sum + totals.size
  expected = 60102 + seed * 128
  if seed >= 11
    expected = expected - 1994
  end
  if result != expected
    raise('record score mismatch')
  end
  result
end

checksum = 0
completed = 0
bench_span(0, bench_iterations) { |iteration|
  result = bench_records(iteration % 16)
  checksum = (checksum * 131 + result + iteration) % 1000003
  completed = completed + 1
}
if completed != bench_iterations
  raise('record repetition mismatch')
end
checksum
