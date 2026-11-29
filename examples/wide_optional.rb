class InvoiceLine
  private
  def to_ary()
    [6, 7]
  end
end

total = proc { |units, price, amount = units * price| amount }
total.call(InvoiceLine.new)
