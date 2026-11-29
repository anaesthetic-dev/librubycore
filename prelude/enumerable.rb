# Project-authored library orchestration; __core_*__ calls are compile-time
# intrinsics available only to the host prelude compiler.
module Enumerable
  def find(ifnone=nil)
    unless __core_block_given__()
      return __core_enumerator__()
    end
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
    unless __core_same__(ifnone, nil)
      return __core_send__(ifnone, :call)
    end
    nil
  end
  __core_alias__(:detect, :find)
end
