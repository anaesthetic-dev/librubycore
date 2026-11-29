# The closure reads the first positional slot. Eval through the Binding reads
# the second, even after this invocation has returned.
capture = proc do |_part, _part|
  [proc { _part }, binding]
end
pair = capture.call(40, 0)
pair[1].eval('_part = 2')
pair[0].call + pair[1].eval('_part')
