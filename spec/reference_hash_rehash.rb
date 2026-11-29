# Optional manual observations; the build and routine tests remain C-only.
raise 'Ruby 3.4.1 required' unless RUBY_VERSION == '3.4.1'
puts RUBY_DESCRIPTION

def check(name)
  raise "observation failed: #{name}" unless yield
  puts "#{name}: passed"
end

class RehashKey
  attr_accessor :code, :action, :equal_action, :label, :log
  def initialize(label, code, log)
    @label, @code, @log = label, code, log
  end
  def hash
    log << [:hash, label]
    callback, self.action = action, nil
    callback.call if callback
    code
  end
  def eql?(other)
    log << [:eql, label, other.label]
    callback, self.equal_action = equal_action, nil
    callback.call if callback
    code == other.code
  end
end

check('mutated Array key and duplicate collapse') do
  a, b = [1], [1, 2]
  h = {a => 1, b => 42}
  a << 2
  h.rehash.equal?(h) && h.size == 1 && h.keys[0].equal?(a) && h[[1, 2]] == 42
end
[
  ['clear', ->(h, a, b) {h.clear}, [1], nil],
  ['delete future', ->(h, a, b) {h.delete(b)}, [1], nil],
  ['replace future', ->(h, a, b) {h[b] = 42}, [1, 42], nil],
  ['replace current', ->(h, a, b) {h[a] = 42}, [1, 2], nil],
  ['delete current', ->(h, a, b) {h.delete(a)}, [1, 2], nil],
  ['insert', ->(h, a, b) {h[:new] = 3}, [1, 2], "can't add a new key into hash during iteration"],
  ['nested rehash', ->(h, a, b) {h.rehash}, [1, 2], 'rehash during iteration'],
  ['identity switch', ->(h, a, b) {h.compare_by_identity}, [1, 2], 'compare_by_identity during iteration'],
  ['replace then raise', ->(h, a, b) {h[b] = 42; raise 'stop'}, [1, 42], 'stop'],
  ['clear then raise', ->(h, a, b) {h.clear; raise 'stop'}, [], 'stop']
].each do |name, action, expected, message|
  check("hash callback: #{name}") do
    log = []
    a, b = RehashKey.new(:a, 1, log), RehashKey.new(:b, 2, log)
    h = {a => 1, b => 2}
    a.action = -> {action.call(h, a, b)}
    error = nil
    begin
      h.rehash
    rescue RuntimeError => exception
      error = exception.message
    end
    result = h.values == expected && error == message
    h[:after] = 7
    result && h[:after] == 7
  end
end
check('query-side equality and private destination survive clear') do
  log = []
  a, b = RehashKey.new(:a, 1, log), RehashKey.new(:b, 2, log)
  h = {a => 1, b => 42}
  b.code = 1
  b.equal_action = -> {h.clear}
  log.clear
  h.rehash
  h.size == 1 && h.keys[0].equal?(a) && h.values == [42] && log == [[:hash, :a], [:hash, :b], [:eql, :b, :a]]
end
check('identity mode retains mutable Strings and skips callbacks') do
  a, b = 'key', 'key'
  h = {}.compare_by_identity
  h[a], h[b] = 1, 42
  a.replace('changed')
  key = RehashKey.new(:poison, 7, [])
  key.action = -> {raise 'hash called'}
  key.equal_action = -> {raise 'equality called'}
  h[key] = 9
  h.rehash
  h.size == 3 && h[a] == 1 && h[b] == 42 && h[key] == 9 && h.keys[0].equal?(a) && !a.frozen?
end
check('conversion keeps existing String snapshot and defaults') do
  a = 'key'
  h = Hash.new(7)
  h[a] = 42
  stored = h.keys[0]
  h.compare_by_identity
  result = h[a] == 7 && h[stored] == 42 && stored.frozen?
  h.clear
  result && h.compare_by_identity? && h.default == 7
end
check('active iteration rejection and idempotent identity mode') do
  h = {:a => 1}
  errors = []
  [:rehash, :compare_by_identity].each do |method|
    begin
      h.each {h.public_send(method)}
    rescue RuntimeError => error
      errors << error.message
    end
  end
  h.compare_by_identity
  h.each {h.compare_by_identity}
  errors == ['rehash during iteration', 'compare_by_identity during iteration']
end
check('identity switch in hash callback') do
  key = RehashKey.new(:key, 7, [])
  h = {:a => 1}
  key.action = -> {h.compare_by_identity}
  h[key] = 42
  h.compare_by_identity? && h.size == 2 && h[key] == 42
end
check('identity switch in setter equality callback') do
  a, b = RehashKey.new(:a, 7, []), RehashKey.new(:b, 7, [])
  h = {a => 1}
  b.equal_action = -> {h.compare_by_identity}
  error = nil
  begin
    h[b] = 42
  rescue RuntimeError => exception
    error = exception.message
  end
  error == 'hash representation was changed during iteration' && h.compare_by_identity? && h.size == 1 && h[a] == 1
end
check('Float constructor identity boundaries') do
  [0, 0x8000000000000000, 0x3000000000000000, 0x3000000000000001,
   0xb000000000000000, 0x3ff8000000000000, 0x4fffffffffffffff,
   0x5000000000000000, 1, 0x7ff0000000000000, 0x7ff8000000000042].all? do |bits|
    a = [bits].pack('Q>').unpack1('G')
    b = [bits].pack('Q>').unpack1('G')
    exponent = (bits >> 52) & 0x7ff
    same = bits == 0 || ((0x300..0x4ff).include?(exponent) && bits != 0x3000000000000000)
    h = {}.compare_by_identity
    h[a], h[b] = 1, 42
    a.equal?(b) == same && h.size == (same ? 1 : 2)
  end
end
check('suspended hash Binding and future value replacement') do
  a = RehashKey.new(:a, 7, [])
  h = {a => 1, :b => 2}
  a.action = -> {local = 7; Fiber.yield(binding); a.code = local}
  f = Fiber.new {h.rehash}
  parked = f.resume
  parked.local_variable_set(:local, 19)
  h[:b] = 42
  GC.start
  f.resume.equal?(h) && h[a] == 1 && h[:b] == 42
end
