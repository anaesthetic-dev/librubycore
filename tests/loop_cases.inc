/* Included in the control suite: poisoned/moving allocator, public API and
 * internal VM share the same fixtures. C-side oracles, no reference process. */
static void lp_true(rb_handle_scope *scope, const char *text, const rb_handle *binding) {
    rb_handle h=ct_eval(scope,text,binding);
    if (ct_value(scope,h)!=RB_TRUE) { fprintf(stderr,"loop expectation false: %s\n",text); CT_CHECK(0); }
    ct_idle(scope->state); CT_CHECK(scope->state->current->handled_exception==RB_NIL);
}

static void lp_semantics(rb_handle_scope *scope) {
    static const char *const cases[]={
        "i=0; vs=[]; while i<2; v=while i==0; break 7; end; vs<<v; i=i+1; end; "
        "a=while false; hidden=9; end; b=until 0; other=10; end; c=while 0; break; end; d=until nil; break 42; end; "
        "[vs,a,b,c,d,hidden,other]==[[7,nil],nil,nil,nil,42,nil,nil]",
        "class LpTruth; def ==(x); raise('comparison'); end; def nil?(); raise('nil test'); end; end; o=LpTruth.new; "
        "a=while o; break 42; end; b=until o; break 9; end; [a,b]==[42,nil]",
        "def lp_flag(); raise('send'); end; def lp_pred(&b); b; end; lp_flag=false; a=while lp_flag do; break 9; end; "
        "b=while lp_pred() do; break 9; end; c=until true\nend; d=while nil; end; [a,b,c,d]==[nil,nil,nil,nil]",
        "def lp_y(); n=0; value=while yield() do; n=n+1; end; [value,n]; end; i=0; lp_y {i=i+1; i<3}==[nil,2] && i==3",
        "n=0; b=0; v=while (proc do; n=n+1; next(n<3); end).call do; b=b+1; end; [v,n,b]==[nil,3,2]",
        "n=0; b=0; v=until (lambda do; n=n+1; break(n>=3); end).call do; b=b+1; end; [v,n,b]==[nil,3,2]",
        "n=0; b=0; v=while (-> do; n=n+1; break(n<3); end).call do; b=b+1; end; [v,n,b]==[nil,3,2]",
        "n=0; b=0; v=until -> {n=n+1; break(n>=3)}.call do; b=b+1; end; [v,n,b]==[nil,3,2]",
        "def lp_call(); yield; end; n=0; b=0; v=while lp_call {n=n+1; break(n<3)} do; b=b+1; end; [v,n,b]==[nil,3,2]",
        "n=0; b=0; v=until (lp_call do; n=n+1; next(n>=3); end) do; b=b+1; end; [v,n,b]==[nil,3,2]",
        "n=0; t=[]; v=while begin; n=n+1; t<<n; if n==1; next(t<<9); end; if n==2; redo; end; break 42; true; "
        "end do; t<<8; end; [v,t]==[42,[1,9,2,8,3]]",
        "n=0; t=[]; v=until begin; n=n+1; t<<n; if n==1; next(t<<9); end; if n==2; redo; end; break 42; false; "
        "end do; t<<8; end; [v,t]==[42,[1,9,2,8,3]]",
        "v=while begin; break 7; true; end; raise('body'); end; v==7",
        "def lp_late(); false; end; ctx=binding; ctx.eval('lp_late=true'); v=while lp_late; lp_late=false; end; [v,lp_late]==[nil,true]",
        "ticks=0; l=->(x=(while true; ticks=ticks+1; break 40; end),z){x+z}; "
        "a=begin; l.call; 99; rescue ArgumentError; ticks; end; r=->(a=(until false; return 8; end)){9}; "
        "[a,l.call(2),l.call(1,2),ticks,r.call,r.call(1)]==[0,42,3,1,8,9]",
        "def lp_parent(a=(while true; break 40; end)); while true; x=proc {next 2}.call; "
        "y=[1].each {break 3}; z=-> {break 4}.call; break a+x+y+z; end; end; lp_parent==49",
        "class LpBase; def value(x,k:); x+k; end; end; class LpChild<LpBase; def value(...); "
        "while true; break proc {until false; break super(...); end}; end; end; end; p=LpChild.new.value(40,k:2); p.call==42",
        "log=[]; def lp_which(x); x; end; i=0; v=while lp_which(i<3); log<<i; "
        "def lp_which(x); false; end; i=i+1; end; [v,i,log]==[nil,1,[0]]",
        "def lp_expire(); binding; end; b=lp_expire; b.eval('j=0; v=while j<2; j=j+1; end; [v,j]')==[nil,2] && b.eval('j')==2",
        "def lp_order(t,n); t<<n; n; end; t=[]; v=while true; begin; break lp_order(t,1); ensure; "
        "lp_order(t,11); break lp_order(t,12); end; end; [t,v]==[[1,11,12],12]"
    };
    static const char *const escaping[]={"break 47","next 48","redo"};
    unsigned i; char source[1280];
    for (i=0;i<CT_COUNT(cases);++i) lp_true(scope,cases[i],NULL);
    ct_error(scope,"n=0; while proc do; n=n+1; next(n<2); end.call do; break; end",NULL,RB_CORE_ARGUMENT_ERROR);
    ct_error(scope,"n=0; until lambda do; n=n+1; break(n>=2); end.call do; break; end",NULL,RB_CORE_ARGUMENT_ERROR);
    for (i=0;i<CT_COUNT(escaping);++i) {
        const char *x=escaping[i];
        int n=snprintf(source,sizeof(source),
            "def lp_eval(); t=[]; while true; begin; eval('%s'); rescue SyntaxError; t<<1; end; "
            "begin; binding.eval('%s'); rescue SyntaxError; t<<2; end; "
            "[1].each {begin; binding.eval('%s'); rescue SyntaxError; t<<3; end}; "
            "l=-> {begin; binding.eval('%s'); rescue SyntaxError; t<<4; end; binding.eval('until nil; break 5; end')}; "
            "t<<l.call; break t; end; end; lp_eval()==[1,2,3,4,5]",x,x,x,x);
        CT_CHECK(n>0 && (size_t)n<sizeof(source)); lp_true(scope,source,NULL);
    }
}

