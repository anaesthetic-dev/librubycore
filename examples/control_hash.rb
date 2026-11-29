class Totals
  def each()
    yield(40)
  end
end
h = {bonus: 2}
v = for x in Totals.new
  next *[x], **h, total: x + h[:bonus]
end
v[1][:total]
