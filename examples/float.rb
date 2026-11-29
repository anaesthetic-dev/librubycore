class Step
  def coerce(value)
    [value, 2.5]
  end
end

total = 1.5 + Step.new
total * 10.0 + 2.0
