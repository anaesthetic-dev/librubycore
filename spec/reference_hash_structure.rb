# Optional manually invoked observations; no build or routine-test dependency.
raise 'Ruby 3.4.1 required' unless RUBY_VERSION == '3.4.1'
puts RUBY_DESCRIPTION

def check(name)
  raise "observation failed: #{name}" unless yield
  puts "#{name}: passed"
end

class StructureValue
  attr_accessor :action, :log
  def initialize(log = [])
    @log = log
  end
  def invoke(tag)
    log << tag
    callback, self.action = action, nil
    callback.call if callback
  end
  def ==(other)
    invoke(:value_equal)
    true
  end
  def eql?(other)
    invoke(:value_eql)
    true
  end
  def hash
    invoke(:value_hash)
    7
  end
end

class StructureKey
  attr_accessor :code, :tag, :log, :action
  def initialize(tag, log, code = 7)
    @tag, @log, @code = tag, log, code
  end
  def hash
    log << [:hash, tag]
    callback, self.action = action, nil
    callback.call if callback
    code
  end
  def eql?(other)
    log << [:eql, tag, other.tag]
    code == other.code
  end
end

check('entry order and defaults are ignored') do
  a = Hash.new(7)
  a[:x], a[:y] = 1, 2
  b = Hash.new {raise 'default called'}
  b[:y], b[:x] = 2, 1
  a == b && a.eql?(b) && a.hash == b.hash
end
check('value equality versus eql and numeric key distinction') do
  {:x => 1} == {:x => 1.0} && !{:x => 1}.eql?({:x => 1.0}) && {1 => 1} != {1.0 => 1}
end
check('query-key direction and value callbacks') do
  log = []
  a, b = StructureKey.new(:left, log), StructureKey.new(:right, log)
  x, y = {a => StructureValue.new(log)}, {b => StructureValue.new(log)}
  log.clear
  equal = x == y
  first = log.dup
  log.clear
  eql = x.eql?(y)
  equal && eql && first == [[:hash, :left], [:eql, :left, :right], :value_equal] &&
    log == [[:hash, :left], [:eql, :left, :right], :value_eql]
end
check('changed key hash is recomputed during equality') do
  a, b = StructureKey.new(:a, []), StructureKey.new(:b, [])
  x, y = {a => 1}, {b => 1}
  a.code = b.code = 19
  x != y && !x.eql?(y)
end
check('missing entry differs from stored nil') do
  {:x => nil} != {:y => nil} && {:x => false} != {:x => nil} && {:x => nil} == {:x => nil}
end
check('identical values skip replaceable equality') do
  value = Object.new
  def value.==(other); raise 'same equality called'; end
  def value.eql?(other); raise 'same eql called'; end
  {:x => value} == {:x => value} && {:x => value}.eql?({:x => value})
end
check('to_hash capability delegates without conversion') do
  proxy = Object.new
  def proxy.to_hash; raise 'conversion called'; end
  def proxy.==(other); :truthy; end
  def proxy.eql?(other); false; end
  plain = Object.new
  def plain.==(other); raise 'wrong delegation'; end
  ({} == proxy).equal?(true) && !{}.eql?(proxy) && ({} == plain).equal?(false)
end
check('empty and nonempty identity-mode comparisons') do
  a, b = {}, {}.compare_by_identity
  empty = a == b && a.eql?(b) && a.hash == b.hash
  a[:x] = b[:x] = 1
  empty && a != b && b != a && !a.eql?(b) && a.hash == b.hash
end
check('lookup and traversal methods are bypassed') do
  klass = Class.new(Hash) do
    def [](key); raise 'index called'; end
    def key?(key); raise 'membership called'; end
    def default(key); raise 'default called'; end
    def size; 99; end
    def each; raise 'each called'; end
  end
  b = klass.new
  b[:x] = 42
  a = {:x => 42}
  a == b && a.eql?(b) && a.hash == b.hash && {:y => nil} != b
end
check('recursive Hashes and differently shaped cycles are keys') do
  a, b, c = {}, {}, {}
  a[:x], b[:x], c[:x] = a, c, b
  a == b && a.eql?(b) && a.hash == b.hash && {a => 42}[b] == 42
