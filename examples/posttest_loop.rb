digits = [4, 2]
i = 0
number = 0
begin
  number = number * 10 + digits[i]
  i = i + 1
end until i == digits.length
number
