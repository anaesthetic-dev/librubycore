FAST_CASE("class Switch; def read; if @v; @v; else; 42; end; end; def set(v); @v=v; read; end; end; "
          "s=Switch.new; s.read==42 && s.set(false)==42 && s.set(0)==0 && s.set('x')=='x' && s.set(nil)==42")
FAST_CASE("a=(-8...15).map {|x| tmp=x if x==0; [x,tmp]}; gc; "
          "a.length==23 && a[8]==[0,0] && a[9]==[1,nil] && a[-1]==[14,nil] && (5..3).map {|n| n}==[]")
FAST_CASE("a=(1..25).collect {|i| next 9 if i==12; 'x'+i.to_s}; gc; "
          "b=(1..40).map {|i| break 42 if i==19; i}; a[11]==9 && a[12]=='x13' && b==42")
FAST_CASE("v=[]; f=Fiber.new { (1..33).map {|i| v.push(binding) if i==8 || i==15; "
          "Fiber.yield(i) if i==11; i+1} }; a=f.resume; gc; b=f.resume; "
          "a==11 && b[10]==12 && b[-1]==34 && v[0].eval('i')==8 && v[1].eval('i')==15")
FAST_CASE("a=(1..12).map {|i| (1..i).map {|j| i+j} }; "
          "class Range; def each; yield 8; yield 2; end; end; "
          "a[11][10]==23 && (1..10).map {|n| n*2}==[16,4]")
FAST_CASE("n=0; begin; (1..25).map {|i| n+=1; raise 'stop' if i==17; i}; "
          "rescue RuntimeError => e; n+=100 if e.backtrace.length>=3; ensure; n+=1; end; n==118")
REENTRY_CASE("def grab(a,b,c); [a,b,c]; end; "
             "grab(20+1,fast_replace(),7+11)==[21,2,31]")
FAST_CASE("def grab(a,b,c); [a,b,c]; end; x='old'; env=binding; "
          "a=grab(x,env.eval(\"x='new'\"),x); b={x=>env.eval(\"x='last'\"),x=>x}; "
          "a==['old','new','new'] && b['new']=='last' && b['last']=='last'")
FAST_CASE("def grab(a,b,c); [a,b,c]; end; "
          "f=Fiber.new {grab('a'+'b',Fiber.yield(9),guard_counter(1))}; "
          "n=f.resume; gc; a=f.resume(42); n==9 && a[0]=='ab' && a[1]==42 && guard_counter(0)==1")
FAST_CASE("def pack(x,y); [x,y]; end; h={}; x=nil; a=pack((h[1]=20+1),(x ||= 3*7)); "
          "b=[h[1] && x, h[1] ||= guard_counter(1), (nil || 22)]; "
          "c=begin; pack(guard_counter(1),raise('stop')); rescue RuntimeError; pack(h[1],x); end; "
          "a==[21,21] && b==[21,21,22] && c==a && guard_counter(0)==1")
FAST_CASE("p=proc {|a,b|a+b}; p.call(1,2); class Integer; alias_method(:saved,'+'); def +(x); 31; end; end; p.call(1,2)==31 && 1.saved(2)==3")
FAST_CASE("class Integer; alias_method(:calc,'+'); end; class Mix; def calc(n); n*5; end; end; "
          "p=proc {|a,b| a.calc(b)}; a=[p.call(4,2),p.call(4,2),p.call(Mix.new,2),p.call(4,3)]; "
          "class Integer; alias_method(:calc,'-'); end; b=[p.call(4,2),p.call(4,3)]; "
          "class Integer; private(:calc); end; err=begin; p.call(4,2); false; rescue NoMethodError; true; end; "
          "class Integer; public(:calc); end; gc; a==[6,6,10,7] && b==[2,1] && err && p.call(8,3)==5")
FAST_CASE("p=proc {|a,b|a-b}; p.call(7,2); class Integer; def -(x); 31; end; end; p.call(7,2)==31")
FAST_CASE("p=proc {|a,b|a<b}; p.call(1,2); class Integer; def <(x); 31; end; end; p.call(1,2)==31")
FAST_CASE("p=proc {|a,b|a+b}; p.call(1,2); class Integer; private('+'); end; a=begin; p.call(1,2); false; rescue NoMethodError; true; end; a && 1.send('+',2)==3")
FAST_CASE("p=proc {|a,b|a+b}; p.call(1,2); class Integer; protected('+'); end; begin; p.call(1,2); false; rescue NoMethodError; true; end")
FAST_CASE("p=proc {|a,b|a+b}; p.call(1,2); class Integer; undef_method('+'); def method_missing(n,x); 31; end; end; p.call(1,2)==31")
FAST_CASE("p=proc {|a,b|a+b}; p.call(1,2); module FastPrefix; def +(x); 31; end; end; Integer.prepend(FastPrefix); p.call(1,2)==31")
FAST_CASE("p=proc {|a,b|a+b}; p.call(1,2); class Convert; def coerce(x); guard_counter(1); [7,11]; end; end; p.call(1,Convert.new)==18 && guard_counter(0)==1")
FAST_CASE("p=proc {|a,b|a<b}; p.call(1,2); class Convert; def coerce(x); guard_counter(1); [7,11]; end; end; p.call(1,Convert.new) && guard_counter(0)==1")
FAST_CASE("p=proc {|a,b|a==b}; p.call(1,2); class Convert; def ==(x); guard_counter(1); true; end; end; p.call(1,Convert.new) && guard_counter(0)==1")
FAST_CASE("def fast_sum(a,b,**kw); a.send('+',b,**kw); end; fast_sum(1,2)==3 && fast_sum(1,2,**{})==3 && (begin; fast_sum(1,2,k:4); false; rescue ArgumentError; true; end)")
FAST_CASE("n=0; p=proc {|a,b,&block|a.send('+',b,&block)}; p.call(1,2){n=n+1}==3 && n==0")
FAST_CASE("p=proc {|a,b|a+b}; p.call(1,2); n=0; p.call(n=n+1,4611686018427387903)==4611686018427387904 && n==1")
FAST_CASE("class Sum; def value(x=Fiber.yield(7),k:3); x+k; end; end; o=Sum.new; o.value(2); f=Fiber.new {begin; o.value; ensure; guard_counter(1); end}; a=f.resume; gc; a==7 && f.resume(11)==14 && guard_counter(0)==1")
FAST_CASE("n=1; b=binding; p=proc {n+2}; p.call; b.eval('n=40'); gc; p.call==42")
FAST_CASE("class Integer; protected('+'); def fast_sum(x); self+x; end; end; p=proc {|a,b|a+b}; [1,2,3].each {1.fast_sum(2)}; 1.fast_sum(2)==3 && (begin; p.call(1,2); false; rescue NoMethodError; true; end)")
FAST_CASE("module FastPrefix; def +(x); super(x); end; alias saved +; end; Integer.prepend(FastPrefix); 1+2; module FastPrefix; def +(x); 31; end; end; 1.saved(2)==3 && 1+2==31")
FAST_CASE("class KW; def to_hash(); guard_counter(1); {}; end; end; p=proc {|a,b|a.send('+',b,**KW.new)}; p.call(1,2)==3 && guard_counter(0)==1")
FAST_CASE("p=proc {|a,b|a-b}; p.call(3,1); n=0; a=p.call(-4611686018427387904,n=n+1); a==-4611686018427387905 && n==1 && 1.send('===',1)")
FAST_CASE("p=proc {|a,b|a*b}; a=p.call(3,2); b=p.call(3,2); edge=p.call(4611686018427387903,2); class Integer; def *(x); guard_counter(1); 31; end; end; a==6 && b==6 && edge==9223372036854775806 && p.call(3,2)==31 && guard_counter(0)==1")
FAST_CASE("p=proc {|a,b|a*b}; hi=4294967297; p.call(hi,3)==12884901891 && p.call(3,-hi)==-12884901891 && "
          "p.call(hi,hi)==(1<<64)+(1<<33)+1 && p.call(hi,1073741823)==4611686015206162431 && "
          "p.call(hi,1073741824)==4611686019501129728 && p.call(-2147483648,2147483648)==-4611686018427387904 && "
          "p.call(2147483648,2147483648)==4611686018427387904")
FAST_CASE("p=proc {|a,b|a%b}; a=p.call(-5,3); b=p.call(5,-3); n=0; zero=(begin; p.call(4,1-(n=n+1)); false; rescue ZeroDivisionError; true; end); a==1 && b==-1 && zero && n==1")
FAST_CASE("p=proc {|a,b|a/b}; quotients=[p.call(11,4),p.call(-11,4),p.call(11,-4),p.call(-11,-4),p.call(12,-4)]; "
          "promoted=p.call(-4611686018427387904,-1); n=0; "
          "zero=(begin; p.call(4,1-(n=n+1)); false; rescue ZeroDivisionError; true; end); "
          "class Integer; alias_method(:old_division,'/'); def /(n); 31; end; end; "
          "quotients==[2,-3,-3,2,-3] && promoted==4611686018427387904 && zero && n==1 && "
          "p.call(11,4)==31 && 11.old_division(-4)==-3")
