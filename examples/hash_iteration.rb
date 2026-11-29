values = {:first => 1, :last => 2}
total = 0

values.each { |key, value|
  total = total + value
  if key == :first
    values[:last] = 41
  end
}

iterator = values.each_key
iterator.next
iterator.next

begin
  iterator.next
rescue StopIteration
  total
end
