defaults = []
passes = []
answer = lambda do |x = (defaults << :once; 40); saved|
  if saved == nil
    saved = proc { x }
    x = x + 2
    redo
  end
  saved.call
ensure
  passes << x
end
value = answer.call
if defaults == [:once] && passes == [42, 42]
  value
end
