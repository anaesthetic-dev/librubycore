class Packet
  private
  def to_ary()
    [:sum, 40, 2]
  end
end

value = 0
[Packet.new].each { |kind, *numbers| value = numbers[0] + numbers[1] if kind == :sum }
value
