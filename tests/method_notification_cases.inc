/* Independently runnable Ruby sources. Every resume observes an already
 * committed mutation while its private notification is still on the stack. */
HOOK_CASE(class_syntax,
    "class HookOrd; class << self; private; def method_added(n,&b); Fiber.yield([self,:add,n,b]); 73; end; "
    "def method_undefined(n,&b); Fiber.yield([self,:undef,n,b]); 74; end; end; end; "
    "ctx=eval('class HookOrd; binding; end'); f=Fiber.new {d=ctx.eval('def first(); 42; end'); ctx.eval('alias second first'); "
    "u=ctx.eval('undef second'); [d,u]}; t=[f.resume,HookOrd.new.first,f.resume,HookOrd.new.second,f.resume,HookOrd.new.respond_to?(:second),f.resume]; "
    "t==[[HookOrd,:add,:first,nil],42,[HookOrd,:add,:second,nil],42,[HookOrd,:undef,:second,nil],false,[:first,nil]]")
HOOK_CASE(attached_syntax,
    "class HookItem; private; def singleton_method_added(n,&b); Fiber.yield([self,:add,n,b]); 81; end; "
    "def singleton_method_undefined(n,&b); Fiber.yield([self,:undef,n,b]); 82; end; end; o=HookItem.new; ctx=binding; "
    "f=Fiber.new {d=ctx.eval('def o.first(); 42; end'); class << o; alias copied first; undef first; end; d}; "
    "[f.resume,o.first,f.resume,o.copied,f.resume,o.respond_to?(:first),f.resume]==[[o,:add,:first,nil],42,[o,:add,:copied,nil],42,[o,:undef,:first,nil],false,:first]")
HOOK_CASE(module_sequence,
    "module HookMod; def a(); 1; end; def b(); 2; end; def c(); 3; end; class << self; private; "
    "def method_added(n,&b); Fiber.yield([self,:add,n,b]); :ignored; end; def method_removed(n,&b); Fiber.yield([self,:remove,n,b]); :ignored; end; "
    "def method_undefined(n,&b); Fiber.yield([self,:undef,n,b]); :ignored; end; end; end; class HookUse; include(HookMod); end; "
    "o=HookUse.new; f=Fiber.new {a=HookMod.alias_method(:saved,:a){99}; r=HookMod.remove_method(:a,:b){99}; u=HookMod.undef_method(:c){99}; [a,r,u]}; "
    "[f.resume,o.saved,f.resume,o.respond_to?(:a),o.b,f.resume,o.respond_to?(:b),f.resume,o.respond_to?(:c),f.resume]=="
    "[[HookMod,:add,:saved,nil],1,[HookMod,:remove,:a,nil],false,2,[HookMod,:remove,:b,nil],false,[HookMod,:undef,:c,nil],false,[:saved,HookMod,HookMod]]")
HOOK_CASE(attached_sequence,
    "class HookObj; private; def singleton_method_removed(n); Fiber.yield([self,:remove,n]); :ignored; end; end; o=HookObj.new; "
    "def o.source(); 42; end; def o.spare(); 7; end; class << o; private; def singleton_method_undefined(n); Fiber.yield([self,:undef,n]); :ignored; end; end; "
    "sc=o.singleton_class; f=Fiber.new {a=sc.alias_method(:copy,:source); r=sc.remove_method(:source); u=sc.undef_method(:spare); [a,r,u]}; "
    "[f.resume,o.copy,o.respond_to?(:source),f.resume,o.respond_to?(:spare),f.resume]==[[o,:remove,:source],42,false,[o,:undef,:spare],false,[:copy,sc,sc]]")
HOOK_CASE(raised_mid_list,
    "class HookErr; def first(); 1; end; def last(); 2; end; def self.method_removed(n); raise('published'); end; end; "
    "class HookName; def to_str(); raise('too early'); end; end; o=HookErr.new; begin; HookErr.remove_method(:first,HookName.new); false; "
    "rescue=>e; e.message=='published' && o.respond_to?(:first)==false && o.last==2; end")
HOOK_CASE(missing_hook,
    "class HookMiss; class << self; undef method_added; private; def method_missing(n,*args,&b); Fiber.yield([self,n,args,b]); :ignored; end; end; end; "
    "f=Fiber.new {class HookMiss; def value(); 42; end; end}; [f.resume,HookMiss.new.value,f.resume]==[[HookMiss,:method_added,[:value],nil],42,:value]")
