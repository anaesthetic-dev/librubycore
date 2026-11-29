def first_pair(values)
  for n in values
    if n > 0
      break n, n + 2
    end
  end
end

pair = first_pair([0, 20])
pair[0] + pair[1]
