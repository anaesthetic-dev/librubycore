# Optional manual qualification; no reference runtime is needed by C tests.
raise 'Ruby 3.4.1 required' unless RUBY_VERSION == '3.4.1'
puts RUBY_DESCRIPTION
def check(name)
  raise "observation failed: #{name}" unless yield
  puts "#{name}: passed"
end

check('defaults run left to right only for omitted operands') do
  def defaults(a=40,b=a+2); [a,b]; end
  defaults == [40,42] && defaults(1) == [1,3] && defaults(nil,false) == [nil,false]
end
check('post parameters reserve trailing operands before defaults and rest') do
  def post(a=40,*r,z,&b); [a,r,z,b]; end
  post(2) == [40,[],2,nil] && post(1,2,3,4) == [1,[2,3],4,nil]
end
check('required leading and trailing operands surround a fresh rest array') do
  def required(a,*r,z,w); [a,r,z,w]; end
  def rest(*r); r; end
  empty=rest; empty << 1
  required(1,2,3) == [1,[],2,3] && required(1,2,3,4,5) == [1,[2,3],4,5] && rest == []
end
check('default-created locals remain visible to later defaults and body') do
  def locals(a=(local=40),b=local+2); [a,b,local]; end
  locals == [40,42,40]
end
check('arity failure precedes default side effects') do
  def arity(a,b=raise('default'),z); end
  begin
    arity(1)
    false
  rescue ArgumentError
    true
  end
end
check('defaults can yield with the incoming block already captured') do
  def block_default(a=yield,*r,&b); [a,r,b.call]; end
  block_default {42} == [42,[],42]
end
check('Proc missing arguments fill leftward post slots and truncate extras') do
  proc {|a=1,b| [a,b]}.call == [1,nil] &&
    proc {|a=1,b| [a,b]}.call(4,5,6) == [4,5] &&
    proc {|a,b,*r,c,d| [a,b,r,c,d]}.call(1,2,3) == [1,2,[],3,nil]
end
check('Proc Array decomposition depends on required and optional shape') do
  proc {|a=1,*r| [a,r]}.call([2,3]) == [[2,3],[]] &&
    proc {|*r| r}.call([2,3]) == [[2,3]] &&
    proc {|a,*r| [a,r]}.call([1,2]) == [1,[2]] &&
    proc {|*r,z| [r,z]}.call([1,2]) == [[1],2] &&
    proc {|a=1,b=2| [a,b]}.call([3,4]) == [3,4]
end
check('Proc block parameters and lexical yield retain different blocks') do
  def outer; proc {|&b| [yield,b.call]}; end
  callback=outer {40}
  callback.call {2} == [40,2]
end
check('block capture preserves identity and local reassignment preserves yield') do
  def capture(&b); b; end
  def original(&b); b=proc {99}; yield; end
  callback=proc {42}
  capture(&callback).equal?(callback) && capture(&nil).nil? && original {42} == 42
end
check('call splats expand arrays, omit nil and wrap scalars') do
  rest(1,*[2,3],4,*nil) == [1,2,3,4] && rest(*40,*false,*nil) == [40,false]
end
check('call splats use private to_a and preserve nil-conversion receiver') do
  class ArrayConversion
    private
    def to_a; [40,2]; end
  end
  class NilConversion; def to_a; nil; end; end
  value=NilConversion.new
  rest(*ArrayConversion.new) == [40,2] && rest(*value) == [value]
end
check('call splats reject invalid conversion and do not substitute to_ary') do
  class BadConversion; def to_a; 42; end; end
  class AryOnly; def to_ary; [40,2]; end; end
  value=AryOnly.new
  begin
    rest(*BadConversion.new)
    false
  rescue TypeError
    rest(*value) == [value]
  end
end
check('block conversion uses private to_proc and rejects returned nil') do
  class BlockConversion
    private
    def to_proc; proc {42}; end
  end
  class BadBlock; def to_proc; nil; end; end
  def invoke(&b); b.call; end
  begin
    invoke(&BadBlock.new)
    false
  rescue TypeError
    invoke(&BlockConversion.new) == 42
  end
end
check('splat expansion is snapshotted before later argument mutation') do
  array=[1]
  rest(*array,array << 99) == [1,[1,99]]
end
check('yield splats and forwarded blocks preserve nonlocal break') do
  def pass(*r); yield(*r); end
  def forward_block(&b); pass(&b); end
  pass(40,2) {|a,b| a+b} == 42 && forward_block {break 42} == 42
end
class SuperBase
  def value(*r,&b); [r,b && b.call]; end
end
check('super forwards current defaults/rest/post and the original block') do
  class SuperChild < SuperBase
    def value(a=40,*r,z,&b); b=proc {99}; super; end
  end
  SuperChild.new.value(2) {42} == [[40,2],42]
end
check('reassigned rest parameters use splat conversion during super') do
  class RestChild < SuperBase
    def value(*r); r=ArrayConversion.new; super; end
  end
  class ScalarChild < SuperBase
    def value(*r); r=42; super; end
  end
  class NilChild < SuperBase
    def value(*r); r=nil; super; end
  end
  RestChild.new.value == [[40,2],nil] && ScalarChild.new.value == [[42],nil] && NilChild.new.value == [[],nil]
end
check('super inside a default forwards the parser-specific argument list') do
  class DefaultChild < SuperBase
    def value(a=super,b=42); a; end
  end
  parser = RubyVM::InstructionSequence.compile('nil').to_a.fetch(4).fetch(:parser)
  DefaultChild.new.value == [(parser == :prism ? [nil,nil] : []),nil]
end
check('escaped Proc and Binding retain optional and rest forwarding locals') do
  class EscapeChild < SuperBase
    def value(a=40,*r,z); proc {super}; end
  end
  class BindingChild < SuperBase
    def value(a=40,*r,z); binding; end
  end
  callback=EscapeChild.new.value(2)
  context=BindingChild.new.value(2)
  context.eval('r=[1]')
  GC.start
  callback.call == [[40,2],nil] && context.eval('super') == [[40,1,2],nil]
end
check('explicit super splats and nil block suppress implicit forwarding') do
  class ExplicitChild < SuperBase
    def value(*r); super(*r,&nil); end
  end
  ExplicitChild.new.value(42) {99} == [[42],nil]
end
check('suspended defaults retain block, post and mutable rest parameters') do
  class SumBase
    def value(a,*r,z,&b); a+r[0]+z+b.call; end
  end
  class SumChild < SumBase
    def value(a=Fiber.yield(binding),*r,z,&b); a=40; super; end
  end
  producer=Fiber.new {SumChild.new.value(0) {0}}
  context=producer.resume
  context.eval('r=[2]; z=0')
  GC.start
  producer.resume == 42
end
check('splat and block conversions can suspend with retained Bindings') do
  class ParkArray
    def to_a; a=1; Fiber.yield(binding); [a,2]; end
  end
  class ParkBlock
    def to_proc; a=1; Fiber.yield(binding); proc {a+2}; end
  end
  array_producer=Fiber.new {rest(*ParkArray.new)}
  block_producer=Fiber.new {invoke(&ParkBlock.new)}
  array_context=array_producer.resume
  block_context=block_producer.resume
  array_context.eval('a=40')
  block_context.eval('a=40')
  GC.start
  array_producer.resume == [40,2] && block_producer.resume == 42
end
check('expanded positional windows can exceed 128 operands through super and yield') do
  class LargeChild < SuperBase
    def value(*r); super; end
  end
  values=(0...260).to_a
  LargeChild.new.value(*values) == [values,nil] && pass(*values) {|*r| r} == values
end
