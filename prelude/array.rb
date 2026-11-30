class Array
  def map
    return __core_array_enumerator__() unless __core_block_given__()

    result = []
    index = 0
    while __core_same__(__core_integer_order__(index, __core_array_part__(self, nil)), -1)
      value = __core_array_part__(self, index)
      __core_array_append__(result, yield(value))
      index = __core_integer_add__(index, 1)
    end
    result
  end
  __core_alias__(:collect, :map)
end
