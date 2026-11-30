module Comparable
  def ==(other)
    return true if __core_same__(self, other)
    return false if __core_comparison_active__(other)
    __core_same__(__core_comparison_order__(self, other, true), 0)
  end

  def <(other)
    __core_same__(__core_comparison_order__(self, other, false), -1)
  end

  def <=(other)
    return false if __core_same__(__core_comparison_order__(self, other, false), 1)
    true
  end

  def >(other)
    __core_same__(__core_comparison_order__(self, other, false), 1)
  end

  def >=(other)
    return false if __core_same__(__core_comparison_order__(self, other, false), -1)
    true
  end

  def between?(minimum, maximum)
    return false if __core_same__(__core_comparison_order__(self, minimum, false), -1)
    return false if __core_same__(__core_comparison_order__(self, maximum, false), 1)
    true
  end

  def clamp(minimum, maximum=nil)
    if __core_same__(__core_argument_count__(), 1)
      range = minimum
      maximum = __core_range_part__(range, 1)
      if __core_range_part__(range, 2) && __core_same__(__core_same__(maximum, nil), false)
        raise ArgumentError, 'cannot clamp with an exclusive range'
      end
      minimum = __core_range_part__(range, 0)
    end

    unless __core_same__(minimum, nil) || __core_same__(maximum, nil)
      if __core_same__(__core_comparison_order__(minimum, maximum, false), 1)
        raise ArgumentError, 'minimum exceeds maximum'
      end
    end
    unless __core_same__(minimum, nil)
      order = __core_comparison_order__(self, minimum, false)
      return minimum if __core_same__(order, -1)
      return self if __core_same__(order, 0)
    end
    unless __core_same__(maximum, nil)
      return maximum if __core_same__(__core_comparison_order__(self, maximum, false), 1)
    end
    self
  end

  def __comparable_order__(left, right, allow_nil)
    result = __core_send__(left, :<=>, right)
    if __core_same__(result, nil)
      return nil if allow_nil
      raise ArgumentError, 'comparison failed'
    end
    sign = __core_integer_order__(result, 0)
    return sign unless __core_same__(sign, nil)
    return 1 if __core_send__(result, :>, 0)
    return -1 if __core_send__(result, :<, 0)
    0
  end
  __core_register_compare__(:__comparable_order__)
end

class Float
  include Comparable
end

class Integer
  include Comparable
end

class String
  include Comparable
end
