class LineItem
  private
  def to_ary()
    [6]
  end
end

total = proc { |units, price = 7, amount = units * price| amount }
total.call(LineItem.new)
