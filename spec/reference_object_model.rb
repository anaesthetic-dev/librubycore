# Optional manual qualification. Bootstrap and routine tests remain C-only.
raise 'Ruby 3.4.1 required' unless RUBY_VERSION == '3.4.1'
puts RUBY_DESCRIPTION

def check(name)
  raise "observation failed: #{name}" unless yield
  puts "#{name}: passed"
end

check('named modules reopen and retain lexical constants') do
  module Named
    class Inner
      def value; 42; end
    end
    def value; Inner.new.value; end
  end
  class NamedHost; include Named; end
  module Named; def other; 42; end; end
  NamedHost.new.value == 42 && NamedHost.new.other == 42 && Named::Inner.name == 'Named::Inner'
end

module Leaf; end
module Left; include Leaf; end
module Right; include Leaf; end
check('include arguments and shared ancestors preserve Ruby order') do
  class Diamond; include Left, Right; end
  Diamond.ancestors.take(5) == [Diamond, Left, Right, Leaf, Object]
end
check('prepend arguments deduplicate the prefix') do
  class PreDiamond; prepend Left, Right; end
  PreDiamond.ancestors.take(4) == [Left, Right, Leaf, PreDiamond]
end
check('include skips inherited duplicates but prepend retains them') do
  class HasLeaf; include Leaf; end
  class IncludeChild < HasLeaf; include Left; end
  class PrependChild < HasLeaf; prepend Left; end
  IncludeChild.ancestors.take(4) == [IncludeChild, Left, HasLeaf, Leaf] &&
    PrependChild.ancestors.take(5) == [Left, Leaf, PrependChild, HasLeaf, Leaf]
end
check('include then prepend differs from prepend then include') do
  class Both; include Left; prepend Left; end
  class ReverseBoth; prepend Left; include Left; end
  Both.ancestors.take(5) == [Left, Leaf, Both, Left, Leaf] &&
    ReverseBoth.ancestors.take(4) == [Left, Leaf, ReverseBoth, Object]
end
check('duplicate occurrences in an imported module are deduplicated') do
  module DoubleLeaf; include Leaf; prepend Leaf; end
  class DoubleHost; include DoubleLeaf; end
  DoubleHost.ancestors.take(4) == [DoubleHost, Leaf, DoubleLeaf, Object]
end
check('late include updates existing inclusion and prepend sites') do
  module Later; end
  Left.include Later
  Diamond.ancestors.take(6) == [Diamond, Left, Later, Right, Leaf, Object] &&
    PreDiamond.ancestors.take(5) == [Left, Later, Right, Leaf, PreDiamond] &&
    Both.ancestors.take(7) == [Left, Later, Leaf, Both, Left, Later, Leaf]
end
check('repeated late prepends update existing sites in order') do
  module Chain; end
  module First; end
  module Second; end
  class ChainHost; include Chain; end
  Chain.prepend First
  Chain.prepend Second
  ChainHost.ancestors.take(4) == [ChainHost, Second, First, Chain]
end
check('late include may duplicate an earlier prefix occurrence') do
  First.include Second
  ChainHost.ancestors.take(5) == [ChainHost, Second, First, Second, Chain]
end
check('cycle errors preserve the ancestor graph') do
  module CycleA; end
  module CycleB; end
  CycleA.include CycleB
  begin
    CycleB.prepend CycleA
    false
  rescue ArgumentError
    CycleB.ancestors == [CycleB] && CycleA.ancestors == [CycleA, CycleB]
  end
end
check('all include arguments are validated before hooks') do
  module Validate
    def self.append_features(host); raise 'hook called'; end
  end
  class ValidateHost; end
  begin
    ValidateHost.include Validate, 1
    false
  rescue TypeError
    !ValidateHost.include?(Validate)
  end
end
check('feature hooks run before completion hooks and repeat on noops') do
  $object_events = []
  module Hooks
    def self.append_features(host)
      $object_events << 1
      super
      $object_events << 2
    end
    def self.included(host); $object_events << 3; end
  end
  class HookHost; end
  HookHost.include Hooks
  HookHost.include Hooks
  $object_events == [1, 2, 3, 1, 2, 3]
end
check('feature replacement can suppress insertion and hook failure preserves it') do
  module Suppress
    def self.append_features(host); 9; end
  end
  module Raises
    def value; 42; end
    def self.included(host); raise 'hook'; end
  end
  class MutationHost; include Suppress; end
  begin
    MutationHost.include Raises
    false
  rescue RuntimeError
    !MutationHost.include?(Suppress) && MutationHost.new.value == 42
  end
end
check('module membership and protected callers use module ancestors') do
  module Protected
    protected
    def value; 42; end
    public
    def read(other); other.value; end
  end
  class ProtectedHost; include Protected; end
  Protected === ProtectedHost.new && ProtectedHost.new.read(ProtectedHost.new) == 42
