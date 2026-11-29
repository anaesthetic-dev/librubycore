static void fb_boundaries(rb_handle_scope *scope,ar_tracker *t) {
    rb_state *s=scope->state; unsigned calls=0; rb_handle b,h;
    AR(rb_define_native(s,"fb_native",tc_native,&calls)==RB_OK);
    ar_true(scope,"class FbClosed<Hash; private; def to_ary(); fb_native(binding,self[:bag]); end; end; o=FbClosed.new; bag=[]; o[:bag]=bag; "
        "p=proc do |_v,_v;read| if read==nil; read=proc {_v}; _v=_v+1; redo; end; [read.call,binding.eval('_v')]; end; "
        "p.call(o)==[41,2] && bag[0].eval('_v=1')==1 && bag[0].eval('read.call+_v')==42",NULL);
    ar_true(scope,"class FbRet<Hash; def to_ary(); begin; fb_native(self[:home]); ensure; self[:log]<<:hook; end; end; end; "
        "def fb_home(o,t); o[:home]=binding; p=proc do |a,b| t<<:body; ensure; t<<:block; end; "
        "begin; p.call(o); ensure; t<<:outer; end; 0; end; o=FbRet.new; t=[]; o[:log]=t; [fb_home(o,t),t]==[42,[:hook,:outer]]",NULL);
    AR(calls==2);
    b=ar_eval(scope,"class FbPark; def respond_to_missing?(n,p); Fiber.yield([n,p]); true; end; "
        "def method_missing(n); v=5; Fiber.yield(binding); [v,2]; end; end; "
        "f=Fiber.new do |a,b;seen| if seen==nil; seen=true; Fiber.yield(binding); redo; end; a+b; end; binding",NULL);
    ar_true(scope,"f.resume(FbPark.new)==[:to_ary,true]",&b); ar_collect(s,t);
    h=ar_eval(scope,"f.resume",&b); ar_collect(s,t); ar_number(scope,"v=39",&h,39);
    h=ar_eval(scope,"f.resume",&b); ar_collect(s,t); ar_number(scope,"b=3",&h,3); ar_number(scope,"f.resume",&b,42);
    b=ar_eval(scope,"class FbEnumArg<Hash; def to_ary(); n=1; self[:cb].call(binding); [n,2]; end; end; "
        "class FbEnum; def each(o); o[:cb]=proc {|b| yield(b)}; proc {|a,b| a+b}.call(o); end; end; "
        "e=FbEnum.new.to_enum(:each,FbEnumArg.new); binding",NULL);
    h=ar_eval(scope,"e.next",&b); ar_collect(s,t); ar_number(scope,"n=40",&h,40);
    ar_true(scope,"begin; e.next; false; rescue StopIteration=>ex; ex.result==42; end",&b);
}
/* Deny every allocation in claimed missing dispatch, conversion and capture.
 * The returned Binding and closure must still own different physical formals. */
static size_t fb_fault(size_t point,int transient) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle p,o,out,b,read; rb_array *pair;
    rb_status st; size_t start,n;
    p=ar_eval(&scope,"proc {|_v,_v| [binding,proc {_v}]}",NULL);
    o=ar_eval(&scope,"class FbAlloc; def respond_to_missing?(n,priv); priv && n==:to_ary; end; def method_missing(n); [40,2]; end; end; FbAlloc.new",NULL);
    ar_collect(s,&t); start=t.calls; if (point) { t.transient=transient; t.deny=start+point; }
    st=rb_call(&scope,p,"call",1,&o,&out); n=t.calls-start;
    if (point) { AR(st==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]); ar_idle(s); ar_collect(s,&t);
        t.deny=0; st=rb_call(&scope,p,"call",1,&o,&out); }
    AR(st==RB_OK && rb_type(ar_value(&scope,out),RB_T_ARRAY)); pair=(rb_array *)rb_header_of(ar_value(&scope,out));
    AR(pair->length==2 && rb_handle_push(&scope,pair->items[0],&b)==RB_OK && rb_handle_push(&scope,pair->items[1],&read)==RB_OK);
    ar_collect(s,&t); ar_number(&scope,"_v",&b,2); ar_number(&scope,"_v=9",&b,9);
    AR(rb_call(&scope,read,"call",0,NULL,&out)==RB_OK && ar_value(&scope,out)==rb_fixnum(40)); ar_close(&t,&scope); return n;
}
static void fb_tests(void) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); size_t n,i;
    ar_true(&scope,"t=[]; o={}; o[:t]=t; def o.to_ary(); self[:t]<<:ary; [40,2,5]; end; p=proc {|a,b| [a,b]}; "
        "p.call(o)==[40,2] && p.call(o,9)==[o,9] && proc {|a;x,y| [a,x,y]}.call(o)==[o,nil,nil] && proc {|*r| r}.call(o)==[o] && "
        "begin; lambda {|a,b| 9}.call(o); false; rescue ArgumentError; true; end && t==[:ary]",NULL);
    ar_true(&scope,"t=[]; o={}; def o.to_ary(); nil; end; p=proc do |a,b| t<<:body; [a,b]; ensure; t<<:exit; end; "
        "r=p.call(o); def o.to_ary(); 7; end; bad=begin; p.call(o); false; rescue TypeError; true; end; r==[o,nil] && bad && t==[:body,:exit]",NULL);
    ar_true(&scope,"class FbPack; include(Enumerable); def each(); yield(self,2); end; def to_ary(); raise('element'); end; end; "
        "o=FbPack.new; p=lambda {|a,b| a==o && b==2}; def p.call(*r); raise('public'); end; o.find(&p)==[o,2]",NULL);
    {
        rb_handle h=ar_eval(&scope,"proc {|a,b| b}",NULL),array=ar_eval(&scope,"[40,42]",NULL); rb_value out;
        rb_proc *p=(rb_proc *)rb_header_of(ar_value(&scope,h)); AR(rb_decompose_header(p->code));
        AR(rb_stack_reserve(s,512,24,24)==RB_OK); s->current->value_count=1;
        rb_root_store(s,&s->current->values[0],ar_value(&scope,array)); t.no_alloc=1;
        AR(rb_push_proc(s,p,1,0,RB_NO_INDEX)==RB_OK && rb_run(s,0,&out)==RB_OK && out==rb_fixnum(42));
        t.no_alloc=0; s->current->values[0]=RB_NIL; s->current->value_count=0;
    }
    fb_boundaries(&scope,&t); ar_close(&t,&scope);
    n=fb_fault(0,0); AR(n); for(i=1;i<=n;++i){(void)fb_fault(i,0); (void)fb_fault(i,1);}
    printf("Fixed block parameters: packets, closed and parked headers, native returns and %zu conversion/capture denial checks passed\n",2*n);
}
