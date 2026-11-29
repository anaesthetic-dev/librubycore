# Redo repeats this body with the same n; next resumes at the condition.
n = 0
total = 0
while n < 6 do
  n = n + 1
  if n == 1
    redo
  end
  if n == 3
    next
  end
  total = total + n
end

until false
  break total + 25
end
