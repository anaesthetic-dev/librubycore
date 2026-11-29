left = {:first => [1, 2], :last => 42}
right = {:last => 42, :first => [1, 2]}
lookup = {left => 42}

cycle = {}
cycle[:self] = cycle
other = {}
other[:self] = other

if left.eql?(right) && cycle.eql?(other) && cycle.hash == other.hash
  lookup[right]
end
