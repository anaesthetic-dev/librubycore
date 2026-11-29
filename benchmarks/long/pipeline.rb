# Ruby producer/consumer pipeline: raw yields, keywords, feed, prelude and ensures.
bench_iterations = 8623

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

class BenchStream
  def each(limit: 32, offset: 0, **rest)
    fed = 0
    bench_span(0, limit) { |index|
      value = yield(index, value: index + offset, bias: rest[:bias])
      fed = fed + value
    }
    fed
  end
end

def bench_transform(index, value:, bias: 2)
  value + 0.5 + index + bias + 0.5
end

def bench_forward(...)
  bench_transform(...)
end

def bench_pipeline(offset)
  iterator = BenchStream.new.to_enum(:each, limit: 32, offset: offset, bias: 2)
  ensures = 0
  consumer = Fiber.new { |bonus: 1, **rest|
    begin
      bench_span(0, 32) { |index|
        peeked = iterator.peek
        packet = iterator.next
        if packet != peeked || packet[0] != index
          raise('pipeline packet mismatch')
        end
        transformed = bench_forward(packet[0], **packet[1])
        values = [index, transformed, offset]
        picked = values.find { |value| value > index }.to_i
        fallback = values.detect(->() { bonus + 8 }) { |value| value < 0 }
        iterator.feed(picked)
        Fiber.yield(picked + fallback)
      }
      terminal = nil
      begin
        iterator.next
      rescue StopIteration => stopped
        terminal = stopped.result
      end
      terminal
    ensure
      ensures = ensures + 1
    end
  }
  total = 0
  bench_span(0, 32) { |index|
    if index == 0
      value = consumer.resume(bonus: 1)
    else
      value = consumer.resume
    end
    total = total + value
    if ensures != 0
      raise('pipeline premature ensure')
    end
  }
  terminal = consumer.resume
  if terminal != 1088 + 32 * offset || total != terminal + 288 || ensures != 1 || consumer.alive?
    raise('pipeline completion mismatch')
  end
  total + terminal + ensures
end

checksum = 0
completed = 0
bench_span(0, bench_iterations) { |iteration|
  offset = iteration % 8
  result = bench_pipeline(offset)
  if result != 2465 + 64 * offset
    raise('pipeline result mismatch')
  end
  checksum = (checksum * 131 + result + iteration) % 1000003
  completed = completed + 1
}
if completed != bench_iterations
  raise('pipeline repetition mismatch')
end
checksum
