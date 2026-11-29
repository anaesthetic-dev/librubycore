class Scorecard
  private
  def to_ary()
    [10, 12, 20]
  end
end

score = proc { |*earlier, final| earlier[0] + earlier[1] + final }
score.call(Scorecard.new)
