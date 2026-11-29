# Optional manual qualification; the build and routine tests remain C-only.
raise 'Ruby 3.4.1 required' unless RUBY_VERSION == '3.4.1'
puts RUBY_DESCRIPTION
$VERBOSE = nil # The result/dispatch checks do not qualify warning output.

def check(name)
  raise "observation failed: #{name}" unless yield
  puts "#{name}: passed"
end

check('default assignment clears the default Proc') do
  h = Hash.new {7}
  result = (h.default = 42)
  result == 42 && h.default == 42 && h.default_proc.nil? && h[:missing] == 42 && h.empty?
end
check('default Proc assignment clears the default value') do
  h = Hash.new(7)
  callback = proc {|hash, key| hash[key] = 42}
  result = (h.default_proc = callback)
  result.equal?(callback) && h.default.nil? && h.default_proc.equal?(callback) && h[:missing] == 42
end
check('nil default Proc resets both defaults') do
  h = Hash.new(7)
  h.default_proc = nil
  h.default.nil? && h.default_proc.nil? && h[:missing].nil?
end
check('converted setter return differs from assignment result') do
  h = Hash.new(7)
  callback = proc {|hash, key| 42}
  converter = Object.new
  converter.define_singleton_method(:to_proc) {callback}
  direct = h.public_send(:default_proc=, converter)
  assigned = (h.default_proc = converter)
  direct.equal?(callback) && assigned.equal?(converter) && h[:missing] == 42
end
check('conversion publishes after callback mutation') do
  h = Hash.new(7)
  converter = Object.new
  converter.define_singleton_method(:to_proc) {h.default = 9; proc {|hash, key| 42}}
  h.default_proc = converter
  h.default.nil? && h[:missing] == 42
end
check('invalid conversion preserves prior default') do
  h = Hash.new(7)
  converter = Object.new
  def converter.to_proc; nil; end
  begin
    h.default_proc = converter
    false
  rescue TypeError
    h.default == 7 && h.default_proc.nil?
  end
end
check('raising conversion preserves its own mutations') do
  h = Hash.new(7)
  converter = Object.new
  converter.define_singleton_method(:to_proc) {h.default = 19; raise 'conversion'}
  begin
    h.default_proc = converter
    false
  rescue RuntimeError => error
    error.message == 'conversion' && h.default == 19
  end
end
check('defaults can change during iteration') do
  h = {:a => 1}
  h.each {h.default = 7; h.default_proc = proc {|hash, key| 42}}
  h[:a] == 1 && h[:missing] == 42
end
check('fetch distinguishes nil false and missing') do
  h = {:a => nil, :b => false, :c => 42}
  h.fetch(:a, 7).nil? && h.fetch(:b) {raise 'block'} == false && h.fetch(:c) {raise 'block'} == 42
end
check('fetch bypasses defaults and selects block over fallback') do
  h = Hash.new {raise 'default called'}
  h.fetch(:missing, 42) == 42 && h.fetch(:missing, 7) {|key| [key, 42]} == [:missing, 42] && h.empty?
end
check('fetch block destructuring and nonlocal control') do
  {}.fetch([40, 2]) {|a, b| a + b} == 42 && {}.fetch(:missing) {break 42} == 42 && {}.fetch(:missing) {next 42} == 42
end
check('fetch empty table skips key hashing') do
  key = Object.new
  def key.hash; raise 'hash called'; end
  {}.fetch(key, 42) == 42
end
check('fetch preserves identity-key semantics') do
  a, b = 'key', 'key'
  h = {}.compare_by_identity
  h[a] = 42
  h.fetch(a) == 42 && h.fetch(b, 7) == 7
end
check('KeyError retains receiver key cause and copied metadata') do
  h, key = {}, [1, 2]
  begin
    raise 'cause'
  rescue RuntimeError => original
    begin
      h.fetch(key)
      false
    rescue KeyError => error
      copy = error.exception('changed')
      error.is_a?(IndexError) && error.receiver.equal?(h) && error.key.equal?(key) &&
        error.cause.equal?(original) && copy.receiver.equal?(h) && copy.key.equal?(key)
    end
  end
end
check('unset KeyError metadata raises ArgumentError') do
  errors = []
  [:key, :receiver].each do |field|
    begin
      KeyError.new.public_send(field)
    rescue ArgumentError => error
      errors << error.message
    end
  end
  errors == ['no key is available', 'no receiver is available']
end
check('fetch bypasses index and exception initializer overrides') do
  h = {}
  def h.[](key); raise 'index called'; end
  h[:x] = 42
  found = h.fetch(:x) == 42
  class KeyError
    alias reference_initialize initialize
    def initialize(*args); raise 'initializer called'; end
  end
  begin
    h.fetch(:missing)
    false
  rescue KeyError => error
    found && error.key == :missing
  ensure
    class KeyError
      alias initialize reference_initialize
      remove_method :reference_initialize
    end
  end
end
check('attribute assignment preserves RHS and evaluation order') do
  trace = []
  obj = Object.new
  obj.define_singleton_method(:value=) {|value| trace << :setter; 99}
  receiver = proc {trace << :receiver; obj}
  rhs = proc {trace << :rhs; 42}
  result = (receiver.call.value = rhs.call)
  result == 42 && trace == [:receiver, :rhs, :setter]
end
check('default conversion Binding survives suspension') do
  h = Hash.new(7)
  converter = Object.new
  converter.define_singleton_method(:to_proc) do
    local = 7
    Fiber.yield(binding)
    proc {|hash, key| local}
  end
  f = Fiber.new {h.default_proc = converter}
  parked = f.resume
  old_default = h.default == 7
  h.default = 99
  parked.local_variable_set(:local, 42)
  GC.start
  assigned = f.resume
  old_default && assigned.equal?(converter) && h.default.nil? && h[:missing] == 42
end
check('fetch block Binding survives suspension') do
  n = 0
  h = {}
  f = Fiber.new {h.fetch([40, 2]) {|a, b| Fiber.yield(binding); n = n + a + b}}
  parked = f.resume
  parked.local_variable_set(:a, 1)
  parked.local_variable_set(:b, 1)
  n = 40
  h.default = 99
  GC.start
  f.resume == 42 && n == 42
end
