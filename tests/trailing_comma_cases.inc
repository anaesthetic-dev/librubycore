/* The hook runs after publication of the callee and before body/ensure entry.
 * Move all three vectors. On the normal-return path, close the provisional
 * parameter cells through a Binding before the header writes the result. */
static rb_status tc_native(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *context) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_handle header,ignored; rb_status status;
    uint32_t i=f->frame_count; uint64_t serial; (void)self;
    while (i && !(f->frames[i-1].code && (f->frames[i-1].code->flags & C_DECOMPOSE))) --i;
    AR(i && (argc==1 || argc==2)); --i; serial=f->frames[i].invocation;
    AR(f->frames[i].pc==0 && f->frames[i].handler==RB_NO_INDEX);
    AR(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK);
    rb_collect(s); ++*(unsigned *)context;
    if (argc==2) {
        AR(rb_materialize_binding(s,i,&header)==RB_OK && rb_call(scope,args[1],"<<",1,&header,&ignored)==RB_OK);
        status=rb_eval(scope,"v=40; [v,2]",sizeof("v=40; [v,2]")-1,args,out); AR(status==RB_OK);
    } else {
        status=rb_eval(scope,"return 42",9,args,out); AR(status==RB_TRANSFER && f->transfer.kind==RB_X_RETURN);
    }
    rb_collect(s); AR(f->frames[i].invocation==serial && !f->frames[i].pc); return status;
}
static void tc_retained(rb_handle_scope *scope,ar_tracker *t) {
    unsigned calls=0; rb_state *s=scope->state; rb_handle b,h;
    AR(rb_define_native(s,"tc_native",tc_native,&calls)==RB_OK);
    ar_true(scope,"class TcNative<Hash; private; def to_ary(); v=0; tc_native(binding,self[:box]); end; end; "
        "o=TcNative.new; box=[]; o[:box]=box; p=proc do |a,b,;done| if done==nil; done=true; a=a+1; redo; end; a+b-1; end; "
        "p.call(o)==42 && box.size==1 && box[0].eval('[a,b,done]')==[41,2,true]",NULL);
    ar_true(scope,"class TcExit<Hash; def to_ary(); begin; tc_native(self[:home]); ensure; self[:log]<<:hook; end; end; end; "
        "def tc_home(o,t); o[:home]=binding; p=proc do |a,| t<<:body; ensure; t<<:block; end; "
        "begin; p.call(o); ensure; t<<:outer; end; 0; end; o=TcExit.new; t=[]; o[:log]=t; [tc_home(o,t),t]==[42,[:hook,:outer]]",NULL);
    AR(calls==2);
    b=ar_eval(scope,"class TcFiber; private; def to_ary(); n=3; Fiber.yield(binding); [n,2]; end; end; "
        "f=Fiber.new do |a,b,;q| if q==nil; q=binding; redo; end; a+b; end; binding",NULL);
    h=ar_eval(scope,"f.resume(TcFiber.new)",&b); ar_collect(s,t); ar_number(scope,"n=40",&h,40); ar_number(scope,"f.resume",&b,42);
    b=ar_eval(scope,"class TcEnumArg<Hash; def to_ary(); n=3; self[:cb].call(binding); [n,2]; end; end; "
        "class TcEnum; def each(o); o[:cb]=proc {|b| yield(b)}; proc {|x,y,| x+y}.call(o); end; end; e=TcEnum.new.to_enum(:each,TcEnumArg.new); binding",NULL);
    h=ar_eval(scope,"e.next",&b); ar_collect(s,t); ar_number(scope,"n=40",&h,40);
    ar_true(scope,"begin; e.next; false; rescue StopIteration=>ex; ex.result==42; end",&b);
    ar_true(scope,"t=[]; n=0; o={}; def o.to_ary(); self[:q].call; [7]; end; "
        "r=proc {t<<:outer; o[:q]=->(v=(begin; n=n+1; redo if n==1; 3; end)){v}; proc do |x,| t<<x; x; ensure; t<<:exit; end.call(o)}.call; "
        "[r,t]==[7,[:outer,:outer,7,:exit]]",NULL);
    ar_true(scope,"p=proc {|x,;q| [x,q]}; l=lambda {|x,| x}; a=[3,4]; p.arity==1 && p.parameters==[[:opt,:x]] && "
        "l.parameters==[[:req,:x]] && p.call(a)==[3,nil] && l.call(a)==a && p.call(a,7)==[a,nil] && p.call==[nil,nil]",NULL);
    ar_true(scope,"p=proc {|a,b,;hidden| a}; l=lambda {|a,b,| a}; m=p.parameters(lambda: true); m[0][0]=:changed; "
        "p.parameters(lambda: 0)==l.parameters && l.parameters(lambda: false)==p.parameters && l.parameters(lambda: nil)==l.parameters && "
        "p.call([42,9])==42 && begin; l.call([42,9]); false; rescue ArgumentError; true; end",NULL);
    ar_true(scope,"class Hash; def [](k); raise('index'); end; end; p=proc {|a,| a}; p.parameters(**{lambda: true})==[[:req,:a]] && "
        "begin; p.parameters({lambda: true}); false; rescue ArgumentError; true; end && begin; p.parameters(lambda: true,extra: nil); false; rescue ArgumentError; true; end",NULL);
}
static void tc_wide(rb_handle_scope *scope) {
    char text[4096]="proc {|"; size_t at=strlen(text); uint32_t i; rb_handle h; rb_proc *proc; rb_state *s=scope->state;
    for (i=0;i<128;++i) at+=(size_t)snprintf(text+at,sizeof(text)-at,"a%u,",i);
    for (i=0;i<132;++i) at+=(size_t)snprintf(text+at,sizeof(text)-at,"%cz%u",i ? ',' : ';',i);
    AR(at<=sizeof(text)-sizeof("| a127}")); memcpy(text+at,"| a127}",sizeof("| a127}"));
    h=ar_eval(scope,text,NULL); proc=(rb_proc *)rb_header_of(ar_value(scope,h));
    AR(rb_decompose_header(proc->code) && (proc->code->flags&C_WIDE) && rb_code_word(proc->code,1)==260);
    { rb_handle obj=ar_eval(scope,"class TcWide; def to_ary(); v=[]; i=0; while i<135; v<<i; i=i+1; end; v; end; end; TcWide.new",NULL),out;
      AR(rb_call(scope,h,"call",1,&obj,&out)==RB_OK && ar_value(scope,out)==rb_fixnum(127)); }
    { rb_code *c=proc->code; uint32_t *w=test_writable_words(s,c),saved=w[1]; rb_parameters p;
      w[1]=0; AR(rb_parameters_read(s,c,&p)==RB_EXCEPTION); w[1]=saved;
      c->flags|=C_ARGMAP; AR(rb_parameters_read(s,c,&p)==RB_EXCEPTION); c->flags&=~C_ARGMAP;
      for (i=2;i<4;++i) { w[i]=1; AR(rb_parameters_read(s,c,&p)==RB_EXCEPTION); w[i]=256; AR(rb_parameters_read(s,c,&p)==RB_EXCEPTION); w[i]=0; }
      AR(rb_parameters_read(s,c,&p)==RB_OK && p.pre==128); }
}
static size_t tc_fault(size_t point,int transient) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle p,o,out; rb_status status; size_t start,n;
    p=ar_eval(&scope,"proc {|x,y,;seen| if seen==nil; seen=proc {x}; redo; end; seen.call+y}",NULL);
    o=ar_eval(&scope,"class TcAlloc; def respond_to_missing?(n,priv); n==:to_ary && priv; end; def method_missing(n); [40,2]; end; end; TcAlloc.new",NULL);
    ar_collect(s,&t); start=t.calls; if (point) { t.transient=transient; t.deny=start+point; }
    status=rb_call(&scope,p,"call",1,&o,&out); n=t.calls-start;
    if (point) { AR(status==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]); ar_idle(s); ar_collect(s,&t); t.deny=0;
        status=rb_call(&scope,p,"call",1,&o,&out); }
    AR(status==RB_OK && ar_value(&scope,out)==rb_fixnum(42)); ar_close(&t,&scope); return n;
}
static void tc_tests(void) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle h,a; rb_value out; rb_proc *p; size_t n,i;
    tc_wide(&scope);
    h=ar_eval(&scope,"proc {|x,| x}",NULL); a=ar_eval(&scope,"a=[42,3]; def a.to_ary(); raise('hook'); end; def a.[](i); raise('read'); end; a",NULL);
    p=(rb_proc *)rb_header_of(ar_value(&scope,h)); AR(rb_stack_reserve(s,512,24,24)==RB_OK);
    s->current->value_count=1; rb_root_store(s,&s->current->values[0],ar_value(&scope,a));
    t.no_alloc=1; AR(rb_push_proc(s,p,1,0,RB_NO_INDEX)==RB_OK && rb_run(s,0,&out)==RB_OK && out==rb_fixnum(42));
    t.no_alloc=0; s->current->values[0]=RB_NIL; s->current->value_count=0;
    tc_retained(&scope,&t); ar_close(&t,&scope);
    n=tc_fault(0,0); AR(n); for(i=1;i<=n;++i){(void)tc_fault(i,0); (void)tc_fault(i,1);}
    printf("Trailing-comma blocks: conversion, native and parked headers, wide slots and %zu execution denial checks passed\n",2*n);
}
