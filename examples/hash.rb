counts = Hash.new(0)
[:red, :blue, :red].each { |key|
  counts[key] = counts[key] + 1
}
bonus = {:extra => 39}
counts[:red] + counts[:blue] + bonus[:extra]
