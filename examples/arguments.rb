class ArgumentBase
  def value(first=40, *rest, last, &block)
    block.call(first + rest[0] + last)
  end
end

class ArgumentChild < ArgumentBase
  def value(first=40, *rest, last, &block)
    super
  end
end

values = [40, 2, 0]
identity = proc {|value| value}
ArgumentChild.new.value(*values, &identity)
