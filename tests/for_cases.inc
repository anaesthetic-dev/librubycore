/* The anonymous body is a block for each, but declarations are lexically outer. */
static rb_status fr_bridge(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *context) {
    rb_state *s=scope->state; rb_fiber *f=s->current; uint32_t i=f->frame_count-2;
    rb_frame r=f->frames[i]; size_t moves=((ct_tracker *)context)->moves; rb_status status;
    const char text[]="x=41; y=1; x+y"; (void)self;
    CT_CHECK(argc==1 && (r.code->flags & C_FOR) && r.handler!=RB_NO_INDEX);
    CT_CHECK(f->continuations[r.unwind_base+r.handler].pending.kind==RB_X_REDO);
    CT_CHECK(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK);
    CT_CHECK(((ct_tracker *)context)->moves==moves+3); rb_collect(s);
    status=rb_eval(scope,text,sizeof(text)-1,args,out); CT_CHECK(status==RB_OK);
    rb_collect(s); CT_CHECK(f->frames[i].invocation==r.invocation && f->frames[i].handler==r.handler);
    CT_CHECK(f->continuations[r.unwind_base+r.handler].pending.kind==RB_X_REDO); return status;
}
static void fr_cases(rb_handle_scope *scope,ct_tracker *tracker) {
    static const char *const cases[]={
        "r=for x in []; late=42; end; [r,x,late]==[[],nil,nil]",
        "x=9; for x in []; end; x==9",
        "def fr_header(); 9; end; for fr_header in [fr_header]; end; fr_header==nil",
        "def fr_early(); 8; end; t=[]; for x in [1]; t<<fr_early; fr_early=4; end; [t,fr_early]==[[8],4]",
        "t=[]; a=[2,3]; r=for x in (t<<1; a) do; t<<x; end; [r,t]==[[2,3],[1,2,3]]",
        "for\nx in\n[1]\nx=x+2\nend\nx==3",
        "class FrPacket; def each(); yield; yield(10); yield(20,30); yield([40,50]); yield(k:6); yield(9,k:7); yield(**{}); :done; end; end; "
        "t=[]; r=for x in FrPacket.new; t<<x; end; [r,t,x]==[:done,[nil,10,20,[40,50],{k:6},9,nil],nil]",
        "for x in {a:7}; end; x==[:a,7]",
        "class FrSave; def each(&b); b; end; end; p=for x in FrSave.new; x; end; "
        "[p.lambda?,p.arity,p.parameters,p.call(1,2),p.call([3,4]),p.call]==[false,1,[[:opt,nil]],1,[3,4],nil]",
        "class FrMissing; def method_missing(n,*a,&b); [n,a,b.call(5)]; end; end; r=for x in FrMissing.new; x+1; end; [r,x]==[[:each,[],6],5]",
        "r=for x in FrMissing.new; break x+2; end; r==7",
        "class FrProt; def run(o); for x in o; end; end; protected; def each(); yield(2); 8; end; end; FrProt.new.run(FrProt.new)==8",
        "x=9; t=[]; [1].each {|x| for x in [4]; inner=7; end; t<<[x,inner]}; [x,t]==[9,[[4,7]]]",
        "t=[]; for i in [1,2]; for j in [i]; k=j+10; end; t<<k; end; [t,i,j,k]==[[11,12],2,2,12]",
        "fs=[]; for x in [1,2]; y=x*2; fs<<proc {[x,y]}; end; [fs[0].call,fs[1].call]==[[2,4],[2,4]]",
        "bs=[]; for x in [1,2]; bs<<binding; y=x; end; late=7; bs[0].eval('x=8; y=9'); [bs[1].eval('[x,y,late]'),x,y]==[[8,9,7],8,9]",
        "b=binding; b.eval('for x in []; y=4; end'); b.eval('x=8'); b.eval('for x in [41]; y=x+1; end'); b.eval('[x,y]')==[41,42]",
        "b=binding; b.eval('made=0; unused=1'); b.eval('for made in [2]; b2=binding; end'); c=b.eval('b2'); "
        "c.eval('unused=40'); b.eval('made')+b.eval('unused')==42 && c.eval('made')==2",
        "b=binding; b.eval('untouched=40'); p=b.eval('for x in [2]; saved=proc {binding}; end; saved'); c=p.call; c.eval('untouched=41'); [c.eval('x'),b.eval('untouched')]==[2,41]",
        "def fr_future(); 7; end; b=binding; b.eval('made=2'); c=b.eval('for x in [1]; inner=binding; end; inner'); b.eval('fr_future=8'); c.eval('made=3'); [b.eval('made'),c.eval('fr_future')]==[3,7]",
        "bs=[]; for x in [1,2]; bs<<binding; end; bs[0].eval('fr_future=1'); [bs[0].eval('fr_future'),bs[1].eval('fr_future'),bs[1].eval('x')]==[1,7,2]",
        "b=binding; b.eval('made=1'); first=b.eval('proc {made}'); b.eval('for made in [42]; end'); first.call==42",
        "b=binding; p=b.eval('for x in [1]; closure=proc {fr_future}; end; closure'); b.eval('fr_future=9'); [p.call,b.eval('fr_future')]==[7,9]",
        "b=binding; b.eval(\"for i in [3]; n=i+1; binding.eval('n=7'); end; n\"); b.eval('[i,n]')==[3,7]",
        "def fr_f(); :method; end; t=[]; for i in (t<<fr_f; [8]); fr_f=i; end; [t,fr_f]==[[:method],8]",
        "class FrChange; def each(); yield(2); 8; end; end; o=FrChange.new; t=[]; a=for x in o; t<<x; def o.each(); yield(7); 9; end; end; "
        "b=for x in o; t<<x; end; [t,a,b]==[[2,7],8,9]",
        "def fr_saved(); o=Object.new; def o.each(&b); b; end; p=for x in o; y=x+1; end; [p,proc {[x,y]}]; end; a=fr_saved; a[0].call(41)==42 && a[1].call==[41,42]",
        "class FrEnum; def each(); yield(3,4); 9; end; end; t=[]; r=for x in FrEnum.new.to_enum; t<<x; end; [r,t]==[9,[3]]",
        "def fr_args(a,k:); yield(a+k); end; def fr_forward(...); for i in [1]; return fr_args(...); end; end; fr_forward(10,k:12){|v| v+20}==42",
        "for i in [1]; begin; raise('bad'); rescue=>kept; end; end; [kept.message,$!]==['bad',nil]",
        "class FrYield; def each(); [yield(2),yield(3)]; end; end; r=for x in FrYield.new; if x==2; next 8; end; x+4; end; [r,x]==[[8,7],3]",
        "t=[]; r=for x in [1,2]; t<<x; if t.size==1; x=42; redo; end; end; [r,x,t]==[[1,2],2,[1,42,2]]",
        "t=[]; for x in [1]; begin; t<<x; if t.size==1; raise('x'); end; rescue; x=7; redo; ensure; t<<($!==nil); end; end; [x,t,$!]==[7,[1,true,7,true],nil]",
        "t=[]; r=for x in [2]; begin; break 7; ensure; t<<x; next 9; end; end; [r,t]==[7,[2]]",
        "a=-> {for x in [3]; return x+2; end; 9}; a.call==5",
        "a=-> {for x in [2]; binding.eval('return x+7'); end; 1}; a.call==9",
        "p=for i in FrSave.new; next i+7; end; [p.call(4),i]==[11,4]",
        "r=while true; for x in begin; break 7; []; end; end; break 9; end; r==7",
        "t=[]; for i in [1,2]; t<<[3].each {break i+3}; next 9; end; t==[4,5]",
        "def fr_home(); for x in [3]; yield(x); end; :tail; end; fr_home {|v| break v+4}==7",
        "class FrA; def go(x); x+1; end; end; class FrB<FrA; def go(x); for i in [1]; x=x+i; return super; end; end; end; FrB.new.go(40)==42",
        "old=RuntimeError.new('old'); t=[]; begin; raise(old); rescue; for i in [1]; begin; raise('inner'); rescue; next; ensure; t<<($!==old); end; end; t<<($!==old); end; [t,$!]==[[true,true],nil]",
        "t=[]; for x in [5]; t<<(break 7 while true); i=0; (i=i+1; if i==1; redo; end) until i>=2; t<<i; end; t==[7,2]",
        "i=0; r=for x in [1]; i=i+1; redo while false; break 42; end until i>0; [r,i]==[42,1]",
        "t=[]; z=for x in [1]; y=0; begin; t<<x; if x==1; redo; end; break x+y; ensure; if x==1; fr_bridge(binding); end; end; end; [t,z,x]==[[1,41],41,41]"
    };
    rb_handle b,park; unsigned i,j; char source[750];
    CT_CHECK(rb_define_native(scope->state,"fr_bridge",fr_bridge,tracker)==RB_OK);
    for (i=0;i<CT_COUNT(cases);++i) lp_true(scope,cases[i],NULL);
    b=ct_eval(scope,"def fr_names(); for i in [1]; b=binding; end; b; end; fr_names",NULL);
    {
        rb_env *e=((rb_binding *)rb_header_of(ct_value(scope,b)))->env;
        CT_CHECK((e->code->flags & C_FOR) && e->nlocal==1 && e->code->local_names[0]==RB_NIL);
        e=e->outer; CT_CHECK(e && !e->outer && e->nlocal==2);
        CT_CHECK(e->code->local_names[0]==rb_intern(scope->state,"i",1) && e->code->local_names[1]==rb_intern(scope->state,"b",1));
    }
    {
        uint32_t w[]={OP_JUMP,0,4,0, OP_LOOP_CONTROL,0,0,RB_X_REDO};
        lp_stream_run(scope,ct_code(scope,w,8,1,C_METHOD),0,RB_NIL);
        lp_stream_run(scope,ct_code(scope,w,8,1,C_FOR|C_PROC|C_BLOCK),0,RB_NIL);
    }
    ct_error(scope,"class FrPriv; def run(); for x in self; end; end; private; def each(); yield(1); end; end; FrPriv.new.run",NULL,RB_CORE_NO_METHOD_ERROR);
    ct_error(scope,"for x in FrProt.new; end",NULL,RB_CORE_NO_METHOD_ERROR);
    ct_error(scope,"p=for x in FrSave.new; break x; end; p.call(2)",NULL,RB_CORE_LOCAL_JUMP_ERROR);
    ct_error(scope,"p=for x in FrSave.new; break x; end; Fiber.new {p.call(3)}.resume",NULL,RB_CORE_LOCAL_JUMP_ERROR);
    ct_error(scope,"for x in [1]; binding.eval('redo'); end",NULL,RB_CORE_SYNTAX_ERROR);
    ct_error(scope,"for x in [1]; [x].each {|y| z=y}; end; z",NULL,RB_CORE_NO_METHOD_ERROR);
    for (j=0;j<5;++j) {
        static const char *const action[]={"next 9","break 9","redo","return 9","raise('new')"};
        static const char *const want[]={"[[2],[1,2,5],nil]","[9,[1,5],nil]","[[2],[1,2,5],nil]","[9,[1],nil]","['new',[1],nil]"};
        int n=snprintf(source,sizeof(source),"def fr_edge(t); i=0; r=for x in [2]; begin; i=i+1; if i==1; redo; end; ensure; t<<i; if i==1; %s; end; end; end; t<<5; r; end; t=[]; begin; r=fr_edge(t); rescue=>e; r=e.message; end; [r,t,$!]==%s",action[j],want[j]);
        CT_CHECK(n>0 && (size_t)n<sizeof(source)); lp_true(scope,source,NULL);
    }
    for (i=0;i<4;++i) for (j=0;j<3;++j) {
        static const char *const in[]={"break 7","next 7","return 7","raise('old')"},*const out[]={"redo","next 9","break 9"};
        static const char *const want[]={"[[2],[1,2,5],nil]","[7,[1,5],nil]","[9,[1,5],nil]","[[2],[1,5],nil]","[7,[1],nil]","['old',[1],nil]"};
        unsigned k=j!=1 ? j : i==0 ? 1 : i+2;
        int n=snprintf(source,sizeof(source),"def fr_o(t); i=0; r=for x in [2]; begin; i=i+1; if i==1; %s; end; 4; ensure; t<<i; if i==1; %s; end; end; end; t<<5; r; end; t=[]; begin; r=fr_o(t); rescue=>e; r=e.message; end; [r,t,$!]==%s",in[i],out[j],want[k]);
        CT_CHECK(n>0 && (size_t)n<sizeof(source)); lp_true(scope,source,NULL);
    }
    b=ct_eval(scope,"f=Fiber.new {t=[]; r=for x in [2,3]; t<<Fiber.yield(binding); end; [r,t,x]}; binding",NULL);
    park=ct_eval(scope,"f.resume",&b); rb_collect(scope->state); lp_true(scope,"x=8; x==8",&park);
    lp_true(scope,"f.resume(6).eval('x')==3",&b); rb_collect(scope->state);
    lp_true(scope,"f.resume(7)==[[2,3],[6,7],3]",&b); lp_true(scope,"x==3",&park);
}
static size_t fr_denial(size_t point,int persistent) {
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_value v=RB_UNDEF;
    rb_code *method=lp_method(&scope,"def fr_den(); a=[]; for x in [2,5]; begin; if x==2; x=3; redo; end; a<<proc {x}; ensure; remembered=x; end; end; a[0].call+remembered; end");
    rb_target home={0,0}; size_t calls; rb_status status;
    CT_CHECK(rb_push_code(s,method,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    calls=t.calls; if (point) { t.fail_at=calls+point; t.persistent=persistent; }
    status=rb_run(s,0,&v); calls=t.calls-calls;
    if (point) {
        CT_CHECK(status==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]); ct_idle(s);
        t.no_positive=1; rb_collect(s); t.no_positive=0; t.fail_at=0; rb_root_store(s,&s->pending_error,RB_NIL);
        CT_CHECK(rb_push_code(s,method,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
        status=rb_run(s,0,&v);
    }
    CT_CHECK(status==RB_OK); ct_number(v,10); ct_close(&t,&scope); return calls;
}
