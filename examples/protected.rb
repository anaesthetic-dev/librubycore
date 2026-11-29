class Caller
  def invoke(other)
    other.secret
  end
end

class Counter < Caller
  protected
  def secret()
    42
  end
end

counter = Counter.new
counter.invoke(counter)
