class Dimensions
  private
  def to_ary()
    [7]
  end
end

area = proc { |width=1, height=6| width*height }
area.call(Dimensions.new)
