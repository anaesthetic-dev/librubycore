# Mixed-lifetime GC stress: persistent old graph, medium-lived rolling ring,
# old->young mutations, subtree replacement, and massive ephemeral object churn.
class OldNode
  def initialize(id, left, right)
    @id = id
    @left = left
    @right = right
    @attached = nil
    @meta = nil
  end

  def attach(obj, meta)
    @attached = obj
    @meta = meta
  end

  def weight
    w = @id
    if @attached != nil
      w = w + @attached.score
    end
    if @meta != nil
      v = @meta['v']
      if v != nil
        w = w + v
      end
    end
    w
  end
end

class Envelope
  def initialize(seq, label, payload)
    @seq = seq
    @label = label
    @payload = payload
  end

  def score
    @seq + @label.bytesize + @payload['n']
  end
end

class Ephemeral
  def initialize(a, b, tag)
    @a = a
    @b = b
    @tag = tag
  end

  def fold
    @a * 3 + @b + @tag.bytesize
  end
end

def build_old_tree(depth, seed)
  if depth == 0
    OldNode.new(seed, nil, nil)
  else
    l = build_old_tree(depth - 1, seed * 2 + 1)
    r = build_old_tree(depth - 1, seed * 2 + 2)
    OldNode.new(seed, l, r)
  end
end

OLD_POOL = []
k = 0
while k < 128
  OLD_POOL.push(build_old_tree(4, k))
  k = k + 1
end
OLD_CACHE = {}
k = 0
while k < 64
  OLD_CACHE['slot:' + k.to_s] = OLD_POOL[k]
  k = k + 1
end
RING = []
k = 0
while k < 256
  RING.push(Envelope.new(k, 'init', {'n' => k}))
  k = k + 1
end

# timed
k = 0
while k < 128
  OLD_POOL[k].attach(nil, nil)
  k = k + 1
end
k = 0
while k < 64
  OLD_CACHE['slot:' + k.to_s] = OLD_POOL[k]
  k = k + 1
end
k = 0
while k < 256
  RING[k] = Envelope.new(k, 'init', {'n' => k})
  k = k + 1
end
checksum = 0
i = 0
while i < 6000
  j = 0
  ephemeral_sum = 0
  while j < 4
    tag = 'e' + ((i + j) % 19).to_s + ':' + j.to_s
    tmp = Ephemeral.new(i % 97, j * 5, tag)
    h = {'k' => tag, 'v' => tmp.fold}
    arr = [h['v'], tag.bytesize, i % 13]
    ephemeral_sum = ephemeral_sum + arr[0] + arr[1] + arr[2]
    j = j + 1
  end

  env_label = 'm:' + (i % 31).to_s
  env = Envelope.new(i % 251, env_label, {'n' => ephemeral_sum % 997})
  RING[i % 256] = env

  node = OLD_POOL[i % 128]
  if i % 4 == 0
    node.attach(env, {'v' => i % 41, 'tag' => env_label})
  end

  if i % 120 == 0
    idx = (i / 120) % 128
    fresh = build_old_tree(3, idx)
    OLD_POOL[idx] = fresh
    OLD_CACHE['slot:' + (idx % 64).to_s] = fresh
  end

  slot_node = OLD_CACHE['slot:' + (i % 64).to_s]
  checksum = (checksum * 131 + ephemeral_sum + RING[(i + 127) % 256].score + slot_node.weight) % 1000003
  i = i + 1
end
checksum
