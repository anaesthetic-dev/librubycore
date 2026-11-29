# A later operand changes the source, after the first splat took its snapshot.
def readings(values)
  for tail in [22]
    break *values, (values[0] = 99; tail)
  end
end

pair = readings([20])
pair[0] + pair[1]
