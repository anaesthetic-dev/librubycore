# Optional, manually invoked reference observations; not part of build/test.
raise 'Ruby 3.4.1 required' unless RUBY_VERSION == '3.4.1'
puts RUBY_DESCRIPTION

def check(name)
  raise "observation failed: #{name}" unless yield
  puts "#{name}: passed"
end

check('pair packet and destructuring') do
  h = {:a => 1, :b => 2}
  a = []
  h.each {|k, v| a << [k, v]}
  a == [[:a, 1], [:b, 2]] && h.each.next_values == [[:a, 1]]
end
check('deletion and future value replacement') do
  h = {:a => 1, :b => 2, :c => 3}
  seen = []
  h.each do |k, v|
    seen << [k, v]
    h.delete(k)
    h[:c] = 42 if k == :a
  end
  seen == [[:a, 1], [:b, 2], [:c, 42]] && h.empty?
end
check('new-key rejection and unwind release') do
  h = {:a => 1}
  caught = false
  begin
    h.each {h[:b] = 2}
  rescue RuntimeError => error
    caught = error.message == "can't add a new key into hash during iteration"
  end
  h[:b] = 42
  caught && h[:b] == 42
end
check('delete/reinsert rejection') do
  h = {:a => 1}
  caught = false
  h.each do
    h.delete(:a)
    begin
      h[:a] = 2
    rescue RuntimeError
      caught = true
    end
  end
  h[:a] = 42
  caught && h[:a] == 42
end
check('clear stops iteration and keeps guard until exit') do
  h = {:a => 1, :b => 2}
  seen = []
  caught = false
  h.each do |k, v|
    seen << k
    h.clear
    begin
      h[:c] = 3
    rescue RuntimeError
      caught = true
    end
  end
  h[:c] = 42
  caught && seen == [:a] && h[:c] == 42
end
check('nested break preserves outer guard') do
  h = {:a => 1}
  caught = false
  h.each do
    h.each {break}
    begin
      h[:b] = 2
    rescue RuntimeError
      caught = true
    end
  end
  h[:b] = 42
  caught && h[:b] == 42
end
check('external completion releases guard and returns Hash') do
  h = {:a => 1}
  e = h.each
  e.next
  caught = false
  begin
    h[:b] = 2
  rescue RuntimeError
    caught = true
  end
  result = nil
  begin
    e.next
  rescue StopIteration => done
    result = done.result
  end
  h[:b] = 42
  caught && result.equal?(h) && h[:b] == 42
end
check('rewind abandonment retains guard after collection') do
  h = {:a => 1}
  e = h.each
  e.next
  e.rewind
  3.times {GC.start}
  begin
    h[:b] = 2
    false
  rescue RuntimeError
    e.next == [:a, 1]
  end
end
check('live Enumerator size and key/value packets') do
  h = {:a => 1}
  keys = h.each_key
  values = h.each_value
  h[:b] = 2
  keys.size == 2 && values.size == 2 && keys.next_values == [:a] && values.next_values == [1]
end
check('internal and external positions are independent') do
  h = {:a => 1, :b => 2}
  e = h.each
  e.next
  a = []
  e.each {|k, v| a << k}
  a == [:a, :b] && e.next == [:b, 2]
end
check('earlier numeric div/divmod boundary') do
  1.0.div(0.1) == 10 && 1.0.divmod(0.1) == [9, 0.09999999999999995]
end
