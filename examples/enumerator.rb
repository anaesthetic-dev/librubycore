class FeedSteps
  def each
    first = yield(1)
    second = yield(2)
    first + second
  end
end

steps = FeedSteps.new.to_enum
steps.peek
steps.next
steps.feed(40)
steps.next
steps.feed(2)

begin
  steps.next
rescue StopIteration => done
  done.result
end
