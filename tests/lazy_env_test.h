/* Uses the existing poisoned/moving GC-frame allocator and fixtures. */
static void le_entries_and_depths(void) {
    gf_tracker t={0}; rb_state *s=gf_open(&t); rb_handle_scope scope;
    rb_code *method,*block,*outer_code; rb_env *outer; rb_proc proc={0};
    rb_handle binding; size_t before; uint64_t serial; unsigned i;
    static const uint32_t words[]={OP_GET,2,1,0, OP_SET,2,1,0, OP_GET,2,2,0};
    GF_CHECK(rb_scope_open(s,&scope)==RB_OK);
    method=gf_code(&scope,"lazy_method",2,4,0); method->flags=C_METHOD;
    block=gf_code(&scope,"lazy_block",2,4,0); block->flags=C_PROC;
    outer_code=gf_code(&scope,"lazy_outer",1,4,0); gf_push(s,outer_code,NULL);
    rb_local_set(s,0,0,rb_fixnum(71)); GF_CHECK(rb_materialize_binding(s,0,&binding)==RB_OK);
    outer=s->current->frames[0].env;
    GF_CHECK(rb_stack_reserve(s,32,8,8)==RB_OK); before=t.positive; serial=s->next_identity;
    proc.h.type=RB_T_PROC; proc.code=block; proc.env=outer; proc.self=proc.block=RB_NIL;
    for (i=0;i<1024;++i) {
        gf_push(s,method,NULL);
        GF_CHECK((s->current->frames[1].flags & RB_F_LAZY_ENV) && !s->current->frames[1].env);
        rb_local_set(s,1,0,rb_fixnum(9)); GF_CHECK(rb_local_get(s,1,0)==rb_fixnum(9)); gf_pop(s);
        GF_CHECK(rb_push_proc(s,&proc,0,0,RB_NO_INDEX)==RB_OK);
        GF_CHECK((s->current->frames[1].flags & RB_F_LAZY_ENV) && s->current->frames[1].env==outer);
        rb_local_set(s,1,0,rb_fixnum(8)); rb_local_set(s,1,1,rb_fixnum(10));
        GF_CHECK(rb_local_get(s,1,0)==rb_fixnum(8) && rb_local_get(s,1,1)==rb_fixnum(10));
        GF_CHECK(outer->cells[0]->closed==rb_fixnum(71)); gf_pop(s);
    }
    GF_CHECK(t.positive==before && s->next_identity==serial+2048);
    block->words=rb_mem(s,NULL,0,sizeof(words)); GF_CHECK(block->words);
    memcpy(block->words,words,sizeof(words)); block->word_count=12;
    gf_push(s,block,outer); rb_local_set(s,1,0,rb_fixnum(9));
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH && s->current->values[s->current->frames[1].base+2]==rb_fixnum(71));
    rb_root_store(s,&s->current->values[s->current->frames[1].base+2],rb_fixnum(72));
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH && rb_local_get(s,0,0)==rb_fixnum(72));
    GF_CHECK(rb_capture_environment(s,1)==RB_OK); GF_CHECK(s->current->frames[1].env->outer==outer);
    gf_push(s,block,s->current->frames[1].env); s->current->frames[2].pc=8;
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH && s->current->values[s->current->frames[2].base+2]==rb_fixnum(72));
    GF_CHECK(rb_materialize_binding(s,2,&binding)==RB_OK);
    GF_CHECK(rb_local_get(s,1,0)==rb_fixnum(9) && rb_local_get(s,0,0)==rb_fixnum(72));
    gf_pop(s); gf_pop(s); gf_pop(s);
    GF_CHECK(rb_scope_close(&scope)==RB_OK); gf_close(s,&t);
    puts("Lazy environments: 2048 noncapturing entries allocate no ENV; own/outer/depth stores passed");
}

