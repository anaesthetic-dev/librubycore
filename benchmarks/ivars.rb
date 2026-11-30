class IvarRecord
  def initialize(first, second)
    @first = first
    @second = second
    @tag = 1
    @flags = 2
  end

  def value
    @first + @second + @tag + @flags
  end
end

records = []
i = 0
while i < 30000
  records << IvarRecord.new(i, i % 17)
  i = i + 1
end

total = 0
i = 0
while i < records.length
  total = total + records[i].value
  i = i + 1
end
total