FAST_CASE("class FastParent; def value(x); x+1; end; end; "
          "class FastChild < FastParent; def value(x,&body); b=binding; [super(x),b.eval('x'),yield(x)]; end; end; "
          "o=FastChild.new; callback=->(x) { x*2 }; invoke=proc {|x| o.value(x,&callback)}; "
          "invoke.call(3); warm=invoke.call(7); gc; after_gc=invoke.call(9); "
          "class FastParent; def value(x); x+2; end; end; "
          "warm==[8,7,14] && after_gc==[10,9,18] && invoke.call(9)==[11,9,18]")
FAST_CASE("h={'a'=>1}; get=proc {|m,k| m[k]}; set=proc {|m,k,v| m[k]=v}; "
          "set.call(h,'b',2); a=get.call(h,'a'); b=get.call(h,'b'); "
          "sk='a'; def sk.hash; guard_counter(1); 7; end; miss=get.call(h,sk); "
          "class String; def hash; guard_counter(1); 1; end; end; "
          "set.call(h,'c',3); c=get.call(h,'c'); "
          "class String; def eql?(o); guard_counter(1); true; end; end; "
          "d=get.call(h,'zzz'); "
          "a==1 && b==2 && miss==nil && c==3 && d==3 && guard_counter(0)>=4")
FAST_CASE("h={}; get=proc {|m,k| m[k]}; a=get.call(h,'x'); "
          "class SubHash < Hash; def default(k); guard_counter(1); 17; end; end; "
          "sh=SubHash.new; b=get.call(sh,'x'); "
          "dp=Hash.new {|m,k| guard_counter(1); 19}; c=get.call(dp,'x'); "
          "class Hash; def default(k=nil); guard_counter(1); 23; end; end; "
          "d=get.call(h,'x'); a==nil && b==17 && c==19 && d==23 && guard_counter(0)==3")
FAST_CASE("h={1=>10}; get=proc {|m,k| m[k]}; set=proc {|m,k,v| m[k]=v}; "
          "set.call(h,2,20); a=get.call(h,1); b=get.call(h,2); "
          "class Integer; def hash; guard_counter(1); 5; end; end; "
          "set.call(h,3,30); c=get.call(h,3); "
          "class Integer; def eql?(o); guard_counter(1); true; end; end; "
          "d=get.call(h,99); a==10 && b==20 && c==30 && d==30 && guard_counter(0)>=4")
FAST_CASE("ne=proc {|x,y| x!=y}; a=[ne.call(nil,nil),ne.call(nil,1),ne.call(1,1),ne.call(1,2),ne.call(1,nil)]; "
          "class NilClass; def ==(o); guard_counter(1); true; end; end; "
          "b=ne.call(nil,1); "
          "class Integer; def ==(o); guard_counter(1); true; end; end; "
          "c=[ne.call(1,2),ne.call(1,nil)]; "
          "a==[false,true,false,true,true] && b==false && c==[false,false] && guard_counter(0)==3")
FAST_CASE("a=[]; push=proc {|x,v| x.push(v)}; app=proc {|x,v| x<<v}; at=proc {|x,i| x[i]}; len=proc {|x| x.length}; "
          "push.call(a,10); app.call(a,20); push.call(a,30); "
          "r=[at.call(a,0),at.call(a,-1),at.call(a,5),len.call(a)]; "
          "class Idx; def to_int; guard_counter(1); 1; end; end; "
          "conv=at.call(a,Idx.new); "
          "class Array; def [](i); guard_counter(1); 99; end; end; "
          "r==[10,30,nil,3] && conv==20 && at.call(a,0)==99 && guard_counter(0)==2")
FAST_CASE("cat=proc {|x,y| x+y}; sz=proc {|x| x.bytesize}; "
          "a=cat.call('ab','cd'); b=sz.call(a); "
          "class StrLike; def to_str; guard_counter(1); '!'; end; end; "
          "c=cat.call('hi',StrLike.new); "
          "class String; def +(o); guard_counter(1); 'over'; end; end; "
          "d=cat.call('ab','cd'); "
          "h={'k'=>1}; err=false; h.each {|k,v| begin; h['new']=2; rescue RuntimeError; err=true; end}; "
          "a=='abcd' && b==4 && c=='hi!' && d=='over' && err && guard_counter(0)==2")
FAST_CASE("def span_yield(n); i=0; s=0; while i<n; s=s+yield(i); i=i+1; end; s; end; "
          "fn=->(x) { x*3+1 }; pr=proc {|a,b| if a; if b; a+b; else; a*10; end; else; -1; end}; "
          "a=span_yield(5) {|v| fn.call(v) + fn[v] + fn.yield(v)}; "
          "b=[pr.call, pr.call(4), pr.call(4,5), pr.call(4,5,6), pr.call([7,8])]; "
          "err=(begin; fn.call(1,2); false; rescue ArgumentError; true; end); "
          "brk=span_yield(5) {|v| break 77 if v==3; v}; "
          "nxt=span_yield(4) {|v| next 100 if v==2; v}; "
          "lret=->(x) { return x+9 if x>0; 0 }.call(5); "
          "lbrk=->(x) { break x+8 if x>0; 0 }.call(5); "
          "a==105 && b==[-1,40,9,9,15] && err && brk==77 && nxt==104 && lret==14 && lbrk==13")
FAST_CASE("class PairLike; def to_ary; guard_counter(1); [11,22]; end; end; "
          "def feed_one(v); yield(v); end; def feed_two(a,b); yield(a,b); end; "
          "x=feed_two(3,4) {|a,b| a*10+b}; y=feed_one(PairLike.new) {|a,b| a+b}; "
          "def invoke_proc(fn,v); fn.call(v); end; "
          "fn=->(v) { b=binding; b.eval('v=v+40'); v }; z=[invoke_proc(fn,2), invoke_proc(fn,5)]; "
          "def fn.call(v); guard_counter(1); 999; end; over=invoke_proc(fn,2); "
          "class Proc; def call(v); guard_counter(1); 888; end; end; "
          "fn2=->(v) { v+1 }; over2=invoke_proc(fn2,2); "
          "x==34 && y==33 && z==[42,45] && over==999 && over2==888 && guard_counter(0)==3")
FAST_CASE("def pass_block(v,&b); yield(v); end; def forward(v,&b); pass_block(v,&b); 0; end; "
          "def invoke(f,v); f.call(v); end; "
          "fn=proc {|v,&b| [v,b]}; f=->(x) { Fiber.yield(x); x }; "
          "a=invoke(fn,3); b=fn.call(5,6); c=fn.call; d=fn.call(7) {8}; "
          "task=Fiber.new { invoke(f,'alive') }; first=task.resume; gc; last=task.resume; "
          "i=0; sum=0; while i<4; sum=sum+forward(i) {|v| break v+1}; i=i+1; end; "
          "a==[3,nil] && b==[5,nil] && c==[nil,nil] && d[1].call==8 && "
          "first=='alive' && last==first && sum==10")
FAST_CASE("def eq_nil(v); v==nil; end; def ne_nil(v); v!=nil; end; "
          "a=eq_nil(1); b=ne_nil(1); class NilClass; def ==(o); guard_counter(1); true; end; end; "
          "a==false && b && eq_nil(1) && ne_nil(1)==false && guard_counter(0)==2")
FAST_CASE("def update(a,i,v); a[i]=v; end; a=[1,2]; update(a,-1,7); update(a,0,6); "
          "class Idx; def to_int; guard_counter(1); 1; end; end; update(a,Idx.new,9); update(a,4,11); "
          "err=begin; update(a,-9,3); false; rescue IndexError; true; end; "
          "a.push(4,5,6); b=a.pop; a.push(1,2,3,4); gc; "
          "err && a==[6,9,nil,nil,11,4,5,1,2,3,4] && b==6 && guard_counter(0)==1")
FAST_CASE("def take(h,k); h.delete(k); end; h=Hash.new {|m,k| guard_counter(1); 88}; "
          "h[:a]=nil; h[:b]='yes'; h[3]=99; x=h.has_key?(:a) && h.include?(:b) && h.key?(3); "
          "y=take(h,:z); r=take(h,:b); gc; z=h.delete(:gone){|k|guard_counter(1); 7}; "
          "h.each {|k,v| take(h,k)}; x && y==nil && r=='yes' && z==7 && h.empty? && h.size==0 && guard_counter(0)==1")
FAST_CASE("def present(h,k); h.key?(k); end; h={'abc'=>1}; a=present(h,'abc'); "
          "class String; def hash; guard_counter(1); 42; end; end; h['xyz']=7; b=present(h,'xyz'); "
          "class Hash; def key?(k); guard_counter(1); 8; end; end; c=present(h,'xyz'); "
          "a && b && c==8 && guard_counter(0)==3")
FAST_CASE("def calc(x,y); x+y; end; def cmp(x,y); x<=>y; end; "
          "class Operand; def coerce(x); guard_counter(1); [3.0,4.0]; end; end; "
          "a=calc(1.5,2); b=calc(1.5,Operand.new); n=0.0/0.0; inf=1.0/0.0; "
          "err=begin; inf.to_i; false; rescue FloatDomainError; true; end; "
          "big=9007199254740993; lower=9007199254740992.0; "
          "class Float; def +(y); guard_counter(1); 9; end; end; "
          "a==3.5 && b==7.0 && calc(1.5,2)==9 && guard_counter(0)==2 && err && "
          "n.nan? && cmp(n,1.0)==nil && cmp(big,lower)==1 && cmp(lower,big)==-1 && big>lower && "
          "inf.infinite? ==1 && (-1.25).abs==1.25 && (-0.0).zero? && (-1.75).to_i==-1")
