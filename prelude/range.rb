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
    unless __core_block_given__()
      return __core_range_enumerator__()
    end

    current = __core_range_part__(self, 0)
    last = __core_range_part__(self, 1)
    exclusive = __core_range_part__(self, 2)
    endless = __core_same__(last, nil)
    integer = __core_same__(__core_integer_order__(current, current), 0)
    if integer && (endless || __core_same__(__core_integer_order__(last, last), 0))
      while true
        unless endless
          order = __core_integer_order__(current, last)
          break if __core_same__(order, 1)
          if __core_same__(order, 0)
            yield(current) unless exclusive
            break
          end
        end
        yield(current)
        current = __core_integer_add__(current, 1)
      end
    else
      raise TypeError, 'range start cannot be iterated' unless current.respond_to?(:succ)
      while true
        unless endless
          order = __core_send__(current, :<=>, last)
          break if __core_same__(order, nil)
          sign = __core_integer_order__(order, 0)
          if __core_same__(sign, nil)
            break if __core_send__(order, :>, 0)
            sign = 0 unless __core_send__(order, :<, 0)
          end
          break if __core_same__(sign, 1)
          if __core_same__(sign, 0)
            yield(current) unless exclusive
            break
          end
        end
        yield(current)
        current = __core_send__(current, :succ)
      end
    end
    self
  end

  def to_a
    if __core_same__(__core_range_part__(self, 1), nil)
      raise RangeError, 'cannot convert endless range to an array'
    end

    result = []
    each do |*values|
      __core_array_append__(result, __core_pack__(values))
    end
    result
  end

  def size
    count = __core_range_count__(self)
    return count unless __core_same__(count, nil)

    first = __core_range_part__(self, 0)
    unless __core_same__(__core_integer_order__(first, 0), nil)
      last = __core_range_part__(self, 1)
      direction = __core_comparison_order__(1, 0, false)
      if __core_same__(direction, -1)
        return 0 if __core_send__(first, :<, last)
      else
        return 0 if __core_send__(first, :>, last)
      end
      return 1.0 / 0.0 if __core_same__(direction, 0)
      count = __core_send__(last, :-, first)
      if __core_range_part__(self, 2)
        endpoint = __core_send__(first, :+, count)
        return count if __core_send__(endpoint, :>, last)
        return count if __core_same__(__core_integer_order__(endpoint, last), 0)
      end
      return __core_send__(count, :+, 1)
    end
    return nil if String === first || Symbol === first || first.respond_to?(:succ)
    raise TypeError, 'range start cannot be iterated'
  end
  __core_register_range_size__(:size)
end
