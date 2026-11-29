class Reading
  private
  def to_ary()
    [40]
  end
end

adjust = proc { |head, value = head + 2| value }
adjust.call(Reading.new)