/* Destinations, post-loop tails, counts, new operand and skipped ensure/body
 * tails are independent observables. The inner ensure calls ordinary Ruby.
 * Testing every until pairing is a project extension of the pinned sample. */
static void lp_origins(rb_handle_scope *scope) {
    enum { CHECK_AGAIN, BODY_AGAIN, LOOP_VALUE, RETURN_NEW, RETURN_OLD, RAISED };
    static const struct { const char *exit; unsigned route[3]; } rows[]={
        {"0",{CHECK_AGAIN,BODY_AGAIN,LOOP_VALUE}},
        {"return 7",{CHECK_AGAIN,BODY_AGAIN,RETURN_NEW}},
        {"break 7",{CHECK_AGAIN,BODY_AGAIN,LOOP_VALUE}},
        {"next 7",{CHECK_AGAIN,BODY_AGAIN,CHECK_AGAIN}},
        {"raise(old)",{RAISED,BODY_AGAIN,LOOP_VALUE}},
        {"proc {return 7}.call",{RETURN_OLD,BODY_AGAIN,LOOP_VALUE}},
        {"binding.eval('return 7')",{RETURN_OLD,BODY_AGAIN,LOOP_VALUE}},
        {"yield()",{RETURN_OLD,BODY_AGAIN,LOOP_VALUE}}
    };
    static const char *const actions[]={"next lp_note(t,3)","lp_note(t,3); redo","break lp_note(t,3)"};
    static const char *const outcomes[]={
        "[[nil,3,2],[1,3,1,4,5,6],nil]", "[[nil,3,3],[1,3,1,4,5,1,4,5,6],nil]",
        "[[3,1,1],[1,3,6],nil]", "[3,[1,3],nil]", "[7,[1,3],nil]", "[true,[1,3],nil]"
    };
    char text[1536]; unsigned r,a,invert; int n;
    (void)ct_eval(scope,"def lp_note(t,x); t<<x; x; end",NULL);
    for (invert=0;invert<2;++invert) for (r=0;r<CT_COUNT(rows);++r) for (a=0;a<CT_COUNT(actions);++a) {
        n=snprintf(text,sizeof(text),
            "def lp_row(t,old); c=0; b=0; v=%s begin; c=c+1; if $!!=nil; raise('leaked exception'); end; %s; end; "
            "b=b+1; begin; begin; if b==1; %s; end; ensure; lp_note(t,1); end; "
            "ensure; if b==1; %s; end; t<<4; end; t<<5; end; t<<6; [v,c,b]; end; "
            "t=[]; old=RuntimeError.new('old'); x=begin; lp_row(t,old) {break 7}; rescue=>e; e==old; end; "
            "[x,t,$!]==%s",invert?"until":"while",invert?"c>=3":"c<3",rows[r].exit,actions[a],outcomes[rows[r].route[a]]);
        CT_CHECK(n>0 && (size_t)n<sizeof(text)); lp_true(scope,text,NULL);
    }
    /* A return in the callback's OWN loop differs from a method local return,
     * even when the lambda return is consumed in the originating invocation. */
    for (r=0;r<2;++r) for (a=0;a<2;++a) {
        const char *want=a ? "[[9,3],[1,3,5,6]]" : (r ? "[[9,7],[1,3,6]]" : "[7,[1,3]]");
        n=snprintf(text,sizeof(text),
            "def lp_owner(t); p=%s do; b=0; v=while b<2; b=b+1; begin; if b==1; return 7; end; "
            "ensure; lp_note(t,1); if b==1; %s; end; end; end; t<<5; v; end; x=p.call; t<<6; [9,x]; end; "
            "t=[]; x=lp_owner(t); [x,t]==%s",r?"->":"proc",actions[a?2:0],want);
        CT_CHECK(n>0 && (size_t)n<sizeof(text)); lp_true(scope,text,NULL);
    }
}

