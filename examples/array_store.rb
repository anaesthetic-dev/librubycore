class LastSlot
  def to_int()
    -1
  end
end

slots = [40]
slots[3] = 0
slots[LastSlot.new] = 2
if slots[1] == nil && slots[2] == nil
  slots[0] + slots[-1]
end
