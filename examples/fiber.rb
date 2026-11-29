n = 0
worker = Fiber.new {
  begin
    [1, 2].each { |step|
      n = n + step
      Fiber.yield(n)
    }
  ensure
    n = n + 10
  end
  n
}

worker.resume
worker.resume
worker.resume
