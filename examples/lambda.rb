completed = 0
worker = lambda do |base=40, *rest, last, &block|
  begin
    return block.call(base + rest[0] + last)
  ensure
    completed = completed + 1
  end
end

identity = ->(value) { break value }
result = worker.call(*[40, 2, 0], &identity)
if completed == 1 && worker.lambda? && identity.arity == 1
  result
else
  0
end
