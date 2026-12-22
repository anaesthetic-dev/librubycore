# Scalar operations and small updates that use ordinary method dispatch.
bounds = 2...17
label = 'item'
count = 30000
checksum = 0
row = [0]
weights = { :item => 3 }
i = 0
while i < count
  index = i & 255
  scaled = (index.to_f * 1.5 - 10.0).abs
  row[0] = scaled.to_i
  row.push(index, bounds.begin, bounds.end)
  last = row.pop
  first = row.pop
  extra = row.pop
  if weights.key?(:item) && label == 'item' && bounds.exclude_end? && row.empty? == false
    checksum = checksum + row[0] + (last - first) * weights.size + extra
  end
  i = i + 1
end
checksum
