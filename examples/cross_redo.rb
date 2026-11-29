visits = []
defaults = []
result = ->(x = (defaults << :once; 40)) do
  visits << x
  take = ->(n = (begin; redo if x == 40; 1; end)) { n }
  x + take.call
ensure
  x = x + 1
end.call

if visits == [40, 41] && defaults == [:once]
  result
end
