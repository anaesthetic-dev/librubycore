# Optional manual qualification; routine C tests do not invoke this script.
raise 'Ruby 3.4.1 required' unless RUBY_VERSION == '3.4.1'
prism = RubyVM::InstructionSequence.compile('nil').to_a.fetch(4).fetch(:parser) == :prism
puts RUBY_DESCRIPTION
def check(name)
  raise "observation failed: #{name}" unless yield
  puts "#{name}: passed"
end
def raises(klass)
  yield
  false
rescue Exception => error
  error.is_a?(klass)
end

check('arrow and lambda constructors accept brace and do bodies') do
  first=-> {42}
  second=->(a=40) do; a+2; end
  third=lambda do |a=40,*r,z| a+r.size+z; end
  fourth=-> a=40,*r,z {a+r.size+z}
  first.lambda? && first.call==42 && second.call==42 && third.call(2)==42 && fourth.call(2)==42
end
check('lambda calls enforce minimum and maximum without Array decomposition') do
  raises(ArgumentError) { ->(a,b) {a+b}.call([40,2]) } &&
    raises(ArgumentError) { -> {42}.call(1) } && raises(ArgumentError) { lambda {|a| a}.call } &&
    raises(ArgumentError) { ->(a=40) {a}.call(1,2) }
end
check('arity validation precedes defaults and supplied nil or false skip them') do
  n=0
  callback=->(a,b=(n=n+1),z) {42}
  optional=->(a=40) {a}
  raises(ArgumentError) { callback.call(1) } && n==0 && optional.call(nil).nil? && optional.call(false)==false
end
check('optional rest post and block parameters preserve lambda binding') do
  callback=->(a=40,*r,z,&b) {b.call(a+r[0]+z)}
  array=->(a=40,*r) {[a,r]}
  callback.call(40,2,0) {|n| n}==42 && array.call([1,2])==[[1,2],[]]
end
check('Proc arity distinguishes optional lambda and ordinary Proc forms') do
  proc {|a,b=1| 42}.arity==1 && proc {|a=1| 42}.arity==0 && ->(a,b=1) {42}.arity==-2 &&
    lambda {|a,b=1,*r,z,&block| 42}.arity==-3 && proc {|a,b=1,*r,z,&block| 42}.arity==-3
end
check('parameters describe formal names and return independent Arrays') do
  callback=->(a=(x=40),b=x+2,*r,z,&block) {b}
  description=callback.parameters
  description << :changed
  callback.call(0)==42 && callback.parameters==[[:opt,:a],[:opt,:b],[:rest,:r],[:req,:z],[:block,:block]] &&
    proc {|a,b=1,&block| 42}.parameters==[[:opt,:a],[:opt,:b],[:block,:block]]
end
check('lambda accepts existing lambdas but rejects ordinary forwarded Procs') do
  callback=-> {42}
  ordinary=proc {42}
  lambda(&callback).equal?(callback) && raises(ArgumentError) {lambda(&ordinary)} && !ordinary.lambda? &&
    raises(ArgumentError) {lambda} && raises(ArgumentError) {lambda(1) {42}}
end
check('replacement lambda methods receive ordinary literal blocks') do
  class LambdaReplacement
    def lambda(&block); block; end
  end
  !LambdaReplacement.new.lambda {42}.lambda? && -> {42}.lambda?
end
check('implicit super forwarding does not count as a new literal block') do
  class LambdaForwarder
    def lambda; super; end
  end
  raises(ArgumentError) {LambdaForwarder.new.lambda {42}}
end
check('to_proc conversion may supply an existing lambda') do
  class LambdaConversion
    def to_proc; -> {42}; end
  end
  lambda(&LambdaConversion.new).call==42
end
check('escaped lambdas give each call its own return and break home') do
  def make_return; -> {return 42}; end
  def make_break; lambda {break 42}; end
  first=make_return
  second=make_break
  first.call==42 && first.call==42 && second.call==42 && second.call==42
end
check('nested Procs return to their lambda invocation and expire with it') do
  escaped=-> {proc {return 42}}.call
  -> {proc {return 42}.call; 99}.call==42 && raises(LocalJumpError) {escaped.call} &&
    -> {raises(LocalJumpError) {proc {break 42}.call}}.call
end
check('recursive lambda calls keep distinct invocation targets') do
  callback=nil
  callback=->(n) {if n==0; return 40; else; callback.call(n-1)+1; end}
  callback.call(2)==42
end
check('ensure runs for local transfers and may replace their kind or value') do
  n=0
  callback=-> {begin; break 42; ensure; n=n+1; end}
  callback.call==42 && n==1 && -> {begin; return 99; ensure; break 42; end}.call==42 &&
    -> {begin; break 99; ensure; next 42; end}.call==(prism ? 99 : 42)