static rb_status le_native_materialize(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                       const rb_handle *args, rb_handle *out, void *context) {
    gf_tracker *t=context; rb_state *s=scope->state; rb_fiber *f=s->current;
    uint32_t frame=f->frame_count-2; uint64_t serial=f->frames[frame].invocation;
    size_t moves=t->moves,before; rb_handle binding;
    (void)receiver; (void)args; GF_CHECK(!argc);
    GF_CHECK((f->frames[frame].flags & RB_F_LAZY_ENV) && !f->frames[frame].env);
    GF_CHECK(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK);
    GF_CHECK(t->moves==moves+3 && f->frames[frame].invocation==serial);
    gf_finish(s,t); gf_collect(s,t); gf_begin(s,t);
    GF_UNTIL(s,t,f->h.color==RB_BLACK && f->h.epoch==s->gc.epoch);
    GF_CHECK(rb_materialize_binding(s,frame,&binding)==RB_OK);
    GF_CHECK(!(f->frames[frame].flags & RB_F_LAZY_ENV) && !f->frames[frame].env->outer);
    GF_CHECK(f->frames[frame].env->method==f->frames[frame].method &&
             f->frames[frame].env->lookup_origin==f->frames[frame].lookup_origin);
    before=t->positive; t->no_positive=1;
    GF_CHECK(rb_frame_environment(s,frame)==RB_OK); t->no_positive=0; GF_CHECK(t->positive==before);
    GF_CHECK(rb_eval(scope,"x=x+5; spare=7",14,&binding,out)==RB_OK);
    GF_CHECK(f->frames[frame].invocation==serial && rb_local_get(s,frame,0)==rb_fixnum(35));
    gf_finish(s,t); return RB_OK;
}
static void le_source_contexts(void) {
    static const char *const cases[]={
        "x=1; a=proc {|y| proc {|z| proc {|w| x=x+1; y=y+1; z=z+1; x+y+z+w}}}; a.call(10).call(20).call(11)==45",
        "def le_late(); x=4; b=binding; if false; spare=99; end; b.eval('spare=8; x=9'); x+spare; end; le_late()==17",
        "def le_siblings(); x=1; a=proc {|v| x=v}; b=proc {x}; r=proc {binding}; if false; spare=0; end; [a,b,r]; end; p=le_siblings; p[0].call(3); p[2].call.eval('spare=7; x=8'); p[1].call==8 && p[2].call.eval('spare')==7",
        "class LEBase; def value(x,k:); x+k; end; end; class LEChild<LEBase; def value(x,k:); proc {|own| x=x+own; k=k+1; super}; end; end; p=LEChild.new.value(30,k:9); class LEChild; def value(x,k:); 0; end; end; class LEBase; def value(x,k:); x+k+1; end; end; p.call(1)==42",
        "class LEForwardBase; def value(x,k:); x+k; end; end; class LEForwardChild<LEForwardBase; def value(...); proc {super(...)}; end; end; p=LEForwardChild.new.value(40,k:2); class LEForwardChild; def value(...); 0; end; end; p.call==42",
        "class LEExplicitBase; def value(x); x+2; end; end; class LEExplicitChild<LEExplicitBase; def value(x); super(x); end; end; LEExplicitChild.new.value(40)==42",
        "l=->(x=Fiber.yield(7)) {x+2}; f=Fiber.new {l.call}; f.resume==7 && f.resume(40)==42",
        "done=0; def le_ensure(); x=1; begin; return proc {binding}; ensure; b=binding; b.eval('x=42'); end; end; p=le_ensure; p.call.eval('x')==42",
        "def le_firstensure(); x=1; begin; x=2; ensure; b=binding; b.eval('x=42'); end; x; end; le_firstensure()==42",
        "l=-> {proc {|x,y| [x,y]}}; p=l.call; p.lambda?==false && p.call(1)==[1,nil] && p.call([2,3])==[2,3]",
        "-> {b=binding.eval('binding'); a=begin; b.eval('break 42'); false; rescue SyntaxError; true; end; c=begin; b.eval('next 42'); false; rescue SyntaxError; true; end; a && c}.call",
        "def le_defaults(a=yield(40),&b); b=proc {0}; a+yield(0); end; le_defaults {|x| x+1}==42",
        "class LEEnum; def each(); x=40; yield(x); x=x+2; yield(binding); end; end; e=LEEnum.new.to_enum; a=e.next; b=e.next; e.rewind; le_collect; a==40 && b.eval('x')==42"
    };
    gf_tracker t={0}; rb_state *s=gf_open(&t); rb_handle_scope scope; rb_handle value; unsigned i; int64_t result;
    GF_CHECK(rb_scope_open(s,&scope)==RB_OK);
    GF_CHECK(rb_define(s,(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]),rb_intern(s,"le_collect",10),NULL,B_GC)==RB_OK);
    s->flags|=RB_STRESS;
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i)
        GF_CHECK(gf_value(&scope,gf_eval(&scope,cases[i],NULL))==RB_TRUE);
    s->flags&=~RB_STRESS;
    GF_CHECK(rb_define_native(s,"le_materialize",le_native_materialize,&t)==RB_OK);
    value=gf_eval(&scope,"def le_native(); x=30; le_materialize(); if false; spare=0; end; x+spare; end; le_native()",NULL);
    GF_CHECK(rb_get_integer(&scope,value,&result)==RB_OK && result==42);
    GF_CHECK(rb_scope_close(&scope)==RB_OK); gf_close(s,&t);
    puts("Lazy environments: late/full reflection, mutation/super/forwarding, lambda/Fiber/ensure/Enumerator and native relocation passed");
}