static void lp_rescues(rb_handle_scope *scope) {
    static const char *const cases[]={
        "t=[]; original=RuntimeError.new('outer'); inner=RuntimeError.new('inner'); i=0; a=begin; raise(original); rescue; "
        "v=while begin; t<<$!; i<3; end; begin; raise(inner); rescue=>e; i=i+1; t<<e; if i==1; next; end; "
        "if i==2; redo; end; break 7; ensure; t<<$!; end; end; [v,$!,inner.cause]; end; "
        "[a,t,$!]==[[7,original,original],[original,inner,original,original,inner,original,inner,original],nil]",
        "t=[]; n=0; old=RuntimeError.new('retry'); v=begin; n=n+1; t<<$!; if n==1; raise(old); end; 42; "
        "rescue; while true; begin; retry; ensure; t<<$!; end; end; ensure; t<<$!; end; [v,n,t,$!]==[42,2,[nil,old,nil,nil],nil]",
        "n=0; c=0; t=[]; v=until begin; c=c+1; c>2; end; begin; n=n+1; t<<$!; if n==1; raise('again'); end; "
        "break 42; rescue; t<<$!.message; retry; ensure; t<<$!; end; end; [v,c,n,t,$!]==[42,1,2,[nil,'again',nil,nil],nil]",
        /* Re-raising the saved exception too early would enter the intervening
         * rescue from its protected body. Only an actually active rescue is a barrier. */
        "old=RuntimeError.new('old'); n=0; t=[]; x=begin; while n<2; n=n+1; begin; raise(old); ensure; "
        "begin; next; rescue; t<<1; end; end; end; false; rescue=>e; e==old; end; [x,n,t,$!]==[true,1,[],nil]",
        "def lp_wholly(t); begin; return 7; ensure; n=0; v=while n<3; begin; n=n+1; if n==1; redo; end; "
        "if n==2; next; end; break 9; ensure; lp_note(t,n); end; end; t<<v; end; t<<10; end; t=[]; [lp_wholly(t),t]==[7,[1,2,3,9]]"
    };
    static const char *const exits[]={"raise(old)","proc {return 99}.call","yield()"};
    char text[1024]; unsigned i;
    for (i=0;i<CT_COUNT(cases);++i) lp_true(scope,cases[i],NULL);
    for (i=0;i<CT_COUNT(exits);++i) {
        int n=snprintf(text,sizeof(text),
            "def lp_bar(t,old); b=0; c=0; v=while begin; c=c+1; t<<$!; c<3; end; b=b+1; "
            "begin; if b==1; %s; end; ensure; if b==1; begin; raise('inner'); rescue=>e; t<<e.cause; next; end; end; "
            "t<<2; end; end; [v,c,b]; end; old=RuntimeError.new('old'); t=[]; x=lp_bar(t,old){break 88}; "
            "[x,t,$!]==[[nil,3,2],[nil,%s,nil,2,nil],nil]",exits[i],i?"nil":"old");
        CT_CHECK(n>0 && (size_t)n<sizeof(text)); lp_true(scope,text,NULL);
    }
    /* Same return home, different origin: nested and shared rescue/ensure,
     * and a return in cleanup entered normally versus through a raise. */
    for (i=0;i<8;++i) {
        const char *setup=i<6?"raise(old); rescue;":"";
        const char *inside=i<6?"":i==6?"1; ensure;":"raise(old); ensure;";
        const char *original=i==2 || i==5?"next 7":"return 7";
        const char *action=i==0 || i==3 || i>=6?"next 3":"break 3";
        int shared=i>=3 && i<6;
        const char *want=i==6?"[100,[nil,1,nil,nil,nil,4],nil]":
            (i==0 || i==3 || i==7)?"[7,[nil,1,old,nil],nil]":"[103,[nil,1,old,nil,4],nil]";
        int n=snprintf(text,sizeof(text),
            "def lp_origin(t,old); c=0; v=while begin; c=c+1; t<<$!; c<2; end; t<<1; "
            "begin; %s%s%s t<<$!; %s; %sensure; t<<$!; %s; end; t<<99; end; "
            "t<<4; 100+(v||0); end; t=[]; old=RuntimeError.new('old'); [lp_origin(t,old),t,$!]==%s",
            shared?"":"begin; ",setup,inside,original,shared?"":"end; t<<98; ",action,want);
        CT_CHECK(n>0 && (size_t)n<sizeof(text)); lp_true(scope,text,NULL);
    }
}

