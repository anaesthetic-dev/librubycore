module Adjustment
  def value(amount)
    super + 2
  end
end

class BaseValue
  def value(amount)
    amount
  end
end

class FinalValue < BaseValue
  prepend(Adjustment)
end

object = FinalValue.new
def object.answer()
  value(40)
end
object.answer
