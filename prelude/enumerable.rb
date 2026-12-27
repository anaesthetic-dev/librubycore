# Project-authored library orchestration; __core_*__ calls are compile-time
# intrinsics available only to the host prelude compiler.
module Enumerable
  def find(ifnone=nil)
    unless __core_block_given__()
      return __core_enumerator__()
    end
    if __core_builtin_array_each__(:each)
      each do |entry|
        return entry if yield(entry)
      end
    else
      found = false
      result = nil
      __core_send__(self, :each) do |*values|
        entry = __core_pack__(values)
        if __core_yield_packet__(values, entry)
          found = true
          result = entry
          return result
        end
      end
      if found
        return result
      end
    end
    unless __core_same__(ifnone, nil)
      return __core_send__(ifnone, :call)
    end
    nil
  end
  __core_alias__(:detect, :find)

  def grep(pattern)
    matches = []
    transform = __core_block_given__()
    each do |*values|
      entry = __core_pack__(values)
      if __core_send__(pattern, :===, entry)
        entry = __core_yield_packet__(values, entry) if transform
        __core_array_append__(matches, entry)
      end
    end
    matches
  end

  def grep_v(pattern)
    matches = []
    transform = __core_block_given__()
    each do |*values|
      entry = __core_pack__(values)
      unless __core_send__(pattern, :===, entry)
        entry = __core_yield_packet__(values, entry) if transform
        __core_array_append__(matches, entry)
      end
    end
    matches
  end

  def each_with_object(object)
    return __core_receiver_enumerator__() unless __core_block_given__()

    each do |*values|
      yield(__core_pack__(values), object)
    end
    object
  end

  def map
    return __core_receiver_enumerator__() unless __core_block_given__()

    result = []
    each do |*values|
      __core_array_append__(result, yield(*values))
    end
    result
  end
  __core_alias__(:collect, :map)
end