FAST_CASE("def shift(x,n); x<<n; end; x=-4611686018427387904; "
          "shift(3,2)==12 && shift(1,62)==4611686018427387904 && shift(-1,62)==x && "
          "shift(-5,-1)==-3 && shift(-1,-100)==-1 && (1>>100)==0 && (2>>-3)==16 && "
          "(x & -1)==x && (x | 3)==-4611686018427387901 && (x ^ -1)==4611686018427387903 && -x==4611686018427387904")
FAST_CASE("def what(x); x.class; end; o=Object.new; a=what(o); def o.some; 1; end; "
          "p=->(n) {n}; r=3...7; str=:abc.to_s; gc; "
          "a==Object && what(o)==Object && p.lambda? && p.to_proc.call(9)==9 && "
          "r.begin==3 && r.end==7 && r.exclude_end? && str=='abc' && str.frozen? ==false && "
          "''.empty? && 3.frozen? && ('x'==='x')")
FAST_CASE("def read(v); v.empty?; end; a=read([]); b=read([1]); "
          "class Array; alias original empty?; def empty?; 8; end; end; "
          "err=begin; [1].original(1); false; rescue ArgumentError; true; end; "
          "a && b==false && read([1])==8 && [].original && err")
FAST_CASE("x=3; a=x+(x=10); m=proc {x=40; 5}; b=x+m.call; "
          "p=proc {|v| v}; d=p.call(x)+(x=7); a==13 && b==15 && d==47 && x==7")
FAST_CASE("def live(x,y); view=binding; view.eval('x=11; y=3'); "
          "i=0; while i<4; x=x+2; y=x+y; i=i+1; end; gc; "
          "[x,y,view.eval('x+y')]; end; live(0,0)==[19,67,86]")
FAST_CASE("class Object; alias keep_frame binding; end; "
          "def observe(n); ref=keep_frame; n=n+1; ref.eval('n=n+2'); gc; [n,ref.eval('n')]; end; "
          "observe(39)==[42,42] && observe(0)==[3,3]")
FAST_CASE("def change(x); x.eval('v=90'); 17; end; "
          "def post; v=3; get=proc {binding}; v=change(get.call); gc; v; end; post==17")
FAST_CASE("x=5; b=binding; p=proc {|v| Fiber.yield(v); v+1}; "
          "f=Fiber.new { n=3; k=binding; n=p.call(n); [n,k.eval('n')] }; "
          "v=f.resume; gc; v==3 && f.resume==[4,4] && b.eval('t=8; t=t+1; t')==9")
FAST_CASE("def bump; raise 'bad'; end; x=5; b=binding; begin; x=bump; rescue RuntimeError; end; "
          "x==5 && b.eval('x')==5")
FAST_CASE("def loop_cells; i=0; run=true; b=binding; while run; i=i+1; "
          "if i==3; b.eval('run=false'); end; break if i>4; end; [i,run]; end; "
          "loop_cells==[3,false]")
FAST_CASE("x=8; v=binding; if x; x=x+1; end; if false; guard_counter(1); else; guard_counter(1); end; "
          "v.eval('x')==9 && guard_counter(0)==1")
FAST_CASE("class Built; def initialize(x); @x=x; return 99; end; def read; @x; end; end; "
          "def build(k,x); k.new(x); end; a=build(Built,1); b=build(Built,2); "
          "class Other < Built; def initialize(x); super(x+5); 77; end; end; "
          "c=build(Other,3); d=build(Other,4); e=build(Built,5); "
          "class Built; def initialize(x); @x=x*2; end; end; f=build(Built,6); g=build(Built,7); "
          "def Built.new(x); guard_counter(1); x; end; "
          "[a.read,b.read,c.read,d.read,e.read,f.read,g.read,build(Built,8)]==[1,2,8,9,5,12,14,8] && guard_counter(0)==1")
FAST_CASE("class BuildCell; def initialize(x); @b=binding; return x; end; def read; @b.eval('x'); end; end; "
          "def build(x); BuildCell.new(x); end; build(0); obj=build('keep'); gc; "
          "a=begin; BuildCell.new; false; rescue ArgumentError; true; end; "
          "class BuildCell; def initialize(x); raise 'fail' if x==2; end; end; "
          "b=build(1); err=begin; b=build(2); false; rescue RuntimeError; true; end; "
          "obj.read=='keep' && a && err && b.class==BuildCell")
FAST_CASE("class Paused; def initialize(x); @x=Fiber.yield(x) if x>0; 0; end; def read; @x; end; end; "
          "def make(x); Paused.new(x); end; make(0); f=Fiber.new {make(7)}; "
          "v=f.resume; gc; r=f.resume('ok'); v==7 && r.read=='ok'")
FAST_CASE("class Packet; def initialize(x,&b); @n=x; yield(x) if b; end; def read; @n; end; end; "
          "def packet(x); Packet.new(x); end; packet(0); p=packet(3); "
          "q=Packet.new(4) {|n| break n+1}; class Packet; def initialize(k:); @n=k; end; end; "
          "a=Packet.new(k:6); b=Packet.new(k:7); [p.read,q,a.read,b.read]==[3,5,6,7]")
FAST_CASE("def fresh(k); k.new; end; a=fresh(Object); b=fresh(Object); "
          "h=fresh(Hash); v=fresh(Hash); h[:a]=1; a!=b && h[:a]==1 && v.empty? && "
          "(begin; fresh(Integer); false; rescue TypeError; true; end)")
FAST_CASE("def pair(a,b,&p); if p; yield(a,b); else; a-b; end; end; "
          "def relay(x,y,&p); pair(x,y,&p); end; "
          "x=8; ref=binding; sum=proc {|a,b| a+b}; "
          "a=relay(x,x=3,&sum); b=relay(x,x=2,&nil); "
          "c=relay(x,ref.eval('x=40'),&sum); d=relay(4,5){|i,j| break i*j}; "
          "[a,b,c,d,x]==[11,1,42,20,40]")
FAST_CASE("class Deferred; def to_proc; guard_counter(1); Fiber.yield(9); proc {|a,b| a*10+b}; end; end; "
          "class BadProc; def to_proc; guard_counter(1); nil; end; end; "
          "def invoke(a,b); yield(a,b); end; def relay(p); invoke(4,2,&p); end; "
          "relay(proc {|i,j| i+j}); f=Fiber.new {relay(Deferred.new)}; n=f.resume; gc; v=f.resume; "
          "bad=begin; relay(BadProc.new); false; rescue TypeError; true; end; "
          "n==9 && v==42 && bad && guard_counter(0)==2")
FAST_CASE("def choose(x); if x<0; 9; elsif x>0; if x==1; guard_counter(1); x; else; 42; end; end; end; "
          "def keep(x); begin; if x; 5; else; 7; end; ensure; guard_counter(1); end; end; "
          "[choose(-1),choose(0),choose(1),choose(3),keep(true),keep(false)]==[9,nil,1,42,5,7] && guard_counter(0)==3")
FAST_CASE("class OuterText; class Inner; end; end; a='ab'; i=0; while i<8; a=a+a; i=i+1; end; "
          "b=a+'!'; h={a=>17,b=>25}; gc; OuterText::Inner.name=='OuterText::Inner' && "
          "a.bytesize==512 && b.bytesize==513 && h[a]+h[b]==42 && h.keys[0].frozen? && h.keys[1].frozen?")
FAST_CASE("def take(a,close); x=nil; if close; b=binding; end; x=a.pop; "
          "if close; b.eval('x'); else; x; end; end; "
          "a=['old','new']; take(a,false)=='new' && take(a,true)=='old' && a.empty?")
REENTRY_CASE("p=proc {|a,b|a+b}; p.call(1,2); warm=p.call(1,2); n=p.call(1,fast_replace()); warm==3 && n==31 && guard_counter(0)==0")
FAST_CASE("def text; 'abc'; end; a=text; b=text; keys={}.compare_by_identity; keys[a]=1; keys[b]=2; "
          "a==b && a.equal?(a) && a.equal?(b)==false && a.equal?('abc')==false && "
          "a.frozen? ==false && b.frozen? ==false && keys.size==2 && keys[text]==nil")
FAST_CASE("class String; def mark(n); @n=n; end; def mark_value; @n; end; end; "
          "fn=-> { 'keep' }; a=fn.call; a.mark(42); gc; b=fn.call; "
          "a.mark_value==42 && b.mark_value==nil && b.frozen? ==false")
FAST_CASE("def put(h,v); h['name']=v; end; def get(h); h['name']; end; "
          "normal={}; put(normal,1); put(normal,2); get(normal); get(normal); "
          "h={}.compare_by_identity; put(h,3); put(h,4); "
          "h.size==2 && get(h)==nil && h.keys[0].frozen? ==false && h.keys[1].frozen? ==false && "
          "get(normal)==2 && normal.keys[0].frozen?")