end
check('named visibility excludes methods only supplied by prepends') do
  module OnlyPrepend; def value; 42; end; end
  class VisibilityHost; prepend OnlyPrepend; end
  begin
    VisibilityHost.send(:private, :value)
    false
  rescue NameError
    VisibilityHost.new.value == 42
  end
end
check('super forwards changed parameters and the lexical block') do
  class SuperBase; def value(x); yield x; end; end
  class SuperChild < SuperBase
    def value(x); x = 40; super; end
  end
  SuperChild.new.value(7) {|x| x + 2} == 42
end
check('super can replace the block or use zero arguments') do
  class BlockBase; def value(x); yield x; end; end
  class BlockChild < BlockBase
    def value(x); super {|n| n + 2}; end
  end
  class ZeroBase; def value; 40; end; end
  class ZeroChild < ZeroBase; def value(x); super() + x; end; end
  BlockChild.new.value(40) {99} == 42 && ZeroChild.new.value(2) == 42
end
check('distinct occurrences of one module have distinct super origins') do
  module Reused; def value; super + 1; end; end
  class ReuseBase; def value; 40; end; end
  class ReuseChild < ReuseBase; include Reused; prepend Reused; end
  ReuseChild.new.value == 42
end
check('escaped Proc and Binding retain super parameters and context') do
  class EscapeBase; def value(x); x + 2; end; end
  class EscapeProc < EscapeBase; def value(x); proc {super}; end; end
  class EscapeBinding < EscapeBase; def value(x); binding; end; end
  callback = EscapeProc.new.value(40)
  context = EscapeBinding.new.value(7)
  context.local_variable_set(:x, 40)
  GC.start
  callback.call == 42 && eval('super', context) == 42
end
check('suspended super observes a late include after its origin') do
  module Parked
    def value(x); Fiber.yield(binding); super; end
  end
  class ParkBase; def value(x); x; end; end
  class ParkHost < ParkBase; include Parked; end
  producer = Fiber.new {ParkHost.new.value(1)}
  context = producer.resume
  context.local_variable_set(:x, 40)
  module Inserted; def value(x); super + 2; end; end
  Parked.include Inserted
  GC.start
  producer.resume == 42
end
check('suspended super skips a new prefix before its origin') do
  class PrefixBase; def value; 40; end; end
  class PrefixHost < PrefixBase; def value; Fiber.yield; super + 2; end; end
  producer = Fiber.new {PrefixHost.new.value}
  producer.resume
  module Before; def value; 99; end; end
  PrefixHost.prepend Before
  producer.resume == 42 && PrefixHost.new.value == 99
end
check('redefinition preserves escaped method context and live superclass lookup') do
  class OldBase; def value(x); x; end; end
  class OldHost < OldBase; def value(x); proc {super}; end; end
  callback = OldHost.new.value(40)
  class OldHost; def value(x); 99; end; end
  module NewParentPrefix; def value(x); super + 2; end; end
  OldBase.prepend NewParentPrefix
  GC.start
  callback.call == 42
end
check('singleton methods inherit even when the child predates the definition') do
  class SingletonBase; end
  class SingletonChild < SingletonBase; end
  def SingletonBase.value(x); x + 2; end
  SingletonChild.value(40) == 42
end
check('singleton classes support mixins and retain ordinary object class') do
  module SingletonMixin; def value; 42; end; end
  object = Object.new
  class << object; include SingletonMixin; end
  object.value == 42 && object.class == Object && object.singleton_class.superclass == Object
end
check('singleton initialize is public and singleton hooks observe publication') do
  object = Object.new
  def object.singleton_method_added(name)
    $object_events << value if name == :value
  end
  def object.value; 42; end
  class << object; def initialize; 42; end; end
  object.initialize == 42 && $object_events.last == 42
end
check('included hook Binding survives suspension after publication') do
  module Waiting
    def value; 42; end
    def self.included(host)
      local = 7
      Fiber.yield(binding)
      $object_events << local
    end
  end
  class WaitingHost; end
  producer = Fiber.new {WaitingHost.include Waiting}
  context = producer.resume
  published = WaitingHost.new.value == 42
  context.local_variable_set(:local, 42)
  GC.start
  published && producer.resume.equal?(WaitingHost) && $object_events.last == 42
end

# This exposed the original compatibility gap; the G2 closing suite now covers it.
module SharedPrefix; end
module PrefixOwner; prepend SharedPrefix; end
class SharedHost; include SharedPrefix; include PrefixOwner; end
module AddedPrefix; end
PrefixOwner.prepend AddedPrefix
observed = SharedHost.ancestors.take(5)
raise 'shared-prefix observation changed' unless observed == [SharedHost, AddedPrefix, SharedPrefix, PrefixOwner, AddedPrefix]
puts 'compatibility probe: SharedHost, AddedPrefix, SharedPrefix, PrefixOwner, AddedPrefix'