end
check('next in ensure has parser-specific effects on pending transfers') do
  n=0
  value=[1,2].each {|x| begin; break 40; ensure; n=n+x; next; end}
  pending_error = begin
    -> {begin; raise('old'); ensure; next 42; end}.call
  rescue RuntimeError => e
    e.message
  end
  observed = [value, n, -> {begin; return 99; ensure; next 42; end}.call,
    -> {begin; next 99; ensure; next 42; end}.call,
    -> {begin; 99; ensure; next 42; end}.call, pending_error,
    -> {begin; return 99; ensure; begin; next 42; ensure; next 3; end; end}.call,
    -> {begin; return 99; ensure; begin; raise('inner'); rescue; next 42; end; end}.call]
  observed == (prism ? [40,1,99,42,42,'old',99,42] : [[1,2],3,42,42,42,42,3,42])
end
check('yielded lambdas keep strict arity and local control') do
  def invoke; yield(40); 42; end
  def invoke_pair; yield([40,2]); end
  invoke(&->(a) {return a})==42 && invoke(&->(a) {break a})==42 &&
    raises(ArgumentError) {invoke_pair(&->(a,b) {a+b})}
end
check('Array and Hash iteration preserve lambda control and raw yield shape') do
  n=0
  [40,2].each(&->(x) {n=n+x; break 99})
  m=0
  {:x=>42}.each(&->(pair) {m=pair[1]; return 99})
  n==42 && m==42 && raises(ArgumentError) {{:x=>42}.each(&->(k,v) {v})} &&
    {}.fetch(:x,&->(key) {return 42})==42
end
check('one lambda can enter separate Fibers with local transfer homes') do
  callback=->(x) {return x+2}
  first=Fiber.new(&callback)
  second=Fiber.new(&callback)
  first.resume(40)==42 && second.resume(40)==42 && Fiber.new(&->(x) {break x+2}).resume(40)==42
end
check('lambda block parameters remain separate from lexical yield and super') do
  def outer; ->(&block) {[yield,block.call]}; end
  class LambdaBase; def value(a); yield(a); end; end
  class LambdaChild < LambdaBase
    def value(a=40); ->(&block) {super}; end
  end
  first=outer {40}
  second=LambdaChild.new.value {|x| x+2}
  first.call {2}==[40,2] && second.call {99}==42
end
check('Binding eval can return from a live lambda but not an expired one') do
  context=-> {binding}.call
  -> {binding.eval('return 42'); 99}.call==42 && raises(LocalJumpError) {context.eval('return 42')}
end
check('Binding eval does not accept lambda break or next syntax') do
  -> {raises(SyntaxError) {binding.eval('break 42')}}.call &&
    -> {raises(SyntaxError) {binding.eval('next 42')}}.call
end
check('two suspended calls share code while retaining independent formal cells') do
  done=0
  callback=->(a=Fiber.yield(binding),*r,z,&block) do
    begin; return a+r[0]+z+block.call; ensure; done=done+1; end
  end
  first=Fiber.new {callback.call(0) {0}}
  second=Fiber.new {callback.call(0) {0}}
  first_context=first.resume
  second_context=second.resume
  first_context.eval('r=[2]; z=0')
  second_context.eval('r=[1]; z=0')
  GC.start
  first.resume(40)==42 && second.resume(41)==42 && done==2
end
check('a suspended ensure resumes the parser-specific local transfer') do
  n=0
  callback=-> {begin; break 42; ensure; Fiber.yield(binding); n=n+1; next 99; end}
  producer=Fiber.new {callback.call}
  context=producer.resume
  context.eval('n=40')
  GC.start
  producer.resume==(prism ? 42 : 99) && n==41
end
check('Hash default lambda validation preserves previous defaults on rejection') do
  previous=->(h,k) {40}
  hash=Hash.new(&previous)
  raises(TypeError) {hash.default_proc=->(a) {42}} && hash.default_proc.equal?(previous) && hash[:x]==40 &&
    raises(TypeError) {Hash.new(&->(a,b,c,*r) {42})}
end
check('Hash accepts variable lambda arity by minimum while invocation checks maximum') do
  hash=Hash.new(&->(a=1) {42})
  raises(ArgumentError) {hash[:x]} && Hash.new(&->(a,b,*r) {42})[:x]==42 &&
    Hash.new(&->(a,b,c=1) {42})[:x]==42
end
check('failed converted lambda validation retains callback mutations') do
  class ConvertedDefault
    def to_proc; h=Fiber.yield(binding); h.default=40; ->(x) {42}; end
  end
  hash=Hash.new(9)
  producer=Fiber.new do
    begin; hash.default_proc=ConvertedDefault.new; rescue TypeError; hash.default+2; end
  end
  context=producer.resume
  GC.start
  producer.resume(hash)==42 && hash.default==40 && hash.default_proc.nil?
end
check('expanded lambda calls and yields support more than 128 operands') do
  values=(0...260).to_a
  callback=->(first,*r,last) {first+r.size+last}
  def pass(*r); yield(*r); end
  callback.call(*values)==517 && pass(*values,&callback)==517
end
check('Proc aliases retain independent dispatch after call replacement') do
  callback=->(x) {x+2}
  class Proc
    alias saved_reference_call call
    def call(x); 99; end
  end
  callback[40]==42 && callback.yield(40)==42 && callback.call(40)==99
ensure
  class Proc
    alias call saved_reference_call
    remove_method :saved_reference_call
  end
end
