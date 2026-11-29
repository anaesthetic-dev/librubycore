class Reading
  private
  def to_ary()
    [:temperature, :celsius, 40, 2]
  end
end

sum = 0
[Reading.new].each do |kind, unit, *values|
  sum = values[0] + values[1] if kind == :temperature && unit == :celsius
end
sum
