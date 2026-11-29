values = {}
values.default = 7
values.default_proc = proc { |hash, key| hash[key] = 40 }
base = values[:missing]
extra = values.fetch(:other) { 2 }

begin
  values.fetch(:absent)
rescue KeyError => error
  if error.key == :absent && error.receiver == values
    base + extra
  end
end