static void le_foreign_owner(void) {
    gf_tracker t={0}; rb_state *s=gf_open(&t); rb_handle_scope scope;
    rb_fiber *foreign; rb_code *method,*block; rb_env *outer; rb_upvalue *u; rb_handle binding;
    uintptr_t address;
    GF_CHECK(rb_scope_open(s,&scope)==RB_OK);
    method=gf_code(&scope,"lazy_foreign_method",1,8,1); method->flags=C_METHOD;
    block=gf_code(&scope,"lazy_foreign_block",1,8,1); block->flags=C_PROC;
    foreign=(rb_fiber *)rb_object_new(s,RB_T_FIBER,sizeof(*foreign),RB_CORE_FIBER); GF_CHECK(foreign);
    foreign->identity=++s->next_identity; foreign->status=RB_FIBER_SUSPENDED;
    foreign->exception=foreign->entry_proc=foreign->storage=foreign->handled_exception=foreign->transfer.value=RB_NIL;
    foreign->request.receiver=foreign->request.selector=foreign->request.block=RB_NIL; foreign->request.keywords=RB_UNDEF;
    address=(uintptr_t)foreign; rb_publish(s,&foreign->h); s->current=foreign;
    gf_push(s,method,NULL); rb_local_set(s,0,0,rb_fixnum(31)); GF_CHECK(rb_capture_environment(s,0)==RB_OK);
    outer=foreign->frames[0].env; u=outer->cells[0]; GF_CHECK(u->owner==foreign);
    rb_publish(s,&s->main_fiber->h); s->current=s->main_fiber; gf_push(s,block,outer);
    rb_local_set(s,0,0,rb_fixnum(7)); gf_collect(s,&t);
    GF_CHECK(rb_materialize_binding(s,0,&binding)==RB_OK);
    GF_CHECK(u->state==RB_UV_CLOSED && !u->owner && u->closed==rb_fixnum(31));
    GF_CHECK(!foreign->open_upvalues && foreign->values[foreign->frames[0].base]==RB_NIL);
    GF_CHECK(rb_local_get(s,0,0)==rb_fixnum(7) && s->current->frames[0].env->outer==outer);
    gf_pop(s); gf_collect(s,&t); gf_collect(s,&t); GF_CHECK(!gf_live(s,address));
    GF_CHECK(rb_scope_close(&scope)==RB_OK); gf_close(s,&t);
    puts("Lazy environments: foreign-Fiber reflection closes actual owner and releases abandoned Fiber passed");
}