FAST_CASE("def get(h); h['missing']; end; normal={}; get(normal); get(normal); "
          "seen={}.compare_by_identity; m=Hash.new {|h,k| seen[k]=1; k}; "
          "a=get(m); b=get(m); gc; c=get(m); seen.size==3 && a.frozen? ==false && b.frozen? ==false && c.frozen? ==false")
FAST_CASE("def get(h); h['x']; end; h={'x'=>1}; get(h); get(h); "
          "class Hash; def [](k); guard_counter(1); k; end; end; "
          "a=get(h); b=get(h); seen={}.compare_by_identity; seen[a]=1; seen[b]=2; "
          "seen.size==2 && a.frozen? ==false && b.frozen? ==false && guard_counter(0)==2")
FAST_CASE("def add(x); x+'suffix'; end; add('a'); add('b'); "
          "class String; def +(k); guard_counter(1); k; end; end; "
          "a=add('x'); b=add('y'); seen={}.compare_by_identity; seen[a]=1; seen[b]=2; "
          "seen.size==2 && a.frozen? ==false && b.frozen? ==false && guard_counter(0)==2")
FAST_CASE("h={}; a=(h[(x='abc')]=1); b={(y='def')=>2}; "
          "a==1 && x.frozen? ==false && y.frozen? ==false && h.keys[0].frozen? && b.keys[0].frozen?")
FAST_CASE("def key; {'name'=>42}.keys[0]; end; def put(h); h['name']=1; end; "
          "seen={}.compare_by_identity; a=key; seen[a]=1; gc; h={}; j={}; put(h); put(j); "
          "seen[key]=2; seen[{'name'=>2}.keys[0]]=3; seen[h.keys[0]]=4; seen[j.keys[0]]=5; "
          "err=begin; a.singleton_class; false; rescue TypeError; true; end; "
          "seen.size==1 && seen[a]==5 && a.frozen? && err")
FAST_CASE("def save(h,fn); h['k']=fn.call; end; fn=-> { 1 }; h={}; save(h,fn); save(h,fn); "
          "class Hash; def change; def self.[]=(k,v); guard_counter(1); @key=k; end; end; "
          "def key; @key; end; end; "
          "rhs=-> { guard_counter(1); h.change; 42 }; result=save(h,rhs); a=h.key; "
          "save(h,fn); b=h.key; ids={}.compare_by_identity; ids[a]=1; ids[b]=1; "
          "a.frozen? ==false && b.frozen? ==false && result==42 && ids.size==2 && guard_counter(0)==3")
FAST_CASE("def keep(a); a.push('abc'); end; a=[]; keep(a); keep(a); keep(a); "
          "h={}.compare_by_identity; a.each {|v| h[v]=1}; "
          "f=Fiber.new {2.times { Fiber.yield('abc') }}; h[f.resume]=1; gc; h[f.resume]=1; "
          "h.size==5 && a[0].frozen? ==false && a[2].frozen? ==false")
FAST_CASE("# frozen_string_literal: true\n"
          "def text; 'abc'; end; def dynamic; \"a#{'b'}c\"; end; "
          "a=text; b=text; keys={}.compare_by_identity; keys[a]=1; keys[b]=2; keys['abc']=3; "
          "keys[{'abc'=>7}.keys[0]]=4; keys[dynamic]=5; keys[dynamic]=6; "
          "a.frozen? && a.equal?(b) && a.equal?('abc') && dynamic.equal?(dynamic)==false && "
          "dynamic.frozen? ==false && keys.size==3 && keys[a]==4")
FAST_CASE("#!/usr/bin/env ruby\n# -*- encoding: utf-8; frozen-string-literal: TRUE -*-\n"
          "s='abc'; s.frozen? && eval(\"'abc'\").frozen? ==false")
FAST_CASE("# frozen_string_literal: true\n# frozen_string_literal: false\n"
          "x=1\n# frozen_string_literal: true\n'abc'.frozen? ==false")
FAST_CASE("def put(h); h['abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz"
          "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz"
          "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz"
          "abcdefghijklmnopqrstuvwxyz']=1; end; "
          "a={}; b={}; put(a); gc; put(b); ids={}.compare_by_identity; "
          "ids[a.keys[0]]=1; ids[b.keys[0]]=2; ids.size==1 && b.keys[0].bytesize==260")
FAST_CASE("def join(x,y); x+':'+y+'!'; end; a='a'; b='b'; x=join(a,b); y=join(a,b); z=join(a,b); "
          "keys={}.compare_by_identity; keys[x]=1; keys[y]=2; keys[z]=3; "
          "a=='a' && b=='b' && x=='a:b!' && y==x && z==x && keys.size==3 && z.frozen? ==false")
FAST_CASE("def join(x,y); saved=nil; z=(saved=x+':')+y; h={}; t=(h[0]=x+':')+y; [saved,h[0],z,t]; end; "
          "join('a','b'); join('x','y'); gc; join('s','t')==['s:','s:','s:t','s:t']")
FAST_CASE("def join(x,p); x+':'+p.call; end; p=-> {'z'}; join('a',p); join('b',p); "
          "f=Fiber.new {join('c',-> {Fiber.yield(7); 'd'})}; n=f.resume; gc; "
          "class String; def +(arg); guard_counter(1); self; end; end; "
          "a=f.resume; n==7 && a=='c:' && a.frozen? ==false && guard_counter(0)==1")
FAST_CASE("class String; alias_method(:saved_plus,'+'); end; "
          "class Source; def initialize(s); @s=s; end; def +(o); @s; end; end; "
          "def join(x,p); x+':'+p.call; end; p=-> {'z'}; join('a',p); join('b',p); "
          "saved=join('c',-> {eval(\"class String; def +(o); self; end; end\"); 'x'}); "
          "class String; alias_method('+',:saved_plus); end; "
          "v=Source.new(saved); join('d',p); join('e',p); a=join(v,p); b=join(v,p); "
          "a=='c:z' && b==a && saved=='c:' && a.equal?(saved)==false && a.equal?(b)==false")
FAST_CASE("class Source; def initialize(s); @s=s; end; def +(a); guard_counter(1); @s; end; end; "
          "def join(x,y); x+':'+y; end; join('a','b'); join('c','d'); "
          "src='held'; obj=Source.new(src); a=join(obj,'a'); b=join(obj,'b'); "
          "src=='held' && a=='helda' && b=='heldb' && guard_counter(0)==2")
FAST_CASE("class TextPart; def to_str; guard_counter(1); Fiber.yield(7); 'tail'; end; end; "
          "def join(x,y); x+':'+y; end; join('a','b'); join('c','d'); "
          "f=Fiber.new {join('held',TextPart.new)}; n=f.resume; gc; "
          "n==7 && f.resume=='held:tail' && guard_counter(0)==1")
FAST_CASE("def lookup(h); h['a']['b']; end; h={'a'=>{'b'=>42}}; lookup(h); lookup(h); gc; "
          "seen={}.compare_by_identity; h['a']=Hash.new {|t,k| seen[k]=1; k}; "
          "a=lookup(h); b=lookup(h); a=='b' && b=='b' && seen.size==2 && b.frozen? ==false")
FAST_CASE("def give(x); view=binding; view.eval('x=x+1'); a=yield(x); "
          "view.eval('x=x+2'); [a,yield(x),x]; end; "
          "give(1) {|n| n*2}; give(2) {|n| n*2}; give(3) {|n| gc; n*2}==[8,12,6]")
FAST_CASE("def pair(x); view=binding; view.eval('x=[11,22]'); yield(x); end; "
          "def nested(x); view=binding; view.eval('x=9'); yield(x); end; "
          "pair(0) {|a,b| a+b}; a=pair(1) {|a,b| a*10+b}; "
          "f=Fiber.new {nested(5) {|n| Fiber.yield(n); n+3}}; b=f.resume; gc; "
          "a==132 && b==9 && f.resume==12")
FAST_CASE("class Step; def initialize(v); write(v); end; def write(v); @v=v; end; "
          "def read; @v; end; def total(other); read+other.read+read; end; "
          "def later; -> {read+read}; end; end; "
          "a=Step.new(3); b=Step.new(7); c=Step.new(11); a.total(b); b.total(c); "
          "fn=c.later; gc; a.total(c)==17 && b.total(a)==17 && fn.call==22")
FAST_CASE("def when_true(x); if x; 7; end; end; def run(x); yield(x); end; "
          "a=when_true(true); b=when_true(false); i=0; "
          "c=run(4) {|v| i=i+1; n=if i==1; v; end; redo if i==1; n}; "
          "a==7 && b==nil && i==2 && c==nil")
FAST_CASE("def take(x,fail); dst=1; view=binding; "
          "cb=proc {|v| view.eval('x=91; dst=71'); gc; raise('stop') if fail; v+3}; "
          "begin; dst=cb.call(x); 0; rescue RuntimeError; 0; end; [dst,x]; end; "
          "take(4,false); take(7,false)==[10,91] && take(8,true)==[71,91]")
