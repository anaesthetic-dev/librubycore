FAST_CASE("p=proc {|a,b|a+b}; p.call(1,2); class Integer; alias_method(:saved,'+'); def +(x); 31; end; end; p.call(1,2)==31 && 1.saved(2)==3")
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
FAST_CASE("p=proc {|a,b|a+b}; p.call(1,2); warm=p.call(1,2); n=p.call(1,fast_replace()); warm==3 && n==31 && guard_counter(0)==0")