end
check('mixed Array and Hash recursive graphs') do
  a, b = {}, {}
  aa, bb = [a], [b]
  a[:x], b[:x] = aa, bb
  a.eql?(b) && a.hash == b.hash && aa.hash == bb.hash && {aa => 42}[bb] == 42
end
check('recursive equality still rejects differing leaves') do
  a, b = {}, {}
  a[:x], b[:x] = a, b
  a[:n], b[:n] = 1, 2
  a != b && !a.eql?(b)
end
mutations = [
  ['left insert', ->(a, b) {a[:new] = 3}, :error],
  ['right insert', ->(a, b) {b[:new] = 3}, true],
  ['left clear', ->(a, b) {a.clear}, true],
  ['right clear', ->(a, b) {b.clear}, false],
  ['left delete', ->(a, b) {a.delete(:y)}, true],
  ['right delete', ->(a, b) {b.delete(:y)}, false],
  ['left replace', ->(a, b) {a[:x] = 99}, true],
  ['right replace', ->(a, b) {b[:x] = 99}, true],
  ['left rehash', ->(a, b) {a.rehash}, :error],
  ['right rehash', ->(a, b) {b.rehash}, true],
  ['left identity', ->(a, b) {a.compare_by_identity}, :error],
  ['right identity', ->(a, b) {b.compare_by_identity}, true],
  ['raise', ->(a, b) {raise 'callback'}, :error]
]
[:==, :eql?].each do |operation|
  check("#{operation} mutation matrix and guard cleanup") do
    mutations.all? do |name, callback, expected|
      value = StructureValue.new
      a, b = {:x => value, :y => 2}, {:x => StructureValue.new, :y => 2}
      value.action = -> {callback.call(a, b)}
      begin
        result = a.public_send(operation, b)
      rescue RuntimeError
        result = :error
      end
      a[:after] = 42
      raise "#{operation}: #{name}" unless result == expected && a[:after] == 42
      true
    end
  end
end
check('hash mutation matrix and guard cleanup') do
  mutations.all? do |name, callback, expected|
    value = StructureValue.new
    a, b = {:x => value, :y => 2}, {:x => StructureValue.new, :y => 2}
    value.action = -> {callback.call(a, b)}
    begin
      result = a.hash.is_a?(Integer) ? :ok : :wrong
    rescue RuntimeError
      result = :error
    end
    a[:after] = 42
    raise "hash: #{name}" unless result == (expected == :error ? :error : :ok) && a[:after] == 42
    true
  end
end
check('hash snapshots value before key callback') do
  log = []
  key, old = StructureKey.new(:key, log), StructureValue.new(log)
  replacement = StructureValue.new([])
  h = {key => old}
  key.action = -> {h[key] = replacement}
  log.clear
  h.hash
  log == [[:hash, :key], :value_hash]
end
check('identity Hash hash still invokes key and value hash') do
  log = []
  key, value = StructureKey.new(:key, log), StructureValue.new(log)
  h = {}.compare_by_identity
  h[key] = value
  h.hash
  log == [[:hash, :key], :value_hash]
end
check('hash result uses to_int and rejects invalid conversion') do
  code, good, bad = Object.new, Object.new, Object.new
  def code.to_int; 19; end
  good.define_singleton_method(:hash) {code}
  def bad.hash; 'bad'; end
  valid = {:x => good}.hash.is_a?(Integer)
  begin
    {:x => bad}.hash
    false
  rescue TypeError
    valid
  end
end
check('suspended value comparison Binding remains live') do
  value = StructureValue.new
  value.define_singleton_method(:==) do |other|
    local = true
    Fiber.yield(binding)
    local
  end
  a, b = {:x => value}, {:x => StructureValue.new}
  f = Fiber.new {a == b}
  parked = f.resume
  parked.local_variable_set(:local, false)
  b[:new] = 3
  GC.start
  result = f.resume
  a[:after] = 42
  result.equal?(false) && a[:after] == 42
end