FAST_CASE("def put(x); view=binding; h=Hash.new {|t,k| view.eval('x=29'); Fiber.yield(k); k+1}; "
          "x=h[x]; x; end; f=Fiber.new {put(8)}; a=f.resume; gc; a==8 && f.resume==9")
FAST_CASE("def combine(a,b); view=binding; a=a+':'+b; b=a+b; [a,b]; end; "
          "combine('a','b'); combine('c','d'); combine('e','f')==['e:f','e:ff']")
FAST_CASE("def work(x,y); view=binding; i=0; while i<4; x=x+y; y=y+x; i=i+1; end; "
          "[x,y,view.eval('x'),view.eval('y')]; end; work(1,1)==[34,55,34,55]")
FAST_CASE("class BadBlock; def initialize(v); @v=v; end; def to_proc; @v.eval('b=nil'); nil; end; end; "
          "class PauseBlock; def to_proc; Fiber.yield(9); ->(n){n+4}; end; end; "
          "def call_blk(x,&b); if b; yield(x); else; -1; end; end; "
          "def fwd(x,b); view=binding; begin; call_blk(x,&b); rescue TypeError; :type; end; end; "
          "def fwd_mut(x); view=binding; b=BadBlock.new(view); begin; call_blk(x,&b); rescue TypeError; :type; end; end; "
          "def fwd_pause(x,b); call_blk(x,&b); end; "
          "f=Fiber.new { fwd_pause(5,PauseBlock.new) }; y=f.resume; gc; "
          "fwd(3,nil)==-1 && fwd(3,->(n){n*2})==6 && fwd_mut(3)==:type && y==9 && f.resume==9")
FAST_CASE("class CellIvar; def initialize(x,y); view=binding; view.eval('x=x+10; y=y+20'); "
          "@x=x; @y=y; @k=7; end; def sum; @x+@y+@k; end; end; "
          "CellIvar.new(1,2).sum==40 && CellIvar.new(3,4).sum==44")
FAST_CASE("module ConstMix; class Box; def v; 41; end; end; end; "
          "class ConstBase; class Box; def v; 11; end; end; end; "
          "class ConstSub < ConstBase; def self.pick; Box.new.v; end; end; "
          "a=ConstSub.pick; b=ConstSub.pick; "
          "class ConstSub; include ConstMix; end; "
          "c=ConstSub.pick; a==11 && b==11 && c==41")
FAST_CASE("def run_set_get; v=1; total=0; fn=proc {|s| v=(v*5+s+3)%97; if v<50; total=total+v; else; total=total+v*2; end}; "
          "i=0; while i<8; fn.call(i); i=i+1; end; [v,total]; end; "
          "def run_set_get_bind; v=1; view=binding; fn=proc {|s| v=v+s; if v<10; view.eval('v=v+100'); else; v; end}; "
          "[fn.call(2),fn.call(3),v]; end; "
          "run_set_get()==[2,583] && run_set_get_bind()==[103,106,106]")
FAST_CASE("def qops(x,y); a=x+y; b=x-y; c=x<y; [a,b,c]; end; "
          "r1=qops(10,3); r2=qops(10,3); r3=qops(1.5,0.5); "
          "class Integer; def -(o); 999; end; end; "
          "r4=qops(10,3); r5=qops(10,3); "
          "r1==[13,7,false] && r2==r1 && r3==[2.0,1.0,false] && r4==[13,999,false] && r5==r4")
FAST_CASE("def span(lo,hi,&b); if hi-lo>1; m=lo+(hi-lo)/2; span(lo,m,&b); span(m,hi,&b); "
          "elsif lo<hi; yield(lo); end; end; "
          "def keep_blk(x,&b); [x,b]; end; "
          "def ret_test; acc=0; span(0,6) {|i| acc=acc+i; return acc if i==3}; -1; end; "
          "def brk_test; acc=0; v=span(0,6) {|i| acc=acc+i; break acc*10 if i==3; next i if i==1; i}; [acc,v]; end; "
          "def bind_test; x=1; y=2; span(0,4) {|i| if i==2; e=binding; e.eval('x=x+100; y=y+200'); else; x=x+i; end}; [x,y]; end; "
          "def fib_test; s=0; f=Fiber.new { span(0,3) {|i| s=s+Fiber.yield(i)+i} }; "
          "a=f.resume; gc; b=f.resume(10); c=f.resume(20); f.resume(30); [a,b,c,s]; end; "
          "def esc_test; z=7; pair=keep_blk(1) {|n| z=z+n; z}; [pair[0],pair[1].call(5),z]; end; "
          "def nested_test; outer=0; span(0,3) {|i| inner=i*10; span(0,3) {|j| inner=inner+j; outer=outer+inner}}; outer; end; "
          "ret_test()==6 && brk_test()==[6,60] && bind_test()==[105,202] && "
          "fib_test()==[0,1,2,63] && esc_test()==[1,12,12] && nested_test()==102")
FAST_CASE("class QPolyA; def val(x); x+1; end; end; class QPolyB; def val(x); x*10; end; end; "
          "def qrun(arr,h,s,rng,f,p,objs); "
          "a=[arr[0], arr[-1], arr.length, arr.empty?, arr.pop]; arr.push(9,10); arr << 11; arr[0]=77; "
          "b=[s.bytesize, s=='ok', s+'!', rng.begin, rng.end, rng.exclude_end?]; "
          "c=[h.size, h.key?(:k), h[:k], h[:z]!=nil, h[:z]==nil, (arr.empty?==false)]; h[:m]=3; "
          "d=[f.to_f*1.5-1.0, (-2.5).abs, 3.9.to_i, p.call(4)]; "
          "e=objs.map {|o| o.val(3)}; [a,arr,b,c,h[:m],d,e]; end; "
          "p=->(v){v+2}; r1=qrun([1,2],{:k=>5},'ok',1...4,4,p,[QPolyA.new,QPolyB.new]); "
          "r2=qrun([1,2],{:k=>5},'ok',1...4,4,p,[QPolyA.new,QPolyB.new]); "
          "gc; r3=qrun([1,2],{:k=>5},'ok',1...4,4,p,[QPolyA.new,QPolyB.new]); "
          "s1='ok'; class << s1; def bytesize; 999; end; end; "
          "r4=qrun([1,2],{:k=>5},s1,1...4,4,p,[QPolyA.new,QPolyB.new]); "
          "class QPolyA; def val(x); x+100; end; end; "
          "r5=qrun([1,2],{:k=>5},'ok',1...4,4,p,[QPolyA.new,QPolyB.new]); "
          "r1==r2 && r2==r3 && r4[2][0]==999 && r5[6]==[103,30] && r1[0]==[1,2,2,false,2] && r1[1]==[77,9,10,11] && "
          "r1[2]==[2,true,'ok!',1,4,true] && r1[3]==[1,true,5,false,true,true] && r1[5]==[5.0,2.5,3,6]")
FAST_CASE("class QBlockCref; def run(items); h={'k'=>2}; out=[]; s=0; "
          "items.each {|x| h['v']=x+1; out << (x.to_s+':'); s=s+h['k']+h['v']}; [s,out]; end; end; "
          "q=QBlockCref.new; a=q.run([1,2,3]); b=q.run([1,2,3]); gc; c=q.run([1,2,3]); "
          "class Integer; def +(o); 50; end; end; d=q.run([1,2]); "
          "a==[15,['1:','2:','3:']] && b==a && c==a && d==[50,['1:','2:']]")
FAST_CASE("vars=''; i=0; while i<260; vars=vars+\"v#{i}=#{i}; \"; i=i+1; end; "
          "eval(\"def qw16(n); #{vars} s=0; i=0; while i<n; s=s+v259+i; i=i+1; end; s; end\"); "
          "a=qw16(5); b=qw16(5); gc; c=qw16(5); f=qw16(2.5); "
          "class Integer; def +(o); 1000; end; end; d=qw16(3); "
          "a==1305 && b==a && c==a && f==780 && d==1000")
FAST_CASE("class QNewA; def initialize(x); @x=x+1; end; def v; @x; end; end; "
          "class QNewB; def initialize(x); @x=x*10; end; def v; @x; end; end; "
          "def mk(cls,x); cls.new(x).v; end; def mkA(x); QNewA.new(x).v; end; "
          "a=mkA(3); b=mkA(4); gc; c=mkA(5); p1=mk(QNewA,2); p2=mk(QNewB,2); "
          "class QNewA; def initialize(x); @x=x+100; end; end; d=mkA(5); "
          "def QNewA.new(x); 777; end; e=QNewA.new(5); "
          "a==4 && b==5 && c==6 && p1==3 && p2==20 && d==105 && e==777")
FAST_CASE("def run2(&b); yield; end; "
          "def deep_outer; x=10; y=20; view=nil; "
          "run2 { run2 { x=x+y; view=binding if x==30 } }; "
          "run2 { run2 { view.eval('x=x+100') if view; y=y+x } }; [x,y]; end; "
          "s0=''; s7='abcdefg'; s8='abcdefgh'; s260='ab'; i=0; while i<7; s260=s260+s260; i=i+1; end; s260=s260+'abcd'; "
          "s520=s260+s260; u=\"\\xc3\\xa9\"; i=0; while i<7; u=u+u; i=i+1; end; u=u+\"\\xc3\\xa9\"; "
          "h={s0=>1,s7=>2,s8=>3,s260=>4,s520=>5,u=>6}; gc; "
          "deep_outer()==[130,150] && h[s0]==1 && h[s7]==2 && h[s8]==3 && h[s260]==4 && h[s520]==5 && h[u]==6 && "
          "s260.hash==h.keys[3].hash && s520.hash==h.keys[4].hash && u.hash==h.keys[5].hash")
