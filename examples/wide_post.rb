class ReadingSeries
  private
  def to_ary()
    [7, 8, 9, 10, 8]
  end
end

sum = proc { |first, second, *samples, low, high| first + second + samples[0] + low + high }
sum.call(ReadingSeries.new)
