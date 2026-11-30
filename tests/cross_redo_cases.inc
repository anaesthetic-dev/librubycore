/* Reenter both public runners with the selected block/loop below the native
 * boundary. The pending root and logical destination must survive a move and GC. */
typedef struct xr_context { ct_tracker *tracker; unsigned transfers, returns; } xr_context;
static rb_status xr_native(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *ctx) {
    xr_context *x=ctx; rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status;
    uint32_t top=f->frame_count,at=top-2,pc; rb_frame owner=f->frames[at]; size_t moves=x->tracker->moves;
    rb_handle busy; int64_t loop; (void)self;
    CT_CHECK(argc==3 && rb_get_integer(scope,args[2],&loop)==RB_OK && owner.handler!=RB_NO_INDEX);
    pc=loop ? owner.code->handlers[owner.handler].end_pc : owner.code->handlers[owner.handler].start_pc;
    CT_CHECK(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK && x->tracker->moves==moves+3);
    rb_collect(s); status=loop ? rb_call(scope,args[0],"call",0,NULL,out) : rb_eval(scope,"p.call",6,args+1,out);
    CT_CHECK(s->current==f && f->frame_count==top && f->frames[at].invocation==owner.invocation);
    if (status==RB_TRANSFER) {
        CT_CHECK(f->transfer.kind==RB_X_REDO && f->transfer.target.fiber==f->identity &&
            f->transfer.target.invocation==owner.invocation && f->transfer.origin_pc==pc && ct_value(scope,*out)==RB_NIL);
        CT_CHECK(rb_eval(scope,"raise('unreachable')",20,NULL,&busy)==RB_TRANSFER);
        rb_collect(s); ++x->transfers; return RB_OK; /* a native return cannot swallow the restart */
    }
    CT_CHECK(status==RB_OK); ++x->returns; return status;
}
static void xr_semantics(rb_handle_scope *scope,xr_context *ctx) {
    rb_handle graph,b,froot; rb_fiber *f; uint32_t i,j,found=0;
    CT_CHECK(rb_define_native(scope->state,"xr_enter",xr_native,ctx)==RB_OK);
    lp_true(scope,"n=0; t=[]; r=->(x=(t<<:arg; 40)) do; t<<x; p=->(k:(begin; n=n+1; redo if n==1; 1; end)){k}; x+xr_enter(p,binding,0); ensure; x=x+1; t<<:out; end.call; [r,t]==[42,[:arg,40,:out,41,:out]]",NULL);
    lp_true(scope,"n=0; t=[]; i=0; r=while (i=i+1)<2; t<<i; p=->(v=(begin; n=n+1; redo if n==1; 42; end)){v}; break xr_enter(p,binding,1); end; [r,t]==[42,[1,1]]",NULL);
    CT_CHECK(ctx->transfers==2 && ctx->returns==2);
    lp_true(scope,"t=[]; n=0; p=nil; f=->(x){t<<x; if x==1; p=->(v=(begin; n=n+1; redo if n==1; 7; end)){v}; else; p.call; end}; f.call(1); [f.call(2),t]==[7,[1,2,2]]",NULL);
    lp_true(scope,"t=[]; n=0; v=proc {t<<:owner; p=->(v=(begin; n=n+1; redo if n==1; 7; end)){v}; proc {while true; t<<:loop; begin; break p.call; ensure; t<<:out; end; end}.call}.call; [v,t]==[7,[:owner,:loop,:out,:loop,:out]]",NULL);
    lp_true(scope,"t=[]; n=0; r=proc {t<<:owner; p=->(v=(begin; n=n+1; redo if n==1; 7; end)){v}; [4].detect {|x| t<<x; return 9 if (t<<:guard; false); p.call}}.call; [r,t]==[4,[:owner,4,:guard,:owner,4,:guard]]",NULL);
    lp_true(scope,"n=0; t=[]; r=proc {t<<:owner; p=->(x=(begin; n=n+1; redo if n==1; 3; end)){x}; Fiber.new {begin; p.call; ensure; t<<:exit; end}.resume}.call; [r,t]==[3,[:owner,:exit,:exit]]",NULL);
    /* Without any local catch entry, neither an expired activation nor the
     * resumer's live activation can be used. This is our embedding outcome. */
    b=ct_eval(scope,"p=proc {->(v=(begin; redo; 3; end)){v}}.call; binding",NULL); rb_collect(scope->state);
    lp_true(scope,"begin; p.call; false; rescue LocalJumpError=>e; e.message=='unexpected redo'; end",&b);
    lp_true(scope,"n=0; t=[]; r=proc {n=n+1; p=->(v=(begin; redo if n==1; 3; end)){v}; f=Fiber.new {p.call}; begin; f.resume; rescue LocalJumpError; t<<f.alive?; end; n}.call; [r,t]==[1,[false]]",NULL);
    lp_true(scope,"x=9; i=0; f=Fiber.new {r=proc {i=i+1; class XrScope; module Inner; x=7; redo if Fiber.yield(x); end; end}.call; [r,i,x]}; [f.resume,f.resume(true),f.resume(false)]==[7,7,[nil,2,9]]",NULL);
    lp_true(scope,"r=3; r=class XrSkip; redo if false; end if true while false; r==3",NULL);
    ct_error(scope,"begin; class XrMiss; redo; end; end if false; 1 while false",NULL,RB_CORE_SYNTAX_ERROR);
    ct_error(scope,"proc {class << self; ->(v=(begin; redo; 3; end)){v}; end}",NULL,RB_CORE_SYNTAX_ERROR);
    ct_error(scope,"proc {def xr_barrier(v=(begin; redo; 3; end)); v; end}",NULL,RB_CORE_SYNTAX_ERROR);
    /* The origin is parked in a default's ensure, below which a distinct
     * invocation owns closed locals. Observe both before and after collection. */
    graph=ct_eval(scope,"t=[]; n=0; f=Fiber.new {->(x=3) {t<<x; p=->(z=(begin; n=n+1; if n==1; begin; redo; ensure; Fiber.yield(binding); end; end; 2; end)){z}; x+p.call}.call}; binding",NULL);
    b=ct_eval(scope,"f.resume",&graph); froot=ct_eval(scope,"f",&graph); f=(rb_fiber *)rb_header_of(ct_value(scope,froot));
    for(i=0;i<f->frame_count;++i) for(j=f->frames[i].handler;j!=RB_NO_INDEX;j=f->frames[i].code->handlers[j].next) {
        rb_transfer tr=f->continuations[f->frames[i].unwind_base+j].pending;
        if(tr.kind==RB_X_REDO) {
            uint32_t k=0; while(k<i && f->frames[k].invocation!=tr.target.invocation) ++k;
            CT_CHECK(k<i && tr.target.fiber==f->identity && tr.origin_pc>0 && rb_code_word(f->frames[k].code,tr.origin_pc)==OP_CONST); ++found;
        }
    }
    CT_CHECK(found==1); rb_collect(scope->state); lp_true(scope,"x=40; n==1",&b); rb_collect(scope->state);
    lp_true(scope,"f.resume==42 && t==[3,40] && f.alive?==false",&graph); lp_true(scope,"x==40 && n==2",&b);
    graph=ct_eval(scope,"class XrEnum; def each(); n=0; ->(x=3) {p=->(v=(begin; n=n+1; if n==1; begin; redo; ensure; yield(binding); end; end; 2; end)){v}; x+p.call}.call; end; end; e=XrEnum.new.to_enum; binding",NULL);
    b=ct_eval(scope,"e.next",&graph); rb_collect(scope->state); lp_true(scope,"x=40; n==1",&b);
    lp_true(scope,"begin; e.next; false; rescue StopIteration=>err; err.result==42; end",&graph);
}
static void xr_streams(rb_handle_scope *scope,ct_tracker *t) {
    const uint32_t starts[]={12,256,65536},outer[]={OP_OUTER_REDO,0,0,0,OP_FINISH,0,0,0};
    rb_state *s=scope->state; rb_target home={0,0}; rb_code *source=ct_code(scope,outer,8,1,C_CLASS);
    uint32_t i; rb_value out;
    lp_stream_run(scope,source,0,RB_NIL); source->h.flags|=RB_CODE_REDO_CATCH;
    for (i=1;i<=3;++i) { source->words[i]=1; lp_stream_run(scope,source,0,RB_NIL); source->words[i]=0; }
    source->flags=C_PROC; lp_stream_run(scope,source,0,RB_NIL); source->flags=C_CLASS;
    CT_CHECK(rb_code_pack(s,source)==RB_OK);
    for (i=0;i<CT_COUNT(starts);++i) {
        uint32_t pc=starts[i],n=pc+8,*w=calloc(n,sizeof(*w)); rb_code *owner;
        CT_CHECK(w); w[0]=OP_KEY_DEFAULT; w[2]=pc; w[4]=OP_JUMP; w[6]=pc;
        w[pc]=OP_CONST; w[pc+4]=OP_FINISH;
        owner=ct_code(scope,w,n,1,C_PROC); free(w); ct_constant(s,owner,rb_fixnum(42));
        owner->h.flags|=RB_CODE_REDO_CATCH; CT_CHECK(rb_code_pack(s,owner)==RB_OK);
        CT_CHECK((owner->words[0]&255u)==(RB_CODE_FORCE_WIDE ? RB_I_WIDE32 : OP_KEY_DEFAULT+(pc/4>255 ? RB_I_AD : 0u)));
        CT_CHECK(rb_push_code(s,owner,NULL,NULL,RB_NIL,home,0,0,RB_NO_INDEX)==RB_OK);
        /* Model the caller paused just past its first body instruction, with
         * an empty result slot. Only a restart at the full word PC fills it. */
        s->current->frames[0].pc=pc+4;
        CT_CHECK(rb_push_code(s,source,NULL,NULL,RB_NIL,home,0,0,RB_NO_INDEX)==RB_OK);
        t->no_positive=1; CT_CHECK(rb_run(s,0,&out)==RB_OK && out==rb_fixnum(42)); t->no_positive=0; ct_idle(s);
    }
    {   /* Even an otherwise valid origin cannot jump out past its own loop. */
        rb_code *c=lp_stream(scope,4,1); c->flags=C_CLASS; c->h.flags|=RB_CODE_REDO_CATCH;
        c->words[16]=OP_OUTER_REDO; c->words[17]=c->words[18]=c->words[19]=0; lp_stream_run(scope,c,0,RB_NIL);
    }
}
static size_t xr_fault(size_t point,int persistent) {
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_handle b,p,out,h;
    size_t start,calls; rb_status status; rb_array *marks;
    b=ct_eval(&scope,"t=[0,0]; p=->(x=40) do; q=->(k:(begin; t[0]=t[0]+1; redo if t[0]==1; 2; end)){k}; x+q.call; ensure; t[1]=t[1]+1; end; binding",NULL);
    p=ct_eval(&scope,"p",&b); h=ct_eval(&scope,"t",&b); marks=ct_array(ct_value(&scope,h),2);
    CT_CHECK(rb_stack_reserve(s,512,32,32)==RB_OK); rb_collect(s); start=t.calls;
    if(point){t.fail_at=start+point; t.persistent=persistent;}
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    if(point){
        CT_CHECK(status==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]); ct_idle(s);
        t.no_positive=1; rb_collect(s); rb_collect(s); t.no_positive=0; t.fail_at=0;
        marks->items[0]=marks->items[1]=rb_fixnum(0); status=rb_call(&scope,p,"call",0,NULL,&out);
    }
    CT_CHECK(status==RB_OK && marks->items[0]==rb_fixnum(2) && marks->items[1]==rb_fixnum(2)); ct_number(ct_value(&scope,out),42);
    ct_close(&t,&scope); return calls;
}
static size_t xr_tests(void) {
    ct_tracker t={0}; rb_handle_scope scope; xr_context ctx={&t,0,0}; size_t n,i;
    (void)ct_open(&t,&scope); xr_semantics(&scope,&ctx); xr_streams(&scope,&t); ct_close(&t,&scope);
    n=xr_fault(0,0); CT_CHECK(n); for(i=1;i<=n;++i){(void)xr_fault(i,0); (void)xr_fault(i,1);}
    printf("Cross-code redo: live destinations, parked and native boundaries and %zu execution denial checks passed\n",2*n); return 2*n;
}