FAST_CASE("def del_one(h,k); h.delete(k); end; h={}; i=0; while i<200; h[i*3]=i; i=i+1; end; "
          "a=del_one(h,0); b=del_one(h,6); c=del_one(h,999); d=h.delete(999) {|k| k+1}; "
          "h[:x]=10; h['s']=20; e=del_one(h,:x); f=del_one(h,'s'); gc; "
          "sh={}; i=0; while i<64; sh[:\"sym#{i}\"]=i; i=i+1; end; "
          "class Hash; def delete(k); guard_counter(1); :hook; end; end; "
          "g=del_one(h,3); "
          "a==0 && b==2 && c==nil && d==1000 && e==10 && f==20 && g==:hook && "
          "h.size==198 && sh[:sym0]==0 && sh[:sym63]==63 && guard_counter(0)==1")
FAST_CASE("def sum_each(a); s=0; r=a.each {|x| s=s+x}; [s,r.equal?(a)]; end; "
          "def fwd_each(a,&b); a.each(&b); end; "
          "def each_ctrl; s=0; a=[1,2,3,4,5]; "
          "v=a.each {|x| next if x==2; break s*10 if x==4; s=s+x}; "
          "rd=0; r=0; [10,20].each {|x| r=r+x; if x==10 && rd==0; rd=1; redo; end}; "
          "mut=[1,2]; ms=0; mut.each {|x| ms=ms+x; mut.push(3) if x==1}; "
          "pairs=0; [[1,2],[3,4]].each {|x,y| pairs=pairs+x*10+y}; "
          "e=[7,8].each; "
          "[v,s,r,ms,pairs,e.next,e.next]; end; "
          "def each_ret; [1,2,3].each {|x| return x*100 if x==2}; -1; end; "
          "def each_fib; s=0; f=Fiber.new { [1,2,3].each {|x| s=s+Fiber.yield(x)} }; "
          "a=f.resume; gc; b=f.resume(10); c=f.resume(20); r=f.resume(30); [a,b,c,s,r]; end; "
          "fs=0; fwd_each([4,5,6]) {|x| fs=fs+x}; "
          "sum_each([])==[0,true] && sum_each([1,2,3,4])==[10,true] && sum_each([5,6])==[11,true] && "
          "each_ctrl()==[40,4,40,6,46,7,8] && each_ret()==200 && each_fib()==[1,2,3,60,[1,2,3]] && fs==15")
FAST_CASE("def prel_test; s=0; 5.times {|i| next if i==1; break if i==4; s=s+i}; "
          "m=[1,2,3].map {|x| x*2}; "
          "rs=0; (1..4).each {|i| rs=rs+i}; "
          "ex=0; (1...4).each {|i| ex=ex+i}; "
          "b=nil; [10,20].map {|x| b=binding if x==20; x+1}; "
          "te=3.times; me=[1,2].map; "
          "f=Fiber.new { [1,2].map {|x| Fiber.yield(x)+x} }; a=f.resume; gc; c=f.resume(10); d=f.resume(20); "
          "[s,m,rs,ex,b.eval('x'),te.size,me.size,a,c,d]; end; "
          "prel_test()==[5,[2,4,6],10,6,20,3,2,1,2,[11,22]]")
FAST_CASE("def iter_core; "
          "t0=0; 0.times {|i| t0=t0+1}; tn=0; (-3).times {|i| tn=tn+1}; "
          "ts=0; 5.times {|i| ts=ts+i}; "
          "r1=[]; (-2..1).each {|i| r1.push(i)}; "
          "r2=[]; (1...1).each {|i| r2.push(i)}; "
          "r3=[]; (0..).each {|i| r3.push(i); break if i==3}; "
          "m0=[].map {|x| x+1}; mp=[[1,2],[3,4]].map {|a,b| a*10+b}; "
          "mg=[1,2]; mr=mg.map {|x| mg.push(3) if x==1; x*2}; "
          "h={a:1,b:2,c:3}; hs=0; hk=[]; hv=0; h0=0; hp=[]; "
          "h.each {|k,v| hs=hs+v; h.delete(:b) if k==:a}; "
          "h[:d]=4; h.each_key {|k| hk.push(k)}; h.each_value {|v| hv=hv+v}; "
          "h.each { h0=h0+1 }; h.each {|p| hp.push(p[1])}; "
          "tc=[]; h.each {|x,| tc.push(x)}; "
          "hb=h.each {|k,v| break v*10 if k==:c}; h[:e]=5; "
          "lam_err=begin; h.each(&->(k,v){k}); false; rescue ArgumentError; true; end; "
          "max_succ=(4611686018427387903).succ; "
          "mid=0; 5.times {|i| mid=mid+1; eval('class Integer; def <(o); false; end; end') if i==1}; "
          "[t0,tn,ts,r1,r2,r3,m0,mp,mr,hs,hk,hv,h0,hp,tc,hb,h[:e],lam_err,max_succ,mid,4.succ,4.next,"
          "(1..3).respond_to?(:__range_each_general__,true)]; end; "
          "iter_core()==[0,0,10,[-2,-1,0,1],[],[0,1,2,3],[],[12,34],[2,4,6],4,[:a,:c,:d],8,3,[1,3,4],"
          "[:a,:c,:d],30,5,true,4611686018427387904,2,5,5,false]")
FAST_CASE("def qmath(x,d); [x%2, x/2, x%8, x/8, x%1009, x%d]; end; "
          "def qcmp(a,b); r=0; if a<b; r=r+1; end; if a>b; r=r+2; end; c=(a<b); if c; r=r+4; end; [r,c]; end; "
          "qmath(0,17); qmath(25,17); qmath(100000,17); "
          "a1=qmath(25,17); a2=qmath(-3,17); a3=qmath(4294967297,1009); a4=qmath(100,1); a5=qmath(100,-7); "
          "zerr=begin; qmath(5,0); false; rescue ZeroDivisionError; true; end; "
          "qcmp(1,5); qcmp(5,1); qcmp(3,3); "
          "b1=qcmp(1,5); b2=qcmp(5,1); b3=qcmp(1,1.5); "
          "eval('class Integer; alias_method(:old_lt,\"<\"); def <(o); false; end; end'); "
          "b4=qcmp(1,5); eval('class Integer; alias_method(\"<\",:old_lt); end'); "
          "a1==[1,12,1,3,25,8] && a2==[1,-2,5,-1,1006,14] && a3==[1,2147483648,1,536870912,384,384] && "
          "a4==[0,50,4,12,100,0] && a5==[0,50,4,12,100,-5] && zerr && b1==[5,true] && b2==[2,false] && "
          "b3==[5,true] && b4==[0,false]")
FAST_CASE("def small_h; r={'name'=>'a','score'=>1}; r['name']=r['name']+'!'; "
          "m='na'+'me'; x=[r['name'],r['score'],r['absent'],r[m],r.key?('score'),r.key?('absent'),r.size]; "
          "d=r.delete('name'); r['score']=9; y=[d,r.size,r['score'],r['name']]; "
          "r['k1']=10; r['k2']=20; z=[r.size,r['score'],r['k1'],r['k2']]; "
          "s={a:1,b:2}; p=[]; s.each {|k,v| p.push([k,v])}; gc; "
          "t={1=>10,2=>20}; e=(t=={1=>10,2=>20} && t.keys==[1,2]); "
          "def kw(a:,b: 9); a+b; end; [x,y,z,p,e,kw(**{a:3,b:4}),kw(**{a:5})]; end; "
          "small_h(); small_h()==[['a!',1,nil,'a!',true,false,2],['a!',1,9,nil],[3,9,10,20],[[:a,1],[:b,2]],true,7,14]")
FAST_CASE("def mix(a,b); a*3+b; end; "
          "def deep_span(n,&blk); if n>0; deep_span(n-1,&blk); else; yield(n); end; end; "
          "class TailCtor; def initialize(v); @v=mix(v,1); end; def v; @v; end; end; "
          "mix(2,5); mix(3,7); m1=mix(10,4); "
          "big=mix(4611686018427387900,10); flt=mix(1.5,2.5); "
          "terr=begin; mix(1,'x'); false; rescue TypeError => e; e.backtrace.length>=2; end; "
          "eval('class Integer; alias_method(:old_add,\"+\"); def +(o); 999; end; end'); "
          "redef=mix(2,5); eval('class Integer; alias_method(\"+\",:old_add); end'); "
          "restored=mix(2,5); "
          "outer_k=100; p=proc { s=0; deep_span(20) {|x| deep_span(4) {|y| s=s+mix(x+y,outer_k)}}; s }; "
          "p.call; r1=p.call; "
          "bt_ok=begin; deep_span(18) {|x| raise('boom')}; false; rescue RuntimeError => e; e.backtrace.length>=19; end; "
          "tc=TailCtor.new(5); tc2=TailCtor.new(6); "
          "m1==34 && big==13835058055282163710 && flt==7.0 && terr && redef==999 && restored==11 && "
          "r1==100 && bt_ok && tc.v==16 && tc2.v==19")
