total = 0
labels = []
[1, 2, 3].each { |item|
  if item >= 2
    total = total + item
    labels << ('value' + '!')
  else
    labels.push('skip')
  end
}
total + labels[-1].bytesize
