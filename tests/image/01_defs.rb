local_to_first = 99
def image_sum(value, extra: 2, required:)
  i = 0
  while i < required
    value += 1
    i += 1
  end
  begin
    raise 'image rescue' if extra == 2
    0
  rescue RuntimeError => e
    return value + extra if e.message == 'image rescue'
    0
  ensure
    nil
  end
end
