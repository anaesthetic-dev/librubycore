class Invoice
  private
  def to_ary()
    [2, 7, 3]
  end
end

total = proc { |units, price, packs=1, charge=units*price*packs, credit=0| charge-credit }
total.call(Invoice.new)
