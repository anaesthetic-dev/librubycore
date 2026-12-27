# Recursive mixed-type JSON-like tree transform and string serializer.
class RawToken
  def initialize(text)
    @text = text
  end

  def to_json_fragment
    '"<' + @text + '>"'
  end
end

def build_doc(seed)
  if seed % 3 == 0
    note = nil
  else
    note = 'item-' + seed.to_s
  end
  child = {'label' => 'sub:' + (seed % 11).to_s, 'vals' => [seed, seed + 1, seed + 2.5, true]}
  nested = {'x' => seed * 3 + 1, 'y' => seed * 5 - 2, 'child' => child}
  tags = ['a', 'b' + (seed % 5).to_s, seed % 13, nil, false]
  doc = {'id' => seed, 'active' => (seed % 2 == 0), 'ratio' => (seed % 9) + 0.5, 'note' => note}
  doc['token'] = RawToken.new('tok' + (seed % 7).to_s)
  doc['tags'] = tags
  doc['nested'] = nested
  doc
end

def transform_node(node, depth: 0, scale: 2)
  case node
  when Hash
    out = {}
    node.each { |k, v|
      out[k] = transform_node(v, depth: depth + 1, scale: scale)
    }
    out
  when Array
    node.map { |elem| transform_node(elem, depth: depth + 1, scale: scale) }
  when Integer
    node * scale + depth
  when Float
    node + depth
  when String
    node + ':' + depth.to_s
  when RawToken
    node
  else
    node
  end
end

def serialize_node(node)
  case node
  when Hash
    out = '{'
    first = true
    node.each { |k, v|
      if first
        first = false
      else
        out = out + ','
      end
      out = out + '"' + k + '":' + serialize_node(v)
    }
    out + '}'
  when Array
    out = '['
    first = true
    node.each { |elem|
      if first
        first = false
      else
        out = out + ','
      end
      out = out + serialize_node(elem)
    }
    out + ']'
  when String
    '"' + node + '"'
  when Integer
    node.to_s
  when Float
    node.to_i.to_s
  when RawToken
    node.to_json_fragment
  else
    if node == nil
      'null'
    else
      if node
        'true'
      else
        'false'
      end
    end
  end
end

# timed
checksum = 0
i = 0
while i < 120
  doc = build_doc(i)
  t = transform_node(doc, depth: 0, scale: 2 + (i % 3))
  json = serialize_node(t)
  checksum = (checksum * 131 + json.bytesize + t['id'] + t['nested']['x']) % 1000003
  i = i + 1
end
checksum
