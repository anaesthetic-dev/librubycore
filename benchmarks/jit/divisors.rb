def sum_remainders(divisor)
  i = 0
  total = 0
  while i < 50000
    total = total + i % divisor
    i = i + 1
  end
  total
end

checksum = sum_remainders(97) + sum_remainders(101)
checksum = checksum + sum_remainders(103) + sum_remainders(107)
checksum + sum_remainders(109)