static rb_status lp_bridge(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *context) {
    rb_state *s=scope->state; rb_fiber *f=s->current; ct_tracker *t=context;
    uint32_t frame=f->frame_count-2, id=f->frames[frame].handler, at=0;
    uint64_t invocation=f->frames[frame].invocation; size_t moves=t->moves; rb_value kept=RB_NIL;
    rb_status status; const char *text;
    (void)self; CT_CHECK(argc<=1 && id!=RB_NO_INDEX);
    if (!argc) {
        rb_frame *caller=&f->frames[frame]; uint32_t i,cleared=0;
        at=f->frames[frame].unwind_base+id;
        CT_CHECK(f->continuations[at].pending.kind==RB_X_LOOP_BREAK);
        kept=f->continuations[at].pending.value;
        ct_string(ct_array(kept,1)->items[0],"heap value");
        /* The protected body is already abandoned. Remove stale operand
         * temporaries so its fresh Array now depends on the pending edge. */
        for (i=caller->code->local_count;i<caller->nslot;++i) if (f->values[caller->base+i]==kept) {
            rb_root_store(s,&f->values[caller->base+i],RB_NIL); ++cleared;
        }
        CT_CHECK(cleared);
    }
    CT_CHECK(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK);
    CT_CHECK(t->moves==moves+3 && f->frames[frame].invocation==invocation);
    rb_collect(s);
    text=argc ? "return ['native'+' value']" : "begin; raise('nested'); rescue; until false; break 42; end; end";
    status=rb_eval(scope,text,strlen(text),argc ? args : NULL,out);
    CT_CHECK(f->frames[frame].invocation==invocation && f->frames[frame].handler==id);
    rb_collect(s);
    if (argc) {
        CT_CHECK(status==RB_TRANSFER && f->transfer.kind==RB_X_RETURN && f->transfer.target.invocation==invocation);
        ct_string(ct_array(f->transfer.value,1)->items[0],"native value");
    } else {
        CT_CHECK(status==RB_OK && f->continuations[at].pending.kind==RB_X_LOOP_BREAK);
        CT_CHECK(f->continuations[at].pending.value==kept); ct_number(ct_value(scope,*out),42);
        ct_string(ct_array(kept,1)->items[0],"heap value");
    }
    return status;
}

