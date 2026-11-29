class KeywordBase
  def sum(a:, **rest)
    a + rest[:b]
  end
end

class KeywordChild < KeywordBase
  def sum(a: 40, **rest)
    super
  end
end

def forward(...)
  KeywordChild.new.sum(...)
end

fiber = Fiber.new { |**values| forward(**values) }
fiber.resume(b: 2)