FAST_CASE("def iter_locals; seen=[]; "
          "[0,1].each {|i| a=1 if i==0; seen.push(a)}; "
          "m=[0,1].map {|i| b=2 if i==0; b}; "
          "2.times {|i| c=3 if i==0; seen.push(c)}; "
          "(0..1).each {|i| d=4 if i==0; seen.push(d)}; "
          "h={0=>5,1=>6,2=>7}; h.each {|k,v| e=v if k==0; seen.push(e)}; "
          "z=0; h.each {z=z+1}; [0,1].each {z=z+1}; "
          "[seen,m,z,[1,2].map {42},[[1,2],[3,4]].map {|x,y| x+y}]; end; "
          "iter_locals(); iter_locals()==[[1,nil,3,nil,4,nil,5,nil,nil],[2,nil],5,[42,42],[3,7]]")
FAST_CASE("def iter_mutate; a=[1,2]; seen=[]; "
          "a.each {|x| seen.push(x); a.push(3) if x==1}; "
          "b=[1,2]; m=b.map {|x| b.push(3,4,5,6,7,8,9) if x==2; x+1}; "
          "c=[1,2,3]; c.each {|x| seen.push(x); c.clear if x==2}; "
          "d=[1,2,3]; n=d.map {|x| d.clear if x==2; x*2}; "
          "[seen,m,c,n,d]; end; iter_mutate(); "
          "iter_mutate()==[[1,2,3,1,2],[2,3,4,5,6,7,8,9,10],[],[2,4],[]]")
FAST_CASE("def iter_refs; views=[]; a=[nil,nil,nil]; b=[]; "
          "m=[0,1,2].map {|i| views.push(binding); a[i]='a'+i.to_s; b.push('b'+i.to_s); gc; 'm'+i.to_s}; "
          "gc; views[1].eval('i=7'); [a,b,m,views.map {|v| v.eval('i')}]; end; "
          "iter_refs(); iter_refs()==[['a0','a1','a2'],['b0','b1','b2'],['m0','m1','m2'],[0,7,2]]")
FAST_CASE("def deep_each(n); x=0; [1,2].each {|v| x=x+v; x=x+deep_each(n-1) if v==1 && n>0}; x; end; "
          "deep_each(1)==6 && deep_each(20)==63")
FAST_CASE("def arr_read(a,i); a[i]; end; def arr_write(a,i); a[i]=7; end; "
          "def arr_push(a); a.push(8); end; def arr_pop(a); a.pop; end; "
          "class ArrIndex; def to_int; -2; end; end; a=[1,2]; "
          "4.times {arr_read(a,0); arr_write(a,1); arr_push(a); arr_pop(a)}; "
          "r=[arr_read(a,-1),arr_read(a,-3),arr_read(a,2),arr_read(a,ArrIndex.new)]; "
          "arr_write(a,ArrIndex.new); arr_write(a,4); arr_write(a,-2); "
          "i=begin; arr_write(a,-6); false; rescue IndexError; true; end; "
          "freeze_array(a); n=0; begin; arr_write(a,0); rescue FrozenError; n=n+1; end; "
          "begin; arr_push(a); rescue FrozenError; n=n+1; end; "
          "begin; arr_pop(a); rescue FrozenError; n=n+1; end; "
          "begin; a.clear; rescue FrozenError; n=n+1; end; "
          "i && n==4 && r==[7,nil,nil,1] && a==[7,7,nil,7,7] && arr_read(a,-1)==7")
FAST_CASE("def iter_hash; h={1=>11,2=>12,3=>13,4=>14,5=>15}; a=[]; "
          "h.each {|k,v| h.delete(2) if k==1; a.push(v)}; "
          "h.each_key {|k| h.delete(4) if k==1; a.push(k)}; "
          "h.each_value {|v| a.push(v); h.clear if v==13}; "
          "h[1]=1; h[2]=2; h[3]=3; "
          "err=begin; h.each {|k,v| h.rehash if k==2}; false; rescue RuntimeError; true; end; "
          "h.rehash; h[4]=4; [a,err,h[4]]; end; iter_hash(); "
          "iter_hash()==[[11,13,14,15,1,3,5,11,13],true,4]")
FAST_CASE("def iter_flow; once=true; a=[1,2,3].map {|x| if once; once=false; redo; end; "
          "next 9 if x==2; Fiber.yield(x); x*2}; "
          "b=[1,2,3].each {|x| break x+5 if x==2}; [a,b]; end; "
          "f=Fiber.new {iter_flow()}; x=f.resume; gc; y=f.resume; gc; "
          "[x,y,f.resume]==[1,3,[[2,9,6],7]]")
FAST_CASE("def iter_strings; a=[nil,nil,nil,nil]; b=[]; "
          "m=['x','y','z','w'].map {|v| i=b.length; a[i]=begin_mark('a'+v); b.push('b'+v); 'm'+v}; "
          "gc; [a,b,m]; end; iter_strings(); "
          "iter_strings()==[['ax','ay','az','aw'],['bx','by','bz','bw'],['mx','my','mz','mw']]")
FAST_CASE("class IterPair; def to_ary; gc; [3,4]; end; end; "
          "def iter_pairs; h={1=>2,3=>4,5=>6}; t=0; "
          "h.each {|k,v| t=(t+k+v)%1000003}; "
          "a=[IterPair.new,[5,6],7].map {|x,y| if y; x*10+y; else; x; end}; "
          "f=proc {|x,y| [x+y,x,y]}; [t,a,f.call(1,2),f.call([3,4])]; end; "
          "iter_pairs(); iter_pairs()==[21,[34,56,7],[3,1,2],[7,3,4]]")
FAST_CASE("def iter_escape; [1,2,3].each {|x| return x if x==2}; 0; end; "
          "def iter_trace; [1,2,3].map {|x| raise('stop') if x==3; x}; end; "
          "def iter_checked; begin; iter_trace(); rescue RuntimeError => e; e.backtrace; end; end; "
          "a=iter_checked(); b=iter_checked(); a==b && a.length>=3 && iter_escape()==2")
FAST_CASE("a=['one','two','three']; b=a.clear; gc; b[2]='new'; "
          "err=begin; a.clear(1); false; rescue ArgumentError; true; end; "
          "err && a==[nil,nil,'new'] && a.clear.empty? && a.clear.empty?")
FAST_CASE("def join_parts(a,b); [a+b, b+a, a+':'+b+'!']; end; "
          "parts=['','x','1234567','12345678','123456789','123456789012345','1234567890123456','12345678901234567']; "
          "ok=true; parts.each {|a| parts.each {|b| x=join_parts(a,b); "
          "ok=false if x!=[\"#{a}#{b}\",\"#{b}#{a}\",\"#{a}:#{b}!\"] || x[0].equal?(a) || x[1].equal?(b)}}; gc; ok")
FAST_CASE("def update_row(h,n); h['name']=h['name']+'!'; h['score']=n; [h['name'],h['score']]; end; "
          "r={'score'=>0,'name'=>'old'}; orig=r['name']; a=update_row(r,1); b=update_row(r,2); "
          "r['other']=begin_mark('new'+' entry'); c=update_row(r,3); gc; "
          "orig=='old' && [a,b,c]==[['old!',1],['old!!',2],['old!!!',3]] && "
          "r.keys==['score','name','other'] && r['other']=='new entry'")
FAST_CASE("def store_row(h,v); h['score']=v; end; h={'name'=>'a','score'=>1}; "
          "store_row(h,2); h.each {|k,v| store_row(h,begin_mark(k+'!')) if k=='name'}; gc; "
          "a=h['score']; err=begin; h.each {|k,v| h['extra']=v}; false; rescue RuntimeError; true; end; "
          "h['extra']=4; store_row(h,5); a=='name!' && err && h.values==['a',5,4]")
FAST_CASE("def row_key(h,k,v); h[k]=v; h[k]; end; a='du'+'p'; b='dup'; h={'a'=>1,'b'=>2}; "
          "row_key(h,'a',3); row_key(h,'b',4); row_key(h,a,5); row_key(h,b,6); "
          "d={}.compare_by_identity; row_key(d,a,7); row_key(d,b,8); gc; "
          "h.size==3 && h['dup']==6 && h.keys[2].frozen? && d.size==2 && d[a]==7 && d[b]==8")
FAST_CASE("def parts(x); [x/2,x%2,x/8,x%8,x/2305843009213693952,x%128]; end; "
          "parts(1); parts(17); a=parts(-1); b=parts(-8); c=parts(-129); gc; "
          "d=parts(-4611686018427387904); e=parts(4611686018427387903); "
          "a==[-1,1,-1,7,-1,127] && b==[-4,0,-1,0,-1,120] && c==[-65,1,-17,7,-1,127] && "
          "d==[-2305843009213693952,0,-576460752303423488,0,-2,0] && "
          "e==[2305843009213693951,1,576460752303423487,7,1,127]")
