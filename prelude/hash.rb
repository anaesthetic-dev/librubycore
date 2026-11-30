class Hash
  def any?(pattern=nil)
    patterned = __core_same__(__core_argument_count__(), 1)
    unless patterned || __core_block_given__()
      return false if __core_same__(__core_hash_size__(self), 0)
      return true
    end

    __core_hash_pairs__(self) do |pair|
      if patterned
        return true if __core_send__(pattern, :===, pair)
      else
        return true if yield(pair)
      end
    end
    false
  end
end
