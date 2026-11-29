attempts = 0
finished = 0
value = begin
  attempts = attempts + 1
  if attempts < 2
    raise(RuntimeError, 'try again')
  end
  40
rescue RuntimeError => error
  retry
else
  41
ensure
  finished = finished + 1
end
value + finished
