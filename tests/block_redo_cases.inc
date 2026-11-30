/* A parked redo carries the restart PC and the identity of the live block.
 * Move all three vectors and run Ruby on the same state while ensure holds it. */
typedef struct rd_context { ct_tracker *t; uint64_t invocation; unsigned calls; } rd_context;
static rb_status rd_native(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *context) {
    rd_context *c=context; rb_state *s=scope->state; rb_fiber *f=s->current; uint32_t i=f->frame_count-2,at;
    rb_frame r=f->frames[i]; rb_transfer pending; int64_t mode; size_t moves=c->t->moves; rb_status status; const char *text;
    (void)self; CT_CHECK(argc==2 && rb_get_integer(scope,args[1],&mode)==RB_OK && mode>=1 && mode<=3);
    CT_CHECK((r.flags & RB_F_LAMBDA) && !(r.flags & RB_F_LAZY_ENV) && r.handler!=RB_NO_INDEX);
    at=r.unwind_base+r.handler; pending=f->continuations[at].pending;
    if (mode!=2) {
        CT_CHECK(f->continuations[at].stage==RB_REGION_ENSURE && pending.kind==RB_X_REDO);
        CT_CHECK(pending.target.fiber==f->identity && pending.target.invocation==r.invocation);
        CT_CHECK(pending.origin_pc==r.code->handlers[r.handler].start_pc && pending.origin_pc>0);
        c->invocation=r.invocation;
    } else CT_CHECK(c->invocation==r.invocation && f->continuations[at].stage==RB_REGION_BODY);
    CT_CHECK(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK && c->t->moves==moves+3);
    rb_collect(s); text=mode==3 ? "return x+2" : mode==2 ? "x+scratch" : "x=40; scratch=2";
    status=rb_eval(scope,text,strlen(text),args,out); rb_collect(s);
    CT_CHECK(f->frames[i].invocation==r.invocation && f->frames[i].env==r.env && f->frames[i].handler==r.handler);
    CT_CHECK(f->continuations[at].pending.kind==pending.kind && f->continuations[at].pending.origin_pc==pending.origin_pc);
    if (mode==3) { CT_CHECK(status==RB_TRANSFER && f->transfer.kind==RB_X_RETURN && f->transfer.target.invocation==r.invocation); }
    else CT_CHECK(status==RB_OK);
    ++c->calls; return status;
}
static void rd_cases(rb_handle_scope *scope,rd_context *c) {
    static const char *const cases[]={
        "t=[]; p=proc {|x| x=x+1; t<<x; redo if (t<<:first; true) if (t<<:second; x==1) unless (t<<:last; false); x}; [p.call(0),t]==[2,[1,:last,:second,:first,2,:last,:second]]",
        "t=[]; p=->(x) {x=x+1; r=(redo unless x>1); t<<r; x}; [p.call(0),t]==[2,[nil]]",
        "def rd_late; 42; end; r=(rd_late if (rd_late=7)); [r,rd_late]==[42,7]",
        "t=[]; def rd_guard_list(b,t); return (t<<1;2),k:(t<<2;3) if (t<<0;b); 7; end; [rd_guard_list(false,t),rd_guard_list(true,t),t]==[7,[2,{k:3}],[0,0,1,2]]",
        "i=0; t=[]; r=(begin; t<<i; i=i+1; end if true) while i<2; [r,i,t]==[2,2,[0,1]]",
        "t=[]; i=0; p=proc do; i=i+1; begin; t<<:inside; redo if i==1; ensure; t<<:cleanup; end if begin; t<<:test; true; ensure; t<<:checked; end; ensure; t<<:outer; end; p.call; t==[:test,:checked,:inside,:cleanup,:outer,:test,:checked,:inside,:cleanup,:outer]",
        "t=[]; def rd_y(t); a=yield((t<<1;3)); b=yield((t<<2;7)); [a,b]; end; fs=[]; r=rd_y(t) {|x; n| if n==nil; fs<<proc {x}; t<<x; n=1; x=x+2; redo; end; x}; [r,t,fs[0].call,fs[1].call]==[[5,9],[1,3,2,7],5,9]",
        "q=40; t=[]; l=->(x=(t<<0;q),*v,k:(t<<1;1),**h; q) {if q==nil; q=3; x=x+1; h[:a]=k; v<<9; k=5; redo; end; [q,x,k,h,v]}; [l.call,t,q]==[[3,41,5,{a:1},[9]],[0,1],40]",
        "p=proc {|x| if x==3; x=4; ordinary=9; redo; end; [x,ordinary]}; [p.call(3),p.call(7)]==[[4,9],[7,nil]]",
        "t=[]; i=0; r=proc do |x=(begin; t<<0; 4; ensure; t<<1; end)|; i=i+1; begin; if i==1; raise('old'); end; x; ensure; t<<2; end; rescue; x=7; redo; else; if i==2; redo; end; x; ensure; t<<($!==nil); end.call; [r,t,$!]==[7,[0,1,2,true,2,true,2,true],nil]",
        "i=0; t=[]; r=->(x=(t<<0;2)) do; i=i+1; t<<x; if i==1; raise('e'); end; x; rescue; x=5; retry; ensure; t<<9; end.call; [r,t]==[5,[0,2,5,9]]",
        "t=[]; r=proc do |x; n|; n=0; (n=n+1; if n==1; redo; end) while n<2; t<<[x,n]; if x==3; x=7; redo; end; x; ensure; t<<:exit; end.call(3); [r,t]==[7,[[3,2],:exit,[7,2],:exit]]",
        "p=nil; t=[]; p=lambda {|x,k:0| t<<[x,k]; if k==0; if x==1; p.call(2,k:5); end; k=4; redo; end; x+k}; [p.call(1),t]==[5,[[1,0],[2,5],[1,4]]]",
        "l=->(a,&b){if a==0; a=b.call; b=proc {42}; redo; end; [a,b.call]}; l.call(0){7}==[7,42]",
        "t=[]; f=proc do |x=(raise('default'))|; t<<0; ensure; t<<1; end; begin; f.call; false; rescue=>e; e.message=='default' && t==[]; end",
        "class RdA; def total(x); x+1; end; end; class RdB<RdA; def total(x); proc {|i| if i==0; x=x+2; i=1; redo; end; super}.call(0); end; end; RdB.new.total(39)==42",
        "def rd_fw(...); ->(x){if x==0; x=1; redo; end; rd_target(...)}.call(0); end; def rd_target(x,k:); yield(x+k); end; rd_fw(30,k:10){|z| z+2}==42",
        "t=[]; p=->(x=(t<<0;3); scratch) do; if scratch==nil; redo; end; rd_native(binding,2); ensure; if scratch==nil; rd_native(binding,1); end; end; [p.call,t]==[42,[0]]",
        "t=[]; v=->(x=40) do; t<<1; redo; ensure; t<<2; rd_native(binding,3); t<<9; end.call; [v,t]==[42,[1,2]]"
    };
    unsigned i; rb_handle graph,b;
    CT_CHECK(rb_define_native(scope->state,"rd_native",rd_native,c)==RB_OK);
    for (i=0;i<CT_COUNT(cases);++i) lp_true(scope,cases[i],NULL);
    CT_CHECK(c->calls==3);
    graph=ct_eval(scope,"t=[]; f=Fiber.new {->(x=(Fiber.yield(:arg)); saved) do; t<<x; if saved==nil; saved=proc {x}; redo; end; saved.call; ensure; if t.size==1; Fiber.yield(binding); end; end.call}; binding",NULL);
    lp_true(scope,"f.resume==:arg",&graph); b=ct_eval(scope,"f.resume(3)",&graph); rb_collect(scope->state);
    lp_true(scope,"x=42; saved.call==42",&b); rb_collect(scope->state);
    lp_true(scope,"f.resume==42 && t==[3,42] && f.alive?==false",&graph); lp_true(scope,"x==saved.call",&b);
    graph=ct_eval(scope,"class RdEnum; def each(); p=proc do |x=3; pass|; if pass==nil; pass=1; redo; end; x; ensure; if x==3; yield(binding); end; end; p.call; end; end; e=RdEnum.new.to_enum; binding",NULL);
    b=ct_eval(scope,"e.next",&graph); rb_collect(scope->state); lp_true(scope,"x=42; pass==1",&b);
    lp_true(scope,"begin; e.next; false; rescue StopIteration=>err; err.result==42; end",&graph);
}
static void rd_streams(rb_handle_scope *scope) {
    const uint32_t starts[]={12,256,65536}; unsigned i; rb_state *s=scope->state;
    for (i=0;i<CT_COUNT(starts);++i) {
        uint32_t at=starts[i],n=at+20,*w=calloc(n,sizeof(*w)); rb_code *c;
        uint32_t body[]={OP_CONST,1,0,0,OP_BRANCH_TRUE,0,at+16,0,OP_MOVE,0,1,0,OP_LOOP_CONTROL,0,at,RB_X_REDO,OP_FINISH,0,0,0};
        CT_CHECK(w); w[0]=OP_KEY_DEFAULT; w[2]=at; w[4]=OP_JUMP; w[6]=at; memcpy(w+at,body,sizeof(body));
        c=ct_code(scope,w,n,2,C_PROC); free(w); ct_constant(s,c,RB_TRUE);
        c->local_names=rb_mem(s,NULL,0,sizeof(rb_value)); CT_CHECK(c->local_names);
        rb_gc_store(s,&c->h,c->local_names,rb_intern(s,"k",1)); c->local_count=1;
        if (i==0) {
            const unsigned corrupt[][2]={{at+13,1},{at+14,0},{at+14,at-2},{at+14,at-4},{at+14,n},{2,4},{2,8},{2,0},{2,at+4},{2,1}}; unsigned j;
            for (j=0;j<CT_COUNT(corrupt);++j) {
                unsigned k=corrupt[j][0],old=c->words[k]; c->words[k]=corrupt[j][1];
                CT_CHECK(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION); rb_root_store(s,&s->pending_error,RB_NIL);
                lp_stream_run(scope,c,0,RB_NIL); c->words[k]=old;
            }
        }
        CT_CHECK(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK && rb_code_width(c)==(i==0 ? RB_CODE_MIN_WIDTH : i==1 ? 2u : 4u));
        lp_stream_run(scope,c,1,RB_TRUE);
    }
    {
        rb_handle p=ct_eval(scope,"proc {while true; begin; break 7; ensure; 1; end; end}",NULL);
        rb_code *c=((rb_proc *)rb_header_of(ct_value(scope,p)))->code; uint32_t pc; unsigned w=rb_code_width(c); unsigned char old[12],*args;
        for (pc=0;pc<c->word_count;pc+=4) if (rb_code_word(c,pc)==OP_LOOP_CONTROL) break;
        CT_CHECK(pc<c->word_count && rb_code_word(c,0)==OP_CONST); args=(unsigned char *)c->words+(pc+1)*w;
        memcpy(old,args,3*w); memset(args,0,3*w); args[2*w]=RB_X_REDO; lp_stream_run(scope,c,0,RB_NIL);
        memcpy(args,old,3*w); lp_stream_run(scope,c,1,rb_fixnum(7));
    }
}
static size_t rd_fault(size_t point,int persistent) {
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_handle proc,log,out,b;
    rb_array *marks; size_t start,calls; rb_status status;
    b=ct_eval(&scope,"t=[0,0]; p=->(x=[40],*rest,k:2,**keys; saved) do; t[0]=t[0]+1; if saved==nil; saved=binding; redo; end; x[0]+k; ensure; t[1]=t[1]+1; end; binding",NULL);
    proc=ct_eval(&scope,"p",&b); log=ct_eval(&scope,"t",&b); marks=ct_array(ct_value(&scope,log),2);
    CT_CHECK(rb_stack_reserve(s,512,48,32)==RB_OK); rb_collect(s); start=t.calls;
    if (point) { t.fail_at=start+point; t.persistent=persistent; }
    status=rb_call(&scope,proc,"call",0,NULL,&out); calls=t.calls-start;
    if (point) {
        CT_CHECK(status==RB_OOM && s->pending_error==s->core[RB_CORE_OOM] && marks->items[0]==marks->items[1]); ct_idle(s);
        t.no_positive=1; rb_collect(s); rb_collect(s); t.no_positive=0; t.fail_at=0; marks->items[0]=marks->items[1]=rb_fixnum(0);
        status=rb_call(&scope,proc,"call",0,NULL,&out);
    }
    CT_CHECK(status==RB_OK && marks->items[0]==rb_fixnum(2) && marks->items[1]==rb_fixnum(2)); ct_number(ct_value(&scope,out),42);
    ct_close(&t,&scope); return calls;
}
static size_t rd_tests(void) {
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); size_t i,n; rb_handle p; rb_value v; rb_proc *proc;
    rd_context c={&t,0,0}; rd_cases(&scope,&c); rd_streams(&scope);
    p=ct_eval(&scope,"->(x=0){x=x+1; if x<1024; redo; end; x}",NULL); proc=(rb_proc *)rb_header_of(ct_value(&scope,p));
    s->flags&=~RB_STRESS; CT_CHECK(rb_stack_reserve(s,256,16,16)==RB_OK && rb_push_proc(s,proc,0,0,RB_NO_INDEX)==RB_OK);
    t.no_positive=1; CT_CHECK(rb_run(s,0,&v)==RB_OK); t.no_positive=0; ct_number(v,1024); ct_close(&t,&scope);
    n=rd_fault(0,0); CT_CHECK(n); for (i=1;i<=n;++i) { (void)rd_fault(i,0); (void)rd_fault(i,1); }
    printf("Block redo: same invocation, default and cleanup entries, parked/native state and %zu execution denial checks passed\n",2*n);
    return 2*n;
}
