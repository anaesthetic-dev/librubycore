# Fixed ASCII names, 32 records and eight string-key totals per batch.
bench_iterations = 1000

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

def bench_records(seed)
  labels = ['ash', 'birch', 'cedar', 'dogwood', 'elm', 'fir', 'ginkgo', 'hazel']
  rows = []
  bench_span(0, 32) { |index|
    name = labels[index % 8] + ':' + labels[(index + 3) % 8]
    rows.push({'name' => name, 'score' => (index * 17 + seed) % 997})
  }
  totals = {}
  score_sum = 0
  name_sum = 0
  unique = 0
  bench_span(0, 32) { |index|
    row = rows[index]
    row['name'] = row['name'] + '!'
    row['score'] = row['score'] * 2 + 1
    if row['absent'] != nil
      raise('record missing-key mismatch')
    end
    name = row['name']
    score = row['score']
    old = totals[name]
    if old == nil
      old = 0
      unique = unique + 1
    end
    totals[name] = old + score
    score_sum = score_sum + score
    name_sum = name_sum + name.bytesize
  }
  reduced = 0
  bench_span(0, 8) { |index|
    name = labels[index] + ':' + labels[(index + 3) % 8] + '!'
    reduced = reduced + totals[name]
  }
  if reduced != score_sum || unique != 8 || rows.length != 32 || name_sum != 360
    raise('record reduction mismatch')
  end
  reduced + name_sum + unique
end

checksum = 0
completed = 0
bench_span(0, bench_iterations) { |iteration|
  checksum = (checksum * 131 + bench_records(iteration % 16) + iteration) % 1000003
  completed = completed + 1
}
if completed != bench_iterations
  raise('records repetition mismatch')
end
checksum
