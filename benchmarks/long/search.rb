# Standalone Ruby work: eight queens, bounded repetition and solution signatures.
# The C oracle enumerates permutations, independently of this row-wise search.
bench_iterations = 71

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

def bench_queens(row, columns, signatures)
  if row == 8
    signature = 0
    position = 1
    columns.each { |column|
      signature = signature + position * (column + 1)
      position = position + 1
    }
    signatures.push(signature)
    1
  else
    solutions = 0
    bench_span(0, 8) { |column|
      safe = true
      earlier = 0
      columns.each { |old|
        distance = row - earlier
        if old == column || old + distance == column || old - distance == column
          safe = false
        end
        earlier = earlier + 1
      }
      if safe
        columns.push(column)
        solutions = solutions + bench_queens(row + 1, columns, signatures)
        columns.pop
      end
    }
    solutions
  end
end

checksum = 0
completed = 0
bench_span(0, bench_iterations) { |iteration|
  columns = []
  signatures = []
  solutions = bench_queens(0, columns, signatures)
  signature = 0
  signatures.each { |value| signature = signature + value }
  if solutions != 92 || signature != 14904 || columns.length != 0 || signatures.length != 92
    raise('search result mismatch')
  end
  checksum = (checksum * 131 + solutions + signature + iteration) % 1000003
  completed = completed + 1
}
if completed != bench_iterations
  raise('search repetition mismatch')
end
checksum
