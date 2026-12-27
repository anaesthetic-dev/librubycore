# Cooperative Fiber + Enumerator + dynamic send/lambda event processor with ensure.
class EventSource
  def stream(count: 24, seed: 0)
    i = 0
    fed = 0
    while i < count
      kind = (i + seed) % 4
      if kind == 3
        extra = nil
      else
        extra = i + 0.5
      end
      payload = {:seq => i, :kind => kind, :key => 'k' + ((i + seed) % 6).to_s, :val => (i * 7 + seed) % 53, :extra => extra}
      ack = yield(payload)
      fed = fed + ack
      i = i + 1
    end
    fed
  end
end

class EventRouter
  def initialize
    h0 = ->(ev, state, scale:) {
      k = ev[:key]
      prev = state[k]
      if prev == nil
        prev = 0
      end
      state[k] = prev + ev[:val] * scale
    }
    h1 = ->(ev, state, scale:) {
      k = ev[:key]
      prev = state[k]
      if prev == nil
        prev = 1
      end
      state[k] = prev + ev[:seq] + scale
    }
    h2 = ->(ev, state, scale:) {
      k = ev[:key]
      extra = ev[:extra]
      if extra == nil
        extra = 0
      else
        extra = extra.to_i
      end
      prev = state[k]
      if prev == nil
        prev = 0
      end
      state[k] = prev + extra + ev[:val]
    }
    @handlers = {0 => h0, 1 => h1, 2 => h2}
  end

  def handle_fallback(ev, state, scale:)
    k = ev[:key]
    prev = state[k]
    if prev == nil
      prev = 0
    end
    state[k] = prev + scale * 3 + ev[:seq]
  end

  def dispatch(ev, state, scale: 2)
    h = @handlers[ev[:kind]]
    if h != nil
      h.call(ev, state, scale: scale)
    else
      public_send(:handle_fallback, ev, state, scale: scale)
    end
  end
end

ROUTER = EventRouter.new

def run_stream(seed)
  enum = EventSource.new.to_enum(:stream, count: 24, seed: seed)
  state = {}
  cleaned = 0
  worker = Fiber.new { |scale: 2|
    begin
      while true
        begin
          peeked = enum.peek
          ev = enum.next
          if peeked[:seq] != ev[:seq]
            raise('peek mismatch')
          end
          updated = ROUTER.dispatch(ev, state, scale: scale)
          enum.feed(updated % 17)
          Fiber.yield(updated)
        rescue StopIteration => stop
          break stop.result
        end
      end
    ensure
      cleaned = cleaned + 1
    end
  }
  total = 0
  i = 0
  while i < 24
    if i == 0
      val = worker.resume(scale: 2 + (seed % 3))
    else
      val = worker.resume
    end
    total = total + val
    i = i + 1
  end
  final_fed = worker.resume
  if cleaned != 1 || worker.alive?
    raise('fiber lifecycle mismatch')
  end
  state.each_value { |v| total = total + v }
  total + final_fed
end

# timed
checksum = 0
i = 0
while i < 160
  checksum = (checksum * 131 + run_stream(i)) % 1000003
  i = i + 1
end
checksum
