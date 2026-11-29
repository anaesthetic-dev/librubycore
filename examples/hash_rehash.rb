first = [1]
last = [1, 2]
values = {first => 1, last => 42}
first << 2
values.rehash

identities = {}.compare_by_identity
identities[first] = 40
identities[last] = 2
identities.rehash

if values.size == 1 && identities.size == 2
  identities[first] + identities[last]
end