typedef struct le_denial { gf_tracker tracker; unsigned transient; } le_denial;
static void *le_allocate(void *context, void *old, size_t before, size_t after) {
    le_denial *d=context; void *p=gf_allocate(&d->tracker,old,before,after);
    if (after && !p && d->transient) d->tracker.fail_at=0;
    return p;
}
static size_t le_denials(void) {
    size_t points=0,point,total=0; unsigned transient;
    for (transient=0;transient<2;++transient) for (point=0;!point || point<=points;++point) {
        le_denial d={{0},transient}; gf_tracker *t=&d.tracker;
        rb_config config={le_allocate,&d,32u*1024u*1024u}; rb_state *s; rb_handle_scope scope;
        rb_code *code; rb_env *e; rb_value binding=RB_UNDEF; rb_status status; size_t before; unsigned i;
        GF_CHECK(rb_open(&config,&s)==RB_OK && rb_scope_open(s,&scope)==RB_OK);
        code=gf_code(&scope,"lazy_denial",3,8,1); code->flags=C_PROC; gf_push(s,code,NULL);
        for (i=0;i<3;++i) rb_local_set(s,0,i,rb_fixnum(10+i));
        gf_begin(s,t); GF_UNTIL(s,t,s->current->h.color==RB_BLACK && s->current->h.epoch==s->gc.epoch);
        before=t->positive; if (point) t->fail_at=before+point;
        status=rb_bind_value(s,0,&binding);
        if (!point) { GF_CHECK(status==RB_OK); points=t->positive-before; GF_CHECK(points==7); }
        else { GF_CHECK(status==RB_OOM && binding==RB_UNDEF); ++total; }
        e=s->current->frames[0].env;
        GF_CHECK((point==1) == ((s->current->frames[0].flags & RB_F_LAZY_ENV)!=0));
        if (point==1) GF_CHECK(!e);
        for (i=0;i<3;++i) GF_CHECK(rb_local_get(s,0,i)==rb_fixnum(10+i));
        rb_local_set(s,0,1,rb_fixnum(42));
        if (point) {
            s->gc.overflow=1; gf_finish(s,t); gf_collect(s,t);
            t->fail_at=0; rb_root_store(s,&s->pending_error,RB_NIL);
            GF_CHECK(rb_bind_value(s,0,&binding)==RB_OK);
            GF_CHECK(rb_local_get(s,0,1)==rb_fixnum(42));
        }
        t->no_positive=1; gf_pop(s); t->no_positive=0;
        GF_CHECK(!s->current->open_upvalues);
        GF_CHECK(rb_scope_close(&scope)==RB_OK); gf_close(s,t);
    }
    printf("Lazy environments: %zu ENV/cell/Binding transient/persistent denial and retry points passed\n",total);
    return total;
}
static void le_depth0_opcodes(void) {
    gf_tracker t={0}; rb_state *s=gf_open(&t); rb_handle_scope scope;
    rb_code *outer_code,*block,*plain; rb_env *outer; rb_handle binding,keep;
    rb_header *white_mark,*white_remark; rb_value out; uintptr_t mark_addr,remark_addr;
    static const uint32_t words[]={
        OP_SET,2,0,0, OP_GET,3,0,0, OP_SET,2,0,1, OP_GET,3,0,1, OP_FINISH,3,0,0
    };
    GF_CHECK(rb_scope_open(s,&scope)==RB_OK);
    outer_code=gf_code(&scope,"le_d0_outer",1,4,0); gf_push(s,outer_code,NULL);
    rb_local_set(s,0,0,rb_fixnum(71)); GF_CHECK(rb_materialize_binding(s,0,&binding)==RB_OK);
    outer=s->current->frames[0].env;
    block=gf_code(&scope,"le_d0_lazy",2,4,0); block->flags=C_PROC;
    block->words=rb_mem(s,NULL,0,sizeof(words)); GF_CHECK(block->words);
    memcpy(block->words,words,sizeof(words)); block->word_count=20;
    GF_CHECK(rb_code_pack(s,block)==RB_OK);
    /* Lazy frame with a captured outer env: depth-0 OP_SET/OP_GET stay on own slot
     * and still honor remembered-Fiber (mark) and eager (remark) barriers. */
    gf_push(s,block,outer);
    GF_CHECK((s->current->frames[1].flags & RB_F_LAZY_ENV) && s->current->frames[1].env==outer);
    white_mark=gf_object(s); mark_addr=(uintptr_t)white_mark; keep=gf_root(&scope,rb_heap_value(white_mark));
    white_remark=gf_object(s); remark_addr=(uintptr_t)white_remark;
    gf_begin(s,&t); GF_UNTIL(s,&t,s->gc.phase==RB_GC_MARK && s->current->h.color==RB_BLACK && s->current->h.epoch==s->gc.epoch);
    white_mark->epoch=(uint8_t)(s->gc.epoch-1); white_mark->color=0;
    white_remark->epoch=(uint8_t)(s->gc.epoch-1); white_remark->color=0;
    s->roots[keep.index].value=RB_NIL;
    s->current->values[s->current->frames[1].base+2]=rb_heap_value(white_mark);
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH);
    GF_CHECK((s->current->h.flags & RB_FIBER_REMEMBERED) && outer->cells[0]->closed==rb_fixnum(71));
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH && s->current->values[s->current->frames[1].base+3]==rb_heap_value(white_mark));
    GF_UNTIL(s,&t,s->gc.phase==RB_GC_REMARK);
    s->current->values[s->current->frames[1].base+2]=rb_heap_value(white_remark);
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH && white_remark->epoch==s->gc.epoch);
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH && s->current->values[s->current->frames[1].base+3]==rb_heap_value(white_remark));
    s->current->values[s->current->frames[1].base+2]=RB_NIL;
    gf_finish(s,&t);
    GF_CHECK(gf_live(s,mark_addr) && gf_live(s,remark_addr));
    /* Materialized frame with cells == NULL, then transitioning to closed cells. */
    GF_CHECK(rb_frame_environment(s,1)==RB_OK);
    GF_CHECK(!(s->current->frames[1].flags & RB_F_LAZY_ENV) && s->current->frames[1].env && !s->current->frames[1].env->cells);
    s->current->frames[1].pc=0;
    s->current->values[s->current->frames[1].base+2]=rb_fixnum(55);
    GF_CHECK(rb_run(s,1,&out)==RB_OK && out==rb_fixnum(55) && outer->cells[0]->closed==rb_fixnum(71));
    plain=gf_code(&scope,"le_d0_plain",2,4,0);
    plain->words=rb_mem(s,NULL,0,sizeof(words)); GF_CHECK(plain->words);
    memcpy(plain->words,words,sizeof(words)); plain->word_count=20;
    GF_CHECK(rb_code_pack(s,plain)==RB_OK);
    gf_push(s,plain,NULL);
    GF_CHECK(!(s->current->frames[1].flags & RB_F_LAZY_ENV) && s->current->frames[1].env && !s->current->frames[1].env->cells);
    s->current->values[s->current->frames[1].base+2]=rb_fixnum(66);
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH && rb_vm_step(s)==RB_STEP_DISPATCH);
    GF_CHECK(s->current->values[s->current->frames[1].base+3]==rb_fixnum(66));
    GF_CHECK(rb_materialize_binding(s,1,&binding)==RB_OK);
    GF_CHECK(s->current->frames[1].env->cells[0]->state==RB_UV_CLOSED);
    GF_CHECK(s->current->values[s->current->frames[1].base]==RB_NIL);
    s->current->frames[1].env->cells[0]->closed=rb_fixnum(88);
    s->current->frames[1].pc=4;
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH && s->current->values[s->current->frames[1].base+3]==rb_fixnum(88));
    s->current->values[s->current->frames[1].base+2]=rb_fixnum(99);
    s->current->frames[1].pc=0;
    GF_CHECK(rb_vm_step(s)==RB_STEP_DISPATCH);
    GF_CHECK(s->current->frames[1].env->cells[0]->closed==rb_fixnum(99) &&
             s->current->values[s->current->frames[1].base]==RB_NIL);
    GF_CHECK(rb_run(s,1,&out)==RB_OK && out==rb_fixnum(99));
    gf_pop(s);
    GF_CHECK(rb_scope_close(&scope)==RB_OK); gf_close(s,&t);
    puts("Lazy environments: depth-0 OP_GET/OP_SET fast path, GC barriers and cell handoff passed");
}
/* Make the new frame the only reference after the Fiber was scanned. */
static void le_fast_proc(void) {
    gf_tracker t={0}; rb_state *s=gf_open(&t); rb_handle_scope scope;
    rb_fiber *f=s->current; rb_proc proc={0}; rb_code *code;
    rb_header *arg,*self,*late; uint64_t serial;
    static const uint32_t words[]={OP_FINISH,0,0,0};
    GF_CHECK(rb_scope_open(s,&scope)==RB_OK);
    gf_push(s,gf_code(&scope,"caller",1,2,0),NULL);
    code=gf_code(&scope,"simple",1,2,0); code->flags=C_PROC|1u;
    code->words=rb_mem(s,NULL,0,sizeof(words)); GF_CHECK(code->words);
    memcpy(code->words,words,sizeof(words)); code->word_count=4;
    GF_CHECK(rb_code_seal(s,code,RB_SEAL_SOURCE)==RB_OK && (code->h.flags&RB_CODE_SIMPLE_PARAMETERS));
    proc.h.type=RB_T_PROC; proc.code=code; proc.block=RB_NIL; proc.flags=RB_PROC_LAMBDA;
    arg=gf_object(s); self=gf_object(s); late=gf_object(s);
    gf_begin(s,&t); GF_UNTIL(s,&t,s->gc.phase==RB_GC_MARK && f->h.color==RB_BLACK && f->h.epoch==s->gc.epoch);
    serial=s->next_identity; t.no_positive=1;
    GF_CHECK(!rb_fast_push_proc(s,f,&proc,0,0,1) && s->next_identity==serial);
    f->values[0]=rb_heap_value(arg); proc.self=rb_heap_value(self);
    memset(&f->frames[1],0xcd,sizeof(rb_frame));
    GF_CHECK(rb_fast_push_proc(s,f,&proc,0,1,1));
    GF_CHECK(!f->frames[1].method && !f->frames[1].lookup_origin && !f->frames[1].call_flags);
    GF_CHECK(!f->frames[1].pc && !f->frames[1].env && !f->frames[1].cref);
    GF_CHECK((f->h.flags&RB_FIBER_REMEMBERED) && self->epoch==s->gc.epoch);
    GF_CHECK(f->frames[1].return_home.invocation==serial+1 && f->frames[1].break_home.invocation==serial+1);
    f->values[0]=RB_NIL;
    GF_UNTIL(s,&t,s->gc.phase==RB_GC_REMARK);
    f->values[0]=rb_heap_value(late);
    GF_CHECK(rb_fast_push_proc(s,f,&proc,0,1,1) && late->epoch==s->gc.epoch);
    f->values[0]=RB_NIL;
    GF_UNTIL(s,&t,s->gc.phase==RB_GC_SWEEP);
    GF_CHECK(!rb_fast_push_proc(s,f,&proc,0,1,1) && f->frame_count==3 && s->next_identity==serial+2);
    gf_finish(s,&t); t.no_positive=0;
    GF_CHECK(gf_live(s,(uintptr_t)arg) && gf_live(s,(uintptr_t)self) && gf_live(s,(uintptr_t)late));
    gf_pop(s); gf_pop(s); gf_pop(s);
    GF_CHECK(rb_scope_close(&scope)==RB_OK); gf_close(s,&t);
}
static void le_test(void) {
    le_entries_and_depths(); le_fast_proc(); le_depth0_opcodes(); le_source_contexts(); le_foreign_owner(); (void)le_denials();
}
