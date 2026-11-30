class Integer
  def succ
    __core_integer_add__(self, 1)
  end
  __core_alias__(:next, :succ)

  def times
    unless __core_block_given__()
      limit = self
      limit = 0 if __core_same__(__core_integer_order__(limit, 0), -1)
      return __core_fixed_enumerator__(limit)
    end

    index = 0
    while index < self
      yield(index)
      index = __core_integer_add__(index, 1)
    end
    self
  end
end