static void lp_retained(rb_handle_scope *scope, ct_tracker *t) {
    rb_state *s=scope->state; rb_handle graph,park; unsigned i; char text[512];
    CT_CHECK(rb_define_native(s,"lp_bridge",lp_bridge,t)==RB_OK);
    lp_true(scope,"def lp_heap(); while true; begin; break ['heap'+' value']; ensure; lp_bridge; end; end; end; lp_heap==['heap value']",NULL);
    lp_true(scope,"def lp_dyn(t); i=0; while i<2; i=i+1; begin; lp_bridge(binding); ensure; t<<4; next; end; end; t<<9; 0; end; "
                  "t=[]; x=lp_dyn(t); [x,t]==[['native value'],[4]]",NULL);
    graph=ct_eval(scope,"def lp_graph(); i=0; bs=[]; while i<2; bs<<binding; i=i+1; end; "
        "if false; spare=1; end; [bs,proc {i},proc {|x| i=x}]; end; g=lp_graph; binding",NULL);
    rb_collect(s); rb_collect(s);
    lp_true(scope,"g[0][0].eval('i=40; spare=2'); [g[1].call,g[0][1].eval('i+spare'),g[2].call(41),g[0][0].eval('i+spare')]==[40,42,41,43]",&graph);
    graph=ct_eval(scope,"def lp_first(); n=1; v=while true; begin; break 40; ensure; b=binding; b.eval('n=2; spare=3'); "
        "end; end; if false; spare=0; end; [v+n,b]; end; g=lp_first; binding",NULL);
    rb_collect(s); lp_true(scope,"g[0]==42 && g[1].eval('n+spare')==5",&graph);

    /* Outer raise and inner next are simultaneously parked. The old exception
     * is visible in the child, never main. Inner break must run the outer tail. */
    graph=ct_eval(scope,"t=[]; old=RuntimeError.new('old'); f=Fiber.new {begin; begin; raise(old); ensure; i=0; "
        "v=until i>=3; i=i+1; begin; if i==1; next; end; break ['v'+'alue']; "
        "ensure; t<<$!; if i==1; t<<Fiber.yield(binding); end; t<<i; end; end; t<<v; t<<$!; end; rescue=>e; e==old; end}; binding",NULL);
    park=ct_eval(scope,"f.resume",&graph); rb_collect(s); rb_collect(s);
    lp_true(scope,"f.alive? && t==[old] && $!==nil",&graph);
    lp_true(scope,"i==1",&park);
    lp_true(scope,"f.resume(8) && f.alive?==false && t==[old,8,1,old,2,['value'],old] && $!==nil",&graph);
    for (i=0;i<2;++i) {
        int n=snprintf(text,sizeof(text),
            "def lp_sleep(t); b=0; v=while b<1; b=b+1; begin; %s; ensure; Fiber.yield(1); next; end; end; t<<9; v; end; "
            "t=[]; f=Fiber.new {lp_sleep(t)}; binding",i?"proc {return 7}.call":"return 7");
        CT_CHECK(n>0 && (size_t)n<sizeof(text)); graph=ct_eval(scope,text,NULL);
        lp_true(scope,"f.resume==1 && f.alive? && t==[]",&graph); rb_collect(s);
        lp_true(scope,i?"f.resume==7 && t==[] && f.alive?==false":"f.resume==nil && t==[9] && f.alive?==false",&graph);
    }
    graph=ct_eval(scope,"class LpEnum; def each(t); i=0; v=while i<3; i=i+1; begin; if i==1; next; end; "
        "break ['held'+' enum']; ensure; t<<i; yield(binding); end; end; if false; spare=0; end; t<<9; v; end; end; "
        "t=[]; e=LpEnum.new.to_enum(:each,t); binding",NULL);
    park=ct_eval(scope,"e.next",&graph); lp_true(scope,"i==1 && spare==nil",&park);
    (void)ct_eval(scope,"spare=40",&park); rb_collect(s); rb_collect(s);
    lp_true(scope,"e.next.eval('i+spare')==42 && t==[1,2]",&graph); rb_collect(s);
    lp_true(scope,"begin; e.next; false; rescue StopIteration=>x; x.result==['held enum'] && t==[1,2,9]; end",&graph);
    lp_true(scope,"i+spare==42",&park);
}

static rb_code *lp_method(rb_handle_scope *scope, const char *text) {
    rb_state *s=scope->state; rb_code *code=NULL; uint32_t i; rb_value source=rb_string_new(s,text,strlen(text));
    CT_CHECK(source!=RB_UNDEF); (void)ct_root(scope,source);
    CT_CHECK(rb_compile_text(s,source,NULL,&code)==RB_OK && code); (void)ct_root(scope,rb_heap_value(code));
    for (i=0;i<code->constant_count;++i) if (rb_type(code->constants[i],RB_T_CODE)) {
        rb_code *child=(rb_code *)rb_header_of(code->constants[i]); CT_CHECK(child->flags & C_METHOD); return child;
    }
    CT_CHECK(0); return NULL;
}

