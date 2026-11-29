class Pair
  private
  def to_ary()
    [39, 2]
  end
end

sum = proc do |left, right,; seen|
  if seen == nil
    seen = true
    left = left + 1
    redo
  end
  left + right
end
sum.call(Pair.new)
