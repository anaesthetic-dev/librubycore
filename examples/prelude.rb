class Entries
  include(Enumerable)
  def each()
    yield(1, 2)
    yield(40, 2)
  end
end
pair = Entries.new.detect {|a, b| a+b==42}
pair[0]+pair[1]
