n = 1
increment = proc { n = n + 1 }
context = binding
context.eval("n = 40")
increment.call