static rb_code *lp_stream(rb_handle_scope *scope, uint32_t at, uint32_t slot) {
    uint32_t tail[]={OP_LOOP_ENTER,0,0,0, OP_CONST,slot,0,0, OP_BRANCH_FALSE,slot,at+20,0,
        OP_LOOP_CONTROL,slot,0,RB_X_LOOP_BREAK, OP_JUMP,0,at+4,0, OP_LOOP_LEAVE,0,0,0, OP_FINISH,0,0,0};
    rb_handler h={at+4,at+12,at+20,RB_NO_INDEX,RB_H_LOOP,0,0,at+24};
    rb_state *s=scope->state; rb_code *c; uint32_t count=at+CT_COUNT(tail), *w=calloc(count,sizeof(*w));
    CT_CHECK(w && at>=4); w[0]=OP_JUMP; w[2]=at; memcpy(w+at,tail,sizeof(tail));
    c=ct_code(scope,w,count,slot+1,C_METHOD); free(w); ct_constant(s,c,rb_fixnum(42));
    c->handlers=rb_mem(s,NULL,0,sizeof(h)); CT_CHECK(c->handlers); c->handlers[0]=h;
    c->handler_count=c->unwind_reserve=1; return c;
}

static void lp_stream_run(rb_handle_scope *scope, rb_code *c, int good, rb_value want) {
    rb_state *s=scope->state; rb_target home={0,0}; rb_value v=RB_UNDEF;
    CT_CHECK(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    if (good) { CT_CHECK(rb_run(s,0,&v)==RB_OK && v==want); }
    else { CT_CHECK(rb_run(s,0,&v)==RB_EXCEPTION); ct_exception(s,s->pending_error,RB_CORE_RUNTIME_ERROR); }
    ct_idle(s); CT_CHECK(s->current->handled_exception==RB_NIL); rb_root_store(s,&s->pending_error,RB_NIL);
}

static void lp_streams(rb_handle_scope *scope) {
    static const uint32_t pcs[]={4,256,65536},slots[]={1,256,65536};
    static const struct { uint32_t word,value; } corrupt[]={
        {5,1},{6,2},{7,1},                           /* entry id, invalid first-entry mode, reserved */
        {13,2},{14,18},{15,1},                       /* condition operand/target/reserved */
        {17,2},{18,1},{18,UINT32_MAX},{19,RB_X_RETURN},{19,UINT32_MAX},{19,RB_X_LOOP_REDO}, /* redo's nonzero operand */
        {21,1},{22,4},{24,OP_ENTER},{25,1},{26,1},{27,1}, /* backedge and normal exit */
        {2,16},{2,24},{4,OP_ENTER}                   /* inactive destinations and mixed region kinds */
    };
    static const unsigned wrong_region[]={OP_LOOP_LEAVE,OP_LEAVE,OP_END_ENSURE,OP_RETRY,OP_RESCUE_BODY};
    rb_state *s=scope->state; rb_code *c; unsigned i; rb_handler *h,saved;
    for (i=0;i<CT_COUNT(pcs);++i) {
        c=lp_stream(scope,pcs[i],slots[i]); CT_CHECK(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
        CT_CHECK(rb_code_width(c)==(i==0 ? RB_CODE_MIN_WIDTH : i==1 ? 2u : 4u));
        lp_stream_run(scope,c,1,rb_fixnum(42)); rb_gc_store(s,&c->h,&c->constants[0],RB_FALSE);
        lp_stream_run(scope,c,1,RB_NIL);
        /* A false first test would skip the body. Return a distinct witness
         * register, initially nil, written only by the body on post-test entry. */
        c=lp_stream(scope,pcs[i],slots[i]); c->words[pcs[i]+2]=1;
        c->words[pcs[i]+12]=OP_CONST; c->words[pcs[i]+13]=c->words[pcs[i]+25]=c->register_count++;
        c->words[pcs[i]+14]=c->words[pcs[i]+15]=0;
        rb_gc_store(s,&c->h,&c->constants[0],RB_FALSE); CT_CHECK(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
        lp_stream_run(scope,c,1,RB_FALSE);
    }
    c=lp_stream(scope,4,1); h=c->handlers; saved=*h;
    /* A first-entry break cannot make a malformed, skipped test acceptable. */
    c->words[6]=1; c->words[14]=20; lp_stream_run(scope,c,0,RB_UNDEF);
    c->words[6]=0; c->words[14]=h->entry_pc;
    for (i=0;i<CT_COUNT(corrupt);++i) {
        uint32_t at=corrupt[i].word, old=c->words[at]; c->words[at]=corrupt[i].value;
        lp_stream_run(scope,c,0,RB_UNDEF); c->words[at]=old;
    }
    for (i=0;i<CT_COUNT(wrong_region);++i) {
        uint32_t old[4]; memcpy(old,c->words+16,sizeof(old)); memset(c->words+16,0,sizeof(old));
        c->words[16]=wrong_region[i]; lp_stream_run(scope,c,0,RB_UNDEF); memcpy(c->words+16,old,sizeof(old));
    }
    for (i=0;i<9;++i) {
        switch (i) {
        case 0: h->value_slot=2; break;
        case 1: h->kind=RB_H_ENSURE; break;
        case 2: h->transfer_mask=1; break;
        case 3: h->next=0; break;
        case 4: h->start_pc=4; break;
        case 5: h->end_pc=h->start_pc; break;
        case 6: h->entry_pc=h->end_pc+1; break;
        case 7: h->resume_pc=c->word_count; break;
        default: c->unwind_reserve=0; break;
        }
        CT_CHECK(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION); rb_root_store(s,&s->pending_error,RB_NIL);
        lp_stream_run(scope,c,0,RB_UNDEF); *h=saved; c->unwind_reserve=1;
    }
    lp_stream_run(scope,c,1,rb_fixnum(42));
    /* A valid handler ID in the same invocation still cannot skip the nearest
     * loop. Rewrite ONLY that ID in genuine relocatable frontend output. */
    c=lp_method(scope,"def lp_nested(); while true; until nil; break 42; end; break 9; end; late=1; 9; end");
    CT_CHECK(c->handler_count==2 && c->handlers[1].next==0 && c->handlers[1].value_slot>=c->local_count);
    for (i=0;i<c->word_count;i+=4) if (rb_code_word(c,i)==OP_LOOP_CONTROL && rb_code_word(c,i+2)==1) break;
    CT_CHECK(i<c->word_count && rb_code_word(c,i+1)>=c->local_count && rb_code_word(c,i+1)<c->register_count);
    {
        unsigned width=rb_code_width(c); unsigned char *operand=(unsigned char *)c->words+(i+2)*width;
        unsigned char old[4]; memcpy(old,operand,width); memset(operand,0,width);
        lp_stream_run(scope,c,0,RB_UNDEF); memcpy(operand,old,width);
    }
    lp_stream_run(scope,c,1,rb_fixnum(9));
}

static void lp_progress(void) {
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_target home={0,0};
    rb_code *method=lp_method(&scope,"def lp_work(); i=0; until i>=1024; begin; i=i+1; next; ensure; 1; end; end; i; end");
    rb_value value=RB_NIL; uint64_t cycles; size_t calls;
    s->flags&=~RB_STRESS; CT_CHECK(rb_stack_reserve(s,256,16,16)==RB_OK);
    CT_CHECK(rb_push_code(s,method,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    rb_collect(s); cycles=s->collections; s->gc.debt=4096; rb_gc_step(s,1); CT_CHECK(s->gc.phase!=RB_GC_IDLE);
    calls=t.calls; t.no_positive=1; CT_CHECK(rb_run(s,0,&value)==RB_OK); t.no_positive=0;
    ct_number(value,1024); CT_CHECK(t.calls==calls && s->collections>cycles && s->gc.phase==RB_GC_IDLE);
    ct_close(&t,&scope);
}

/* Separate acquisition of all three frame vectors from first Binding in an
 * executing ensure. Existing Array slots record cleanup without growing. */
static size_t lp_denial_trial(unsigned materialize, size_t point, int persistent) {
    static const char text[]="def lp_den(log); begin; v=while true; begin; break 42; ensure; "
        "log<<1; binding; log<<2; end; end; ensure; log<<3; end; v; end";
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_fiber *f=s->current;
    rb_code *method=lp_method(&scope,text); rb_target home={0,0}; rb_array *log;
    rb_status status; rb_value value=RB_NIL; size_t before,calls; unsigned i; uint32_t roots;
    log=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*log),RB_CORE_ARRAY); CT_CHECK(log); (void)ct_root(&scope,rb_heap_value(log));
    log->items=rb_mem(s,NULL,0,8*sizeof(rb_value)); CT_CHECK(log->items);
    log->capacity=8; for (i=0;i<8;++i) log->items[i]=RB_NIL;
    CT_CHECK(rb_stack_reserve(s,materialize?512:1,materialize?16:0,materialize?16:0)==RB_OK);
    rb_root_store(s,&f->values[0],rb_heap_value(log)); f->value_count=1; roots=s->root_count;
    if (materialize) {
        CT_CHECK(rb_push_code(s,method,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,1,0,RB_NO_INDEX)==RB_OK);
        CT_CHECK(f->frames[0].flags & RB_F_LAZY_ENV);
    }
    before=t.calls; if (point) { t.fail_at=before+point; t.persistent=persistent; }
    status=materialize ? rb_run(s,0,&value) : rb_push_code(s,method,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,1,0,RB_NO_INDEX);
    calls=t.calls-before; CT_CHECK(status==(point ? RB_OOM : RB_OK));
    if (point) {
        CT_CHECK(!f->frame_count && !f->cont_count && f->value_count==1 && !f->open_upvalues);
        CT_CHECK(f->transfer.kind==RB_X_NONE && f->handled_exception==RB_NIL && s->pending_error==s->core[RB_CORE_OOM]);
        CT_CHECK(s->root_count==roots && scope.token==s->scope_token);
        CT_CHECK(log->length==(materialize?2u:0u));
        if (materialize) { ct_number(log->items[0],1); ct_number(log->items[1],3); }
        t.no_positive=1; rb_collect(s); rb_collect(s); t.no_positive=0; t.fail_at=0;
        rb_root_store(s,&s->pending_error,RB_NIL);
        CT_CHECK(rb_push_code(s,method,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,1,0,RB_NO_INDEX)==RB_OK);
    }
    if (point || !materialize) CT_CHECK(rb_run(s,0,&value)==RB_OK);
    ct_number(value,42); CT_CHECK(log->length==3u+(materialize && point ? 2u : 0u));
    for (i=0;i<3;++i) ct_number(log->items[log->length-3+i],i+1);
    f->value_count=0; rb_request_clear(s); ct_close(&t,&scope); return calls;
}

#include "modifier_cases.inc"
static void posttest_cases(rb_handle_scope *scope) {
#define PT(name,source,want) lp_true(scope,"(" source ")==" want,NULL);
#include "posttest_cases.inc"
#undef PT
    lp_true(scope,"def pt_native(); begin; break ['heap'+' value']; ensure; lp_bridge; end while false; end; pt_native==['heap value']",NULL);
    {
        rb_handle b=ct_eval(scope,"f=Fiber.new {begin; break ['heap'+' result']; ensure; Fiber.yield(binding); end until true}; binding",NULL);
        rb_handle suspended=ct_eval(scope,"f.resume",&b);
        rb_collect(scope->state); rb_collect(scope->state);
        lp_true(scope,"f.alive?",&suspended); lp_true(scope,"f.resume==['heap result']",&b);
    }
    puts("Post-test loops: first entry, body/test transfers, grouped forms, retained and native cleanup passed");
}
#include "for_cases.inc"
#include "block_redo_cases.inc"
#include "cross_redo_cases.inc"
static size_t lp_tests(void) {
    ct_tracker t={0}; rb_handle_scope scope; unsigned m; int persistent; size_t total=0,point,count;
    (void)ct_open(&t,&scope); lp_semantics(&scope); lp_origins(&scope); lp_rescues(&scope);
    lp_retained(&scope,&t); lp_streams(&scope); modifier_cases(&scope); posttest_cases(&scope); fr_cases(&scope,&t); ct_close(&t,&scope); lp_progress();
    for (m=0;m<2;++m) {
        count=lp_denial_trial(m,0,0); CT_CHECK(m ? count>=5 : count==3);
        for (persistent=0;persistent<2;++persistent) for (point=1;point<=count;++point) {
            (void)lp_denial_trial(m,point,persistent); ++total;
        }
    }
    printf("Prefix loops: scope, origin routing, rescue/retry, suspended/native values, allocation-free GC progress and %zu execution denial checks passed\n",total);
    count=fr_denial(0,0); CT_CHECK(count); for (point=1;point<=count;++point) for (persistent=0;persistent<2;++persistent) (void)fr_denial(point,persistent);
    printf("Scalar for: dispatch, lexical owner, redo, retained/native resume and %zu execution denial checks passed\n",count*2);
    total+=count*2;
    total+=rd_tests();
    total+=xr_tests();
    return total;
}
