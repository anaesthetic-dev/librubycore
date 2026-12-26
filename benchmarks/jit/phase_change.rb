i = 0
total = 0
while i < 250000
  if i < 95000
    total = total + i
  else
    total = total - i
  end
  i = i + 1
end
total
