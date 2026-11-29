class TripReading
  private
  def to_ary()
    [12, 14, 16]
  end
end

total = proc { |first, *stops, last| first + stops[0] + last }
total.call(TripReading.new)
