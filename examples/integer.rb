large = 18446744073709551615
square = large * large
parts = (square + 42).divmod(large)

if parts[0] == large && (-11 % 4) == 1 && (-11).remainder(4) == -3
  parts[1]
else
  0
end
