class Range
  include Enumerable

  def cover?(value)
    left = self.begin
    right = self.end
    unless __core_same__(left, nil)
      order = left <=> value
      return false if __core_same__(order, nil)
      return false if order > 0
    end
    return true if __core_same__(right, nil)
    order = value <=> right
    return false if __core_same__(order, nil)
    return order < 0 if exclude_end?
    order <= 0
  end
  __core_alias__(:===, :cover?)

  def ==(other)
    Range === other && self.begin == other.begin && self.end == other.end && exclude_end? == other.exclude_end?
  end

  def each
    return __core_enumerator__() unless __core_block_given__()
    current = self.begin
    unless Integer === current
      raise TypeError, 'integer range start required'
    end
    while cover?(current)
      yield current
      current += 1
    end
    self
  end
end
