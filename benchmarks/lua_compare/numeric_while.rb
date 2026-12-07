# Same numeric leaves as numeric.rb, without its recursive iterator.
bench_iterations = 25000

checksum = 0
iteration = 0
while iteration < bench_iterations
  value = iteration % 97 + 1
  total = 0
  step = 0
  while step < 16
    value = (value * 17 + step * 13 + 7) % 1009
    if value < 504
      total = total + value * 3 + step
    else
      total = total + value * 2 - step
    end
    step = step + 1
  end
  checksum = (checksum * 131 + total + value + iteration) % 1000003
  iteration = iteration + 1
end
checksum
