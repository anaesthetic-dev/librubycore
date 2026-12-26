i = 0
total = 0
while i < 250000
  raise "unreachable" if i == 500000
  if i == 210001
    total = total + 5
  else
    total = total + i
  end
  i = i + 1
end
total
