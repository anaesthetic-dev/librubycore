class Point
  private
  def to_ary()
    [40, 2]
  end
end

total = 0
[Point.new].each { |x, y| total = x + y }
total
