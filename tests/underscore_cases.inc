static rb_status us_reenter(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *ctx) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_handle forty,ignored; rb_status status; (void)self;
    AR(argc==2); ++*(unsigned *)ctx;
    AR(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK);
    rb_collect(s); AR(rb_handle_push(scope,rb_fixnum(40),&forty)==RB_OK);
    AR(rb_call(scope,args[1],"call",1,&forty,&ignored)==RB_OK);
    status=rb_eval(scope,"_v=2",4,args,out); rb_collect(s); return status;
}
static void us_retained(rb_handle_scope *scope,ar_tracker *t) {
    rb_state *s=scope->state; unsigned calls=0; rb_handle b,park;
    AR(rb_define_native(s,"us_reenter",us_reenter,&calls)==RB_OK);
    ar_true(scope,"class UsPair; def to_ary(); [1,9]; end; end; p=proc do |_v,_v,;b| if b==nil; b=binding; us_reenter(b,proc {|n| _v=n}); redo; end; "
        "_v+b.eval('_v'); end; p.call(UsPair.new)==42",NULL); AR(calls==1);
    b=ar_eval(scope,"p=proc {|_v,_v| read=proc {_v}; Fiber.yield(binding); [read.call,binding.eval('_v')]}; f=Fiber.new {p.call(40,1)}; binding",NULL);
    park=ar_eval(scope,"f.resume",&b); ar_collect(s,t); ar_number(scope,"_v=2",&park,2); ar_true(scope,"f.resume==[40,2]",&b);
    b=ar_eval(scope,"class UsEnum; def each(); proc {|_v,_v| yield(binding); _v+binding.eval('_v')}.call(40,1); end; end; e=UsEnum.new.to_enum; binding",NULL);
    park=ar_eval(scope,"e.next",&b); ar_collect(s,t); ar_number(scope,"_v=2",&park,2);
    ar_true(scope,"begin; e.next; false; rescue StopIteration=>ex; ex.result==42; end",&b);
}
static void us_wide(rb_handle_scope *scope) {
    char text[4096]="proc {|_v, read=proc {proc {_v}};"; size_t at=strlen(text); unsigned i;
    static const char tail[]="_v| _v=42; read.call.call}.call(1)";
    for (i=0;i<258;++i) { int n=snprintf(text+at,sizeof(text)-at,"z%u,",i); AR(n>0 && (size_t)n<sizeof(text)-at); at+=(size_t)n; }
    AR(at<=sizeof(text)-sizeof(tail)); memcpy(text+at,tail,sizeof(tail)); ar_number(scope,text,NULL,42);
}
static size_t us_capture_fault(size_t point,int transient) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope);
    rb_handle p=ar_eval(&scope,"proc {|_v,_v| [binding,proc {_v}]}",NULL),args[2],out,b,read;
    rb_status status; rb_array *pair; size_t start,n;
    AR(rb_handle_push(&scope,rb_fixnum(40),&args[0])==RB_OK && rb_handle_push(&scope,rb_fixnum(2),&args[1])==RB_OK);
    ar_collect(s,&t); start=t.calls; if (point) { t.transient=transient; t.deny=start+point; }
    status=rb_call(&scope,p,"call",2,args,&out); n=t.calls-start;
    if (point) { AR(status==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]); ar_idle(s); ar_collect(s,&t); t.deny=0;
        status=rb_call(&scope,p,"call",2,args,&out); }
    AR(status==RB_OK && rb_type(ar_value(&scope,out),RB_T_ARRAY)); pair=(rb_array *)rb_header_of(ar_value(&scope,out));
    AR(pair->length==2 && rb_handle_push(&scope,pair->items[0],&b)==RB_OK && rb_handle_push(&scope,pair->items[1],&read)==RB_OK);
    ar_collect(s,&t); ar_number(&scope,"_v",&b,2); ar_number(&scope,"_v=9",&b,9);
    AR(rb_call(&scope,read,"call",0,NULL,&out)==RB_OK && ar_value(&scope,out)==rb_fixnum(40)); ar_close(&t,&scope); return n;
}
static void us_tests(void) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); size_t i,n;
    ar_true(&scope,"p=proc {|_a,_a| [_a,binding.eval('_a')]}; p.arity==2 && p.parameters(lambda: true)==[[:req,:_a],[:req,:_a]] && "
        "p.call([3,4])==[3,4] && p.call(1)==[1,nil] && begin; ->(_a,_a){_a}.call([1,2]); false; rescue ArgumentError; true; end",NULL);
    ar_true(&scope,"_v=40; p=proc {|_v;_v,_v| saved=_v; b=binding; _v=1; b.eval('_v=2'); [saved,proc {_v}.call]}; [p.call(9),p.parameters,_v]==[[nil,2],[[:opt,:_v]],40]",NULL);
    ar_true(&scope,"p=proc {|_v,_v=7| [_v,binding.eval('_v')]}; p.call(1)==[7,nil] && p.call(1,2)==[1,2]",NULL);
    ar_true(&scope,"p=proc {|_v, edit=proc {|n| _v=n}, read=proc {_v}; _v| edit.call(6); [_v,read.call,binding.eval('_v')]}; p.call(1)==[6,6,6]",NULL);
    ar_true(&scope,"_v=9; p=proc {|f=proc {_v}; _v| _v=4; [f.call,_v]}; p.call==[9,4] && _v==9",NULL);
    ar_true(&scope,"class UsBase; def value(*a,**k); [a,k]; end; end; class UsChild<UsBase; def value(_v,_v,_v: 7); "
        "_v=1; binding.eval('_v=9'); super; end; end; UsChild.new.value(2,3)==[[1,3],{_v: 1}]",NULL);
    ar_true(&scope,"def us_sink(*a,**k,&b); [a,k,b.call]; end; def us_tail(_v,_v,...); [_v,binding.eval('_v'),us_sink(...)]; end; "
        "us_tail(1,2,3,k: 4){5}==[1,2,[[3],{k: 4},5]]",NULL);
    ar_true(&scope,"p=proc {|_v:,_v:| [_v,binding.eval('_v')]}; begin; p.call(_v: 3); false; rescue ArgumentError; p.call(_v: 3,q: 4)==[3,3]; end",NULL);
    us_wide(&scope); us_retained(&scope,&t); ar_collect(s,&t); ar_close(&t,&scope);
    n=us_capture_fault(0,0); AR(n); for(i=1;i<=n;++i){(void)us_capture_fault(i,0); (void)us_capture_fault(i,1);}
    printf("Underscore parameters: lexical and Binding cells, header relocation, forwarding, parked/native calls and %zu capture denial checks passed\n",2*n);
}