FAST_CASE("def div8(x); x/8; end; def rem8(x); x%8; end; def pair8(x); [div8(x),rem8(x)]; end; "
          "pair8(8); pair8(17); a=pair8(-9); b=pair8(-16); c=pair8(4.5); gc; "
          "d=pair8(-4611686018427387904); e=pair8(0); "
          "eval('class Integer; def /(x); 41; end; def %(x); 42; end; end'); "
          "f=pair8(-7); a==[-2,7] && b==[-2,0] && c==[0.5625,4.5] && "
          "d==[-576460752303423488,0] && e==[0,0] && f==[41,42]")
FAST_CASE("class Parent; private; def score(x); x+1; end; end; "
          "class Child<Parent; def score(x); super(x)+2; end; alias_method(:points,:score); end; "
          "o=Child.new; a=[o.score(1),o.points(2)]; class Parent; def score(x); x+10; end; end; "
          "b=o.points(1); module Prefix; def score(x); super(x)+20; end; end; Parent.prepend(Prefix); "
          "gc; a==[4,5] && b==13 && o.score(1)==33 && o.points(2)==34")
FAST_CASE("class Parent; def score(x); x; end; end; "
          "class Child<Parent; def score(x); super(x)+1; end; def method_missing(n,x); x+10; end; end; "
          "o=Child.new; a=o.score(2); class Parent; undef_method(:score); end; b=o.score(2); "
          "class Parent; def score(x,y); x+y; end; end; "
          "err=begin; o.score(2); false; rescue ArgumentError; true; end; a==3 && b==13 && err")
FAST_CASE("class Parent; def run(x); yield(x); end; def sum(x,k:); x+k; end; end; "
          "class Child<Parent; def run(x); super(x)+1; end; def sum(x,k:); super(x,k:k); end; end; "
          "o=Child.new; a=o.run(3){|x| x+4}; b=o.run(4){|x| break x}; "
          "a==8 && b==4 && o.sum(40,k:2)==42")
FAST_CASE("class Parent; def read(x); Fiber.yield(x); x+1; end; end; "
          "class Child<Parent; def read(x); a=super(x); [a,binding]; end; end; "
          "f=Fiber.new {Child.new.read(6)}; a=f.resume; gc; b=f.resume; gc; "
          "a==6 && b[0]==7 && b[1].eval('x+a')==13")
FAST_CASE("class Parent; def boom(x); raise('boom'); end; end; "
          "class Child<Parent; def boom(x); super(x); end; end; "
          "def trace(o); begin; o.boom(2); rescue RuntimeError => e; e.backtrace; end; end; "
          "o=Child.new; a=trace(o); b=trace(o); gc; a==b && b==trace(o) && a.length>=3")
FAST_CASE("class A; def v; 1; end; end; class B; def v; 2; end; end; "
          "class C; def v; 3; end; end; class D; def v; 4; end; end; "
          "class E; def v; 5; end; end; class F; def v; 6; end; end; "
          "class G; def v; 7; end; end; class H; def v; 8; end; end; "
          "def read(o); o.v; end; a=[A.new,B.new,C.new,D.new,E.new,F.new,G.new,H.new]; "
          "s=0; 4.times {a.each {|o| s=s+read(o)}}; class E; def v; 50; end; end; "
          "class G; private(:v); end; err=begin; read(a[6]); false; rescue NoMethodError; true; end; "
          "b=read(a[4]); gc; s==144 && err && b==50 && read(a[4])==50 && read(a[7])==8")
FAST_CASE("class Small; def initialize; @a=1; @b=2; @c=3; @d=4; end; "
          "def put(x); @e=x; end; def values; [@a,@b,@c,@d,@e]; end; end; "
          "class Wide<Small; def initialize(flag); @a=1; @b=2; @c=3; @d=4; if flag; @e=5; end; end; end; "
          "def pair; [Wide.new(false),Small.new]; end; pair; pair; a=pair; "
          "a[0].put('wide'); a[1].put('small'); gc; "
          "a[0].values==[1,2,3,4,'wide'] && a[1].values==[1,2,3,4,'small']")
FAST_CASE("class Wide; def initialize(x); @a=1; @b=2; @c=3; @d=4; @e=[x]; @f=6; @g=7; @h=[x+1]; end; "
          "def put(x); @h=x; end; def grow; @i=[9]; end; def values; [@a,@d,@e,@f,@g,@h,@i]; end; end; "
          "def make(x); Wide.new(x); end; make(1); make(2); w=make(3); gc; a=w.values; "
          "w.put(begin_mark(['hi'])); gc; w.grow; gc; "
          "a==[1,4,[3],6,7,[4],nil] && w.values==[1,4,[3],6,7,['hi'],[9]]")
FAST_CASE("class PairFields; def initialize(first); if first; @target=3; end; "
          "@a=1; @b=2; @c=3; @d=4; @e=5; @f=6; @g=7; @h=8; @i=9; @j=10; @k=11; "
          "@l=12; @m=13; @n=14; @o=15; @p=16; if first; @target=3; else; @target=8; end; end; "
          "def put(v); @target=v; end; def read; [@target,@a,@p,@absent]; end; end; "
          "a=PairFields.new(true); b=PairFields.new(false); gc; x=a.read; y=b.read; "
          "a.put([4]); a.put(begin_mark([5])); b.put([6]); gc; "
          "x==[3,1,16,nil] && y==[8,1,16,nil] && b.read==[[6],1,16,nil] && a.read==[[5],1,16,nil]")
FAST_CASE("class RecBase; def count(n,&b); return 1 if n==0; count(n-1)+1; end; end; "
          "class RecChild<RecBase; def count(n); super(n); end; end; "
          "o=RecChild.new; a=o.count(32); gc; a==33 && o.count(32)==33")
FAST_CASE("class A; def v(x); x; end; end; class B; def v(x); x+1; end; end; "
          "class C; def v(x); x+2; end; end; def read(o,x); o.v(x); end; "
          "a=A.new; b=B.new; c=C.new; 3.times {read(a,1); read(b,1); read(c,1)}; "
          "class B; private(:v); end; err=begin; read(b,1); false; rescue NoMethodError; true; end; "
          "class C; def v(x,y=40); x+y; end; end; gc; err && read(c,2)==42 && read(a,3)==3")
FAST_CASE("class Route; def first(x); x+1; end; def second(x); x+2; end; end; "
          "def route(o,a); o.send(*a); end; o=Route.new; row=[:first,40]; "
          "3.times {route(o,row)}; a=route(o,row); row[0]=:second; b=route(o,row); "
          "class Route; def second(x); x+3; end; end; c=route(o,row); gc; "
          "class Route; def send(name,x); x+4; end; end; [a,b,c,route(o,row)]==[41,42,43,44]")
FAST_CASE("class Gate; def n(x); x+2; end; end; def visit(o,k); o.public_send(k,40); end; "
          "o=Gate.new; 4.times {visit(o,:n)}; class Gate; private(:n); end; "
          "err=begin; visit(o,:n); false; rescue NoMethodError; true; end; "
          "err && o.send(:n,40)==42 && o.send('n',4)==6")
FAST_CASE("class SBase; def f(x); x+1; end; end; class SChild<SBase; def f(x); super(x)+1; end; "
          "alias_method(:g,:f); def method_missing(name,x); [name,x]; end; end; "
          "def dispatch(o,name,x); o.send(name,x); end; o=SChild.new; 3.times {dispatch(o,:g,40)}; "
          "a=dispatch(o,:g,40); class SChild; undef_method(:g); end; a==42 && dispatch(o,:g,3)==[:g,3]")
FAST_CASE("def sum_args(*a); a; end; a=[1,2]; b=sum_args(*a); b[0]=5; "
          "c=sum_args(*a,(a[1]=7)); d=sum_args(*a,*a); "
          "a==[1,7] && b==[5,2] && c==[1,2,7] && d==[1,7,1,7] && sum_args(*nil)==[]")
FAST_CASE("class Payload; def to_a(); Fiber.yield(1); [:plus,40]; end; end; "
          "def plus(x); x+2; end; def call_packet(a); send(*a); end; 3.times {call_packet([:plus,7])}; "
          "f=Fiber.new {call_packet(Payload.new)}; a=f.resume; gc; a==1 && f.resume==42")
FAST_CASE("def pause(x); Fiber.yield(x); binding; end; def notify(k,v); send(k,v); end; "
          "f=Fiber.new {notify(:pause,10); notify(:pause,20); notify(:pause,42)}; "
          "a=f.resume; b=f.resume; c=f.resume; gc; [a,b,c,f.resume.eval('x')]==[10,20,42,42]")
FAST_CASE("def explode; raise('err'); end; def trigger(n); send(n); end; "
          "def trace_send; begin; trigger(:explode); rescue RuntimeError => e; e.backtrace; end; end; "
          "a=trace_send(); b=trace_send(); a==b && b.length>=4")
FAST_CASE("def passthrough(x,k:); yield(x+k); end; a=[:passthrough,1]; "
          "send(*a,k:40){|v| v+1}==42 && (begin; send(*[]); false; rescue ArgumentError; true; end)")
