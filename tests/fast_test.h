static rb_status fast_replace(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *context) {
    unsigned *calls=context; rb_state *s=scope->state; const char *source="class Integer; def +(x); 31; end; end; 2";
    (void)self; (void)args; CHECK(argc==0); ++*calls;
    CHECK(rb_stack_reserve(s,s->current->value_capacity+1,s->current->frame_capacity+1,s->current->cont_capacity+1)==RB_OK);
    rb_collect(s); return rb_eval(scope,source,strlen(source),NULL,out);
}
static rb_status fast_freeze_array(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                                   const rb_handle *args, rb_handle *out, void *context) {
    rb_value v;
    (void)self; (void)context;
    CHECK(argc==1);
    v=lookup_value(scope,args[0]);
    CHECK(rb_type(v,RB_T_ARRAY));
    rb_header_of(v)->flags|=RB_OBJ_FROZEN;
    *out=args[0];
    return RB_OK;
}
/* Return a rooted value while a fresh incremental cycle is tracing roots. */
static rb_status fast_begin_mark(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                                 const rb_handle *args, rb_handle *out, void *context) {
    rb_state *s=scope->state;
    (void)self; (void)context;
    CHECK(argc==1);
    rb_collect(s);
    s->gc.debt=4096;
    rb_gc_step(s,1);
    CHECK(rb_gc_marking(s));
    *out=args[0];
    return RB_OK;
}
static void fast_semantics(void) {
    static const struct { const char *source; unsigned reentries; } cases[]={
#define FAST_CASE(source) {source,0},
#define REENTRY_CASE(source) {source,1},
#include "fast_cases.inc"
#undef REENTRY_CASE
#undef FAST_CASE
    };
    enum { DEFAULT_ALLOC, TRACKED, STRESS };
    size_t i; unsigned mode;
    /* The moving test allocator disables quickening and slab allocation. */
    for (mode=DEFAULT_ALLOC;mode<=STRESS;++mode) for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        lookup_tracker t={0}; rb_handle_scope scope; rb_state *s; unsigned count=0,reentries=0;
        if (mode==DEFAULT_ALLOC) {
            CHECK(rb_open(NULL,&s)==RB_OK && rb_scope_open(s,&scope)==RB_OK);
        } else {
            s=lookup_open(&t,&scope);
            if (mode==TRACKED) s->flags &= ~RB_STRESS;
        }
        CHECK(rb_define(s,(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]),rb_intern(s,"gc",2),NULL,B_GC)==RB_OK);
        CHECK(rb_define_native(s,"guard_counter",guard_counter,&count)==RB_OK);
        CHECK(rb_define_native(s,"fast_replace",fast_replace,&reentries)==RB_OK);
        CHECK(rb_define_native(s,"freeze_array",fast_freeze_array,NULL)==RB_OK);
        CHECK(rb_define_native(s,"begin_mark",fast_begin_mark,NULL)==RB_OK);
        if (lookup_value(&scope,lookup_eval(&scope,cases[i].source,NULL))!=RB_TRUE) {
            fprintf(stderr,"fast dispatch case %zu (mode=%u): %s\n",i,mode,cases[i].source);
            CHECK(0);
        }
        CHECK(reentries==cases[i].reentries);
        if (mode==DEFAULT_ALLOC) {
            CHECK(!s->current->frame_count && !s->current->cont_count);
            rb_collect(s);
            CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s);
        } else {
            lookup_collect(s,&t); lookup_close(&t,&scope);
        }
    }
    printf("fast dispatch: %zu mutation/coercion/keyword/block/native/suspended cases, default/tracked/stress passed\n",
        sizeof(cases)/sizeof(*cases));
}
/* A declined stack-block push must leave the caller valid for slow yield. */
static void fast_sblock_limit(void) {
    rb_state *s; rb_handle_scope scope; rb_fiber *f; rb_frame *caller;
    rb_code *code; rb_target home={0,0}; uint32_t i; uint64_t growths;
    CHECK(rb_open(NULL,&s)==RB_OK && rb_scope_open(s,&scope)==RB_OK);
    code=lookup_compile(&scope,"[1].each { 1 }");
    for (i=0;i<code->constant_count;++i) if (rb_type(code->constants[i],RB_T_CODE)) break;
    CHECK(i<code->constant_count && (rb_header_of(code->constants[i])->flags&RB_CODE_SIMPLE_PARAMETERS));
    f=s->current;
    do {
        CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    } while (f->frame_count<f->frame_capacity);
    caller=&f->frames[f->frame_count-1];
    caller->block=rb_sblock(0,i);
    s->next_identity=UINT64_MAX;
    growths=s->stack_growths;
    CHECK(!rb_fast_push_sblock(s,f,caller,0,0,0));
    CHECK(s->stack_growths==growths && f->frame_count==f->frame_capacity);
    CHECK(s->next_identity==UINT64_MAX && s->pending_error==RB_NIL);
    CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s);
}
static void fast_request_roots(void) {
    lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
    rb_code *plain=lookup_compile(&scope,"42"),*sum=lookup_compile(&scope,"40+2");
    rb_target home={0,0}; rb_value result,obj=s->core[RB_CORE_OBJECT];
    rb_request *q=&s->current->request; rb_step step;
    rb_ancestor *origin=((rb_class *)rb_header_of(obj))->lookup_head;
    /* Even an entry with no sends must release an interrupted packet. */
    CHECK(rb_push_code(s,plain,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    rb_root_store(s,&q->receiver,obj); rb_root_store(s,&q->selector,obj);
    rb_root_store(s,&q->block,obj); rb_root_store(s,&q->keywords,obj);
    rb_gc_link(s,&s->current->h,&origin->h); q->lookup_origin=origin; q->argc=7;
    CHECK(rb_run(s,0,&result)==RB_OK && result==rb_fixnum(42));
    CHECK(q->receiver==RB_NIL && q->selector==RB_NIL && q->block==RB_NIL &&
          q->keywords==RB_UNDEF && !q->lookup_origin && !q->argc);
    /* Single stepping publishes a real packet. Keep it rooted until setup. */
    CHECK(rb_push_code(s,sum,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    do { step=rb_vm_step(s); } while (step==RB_STEP_DISPATCH);
    CHECK(step==RB_STEP_CALL && q->receiver==rb_fixnum(40) && q->argc==1);
    lookup_collect(s,&t);
    CHECK(rb_is_symbol(q->selector) && rb_start_call(s)==RB_OK);
    CHECK(q->receiver==RB_NIL && q->selector==RB_NIL && !q->argc);
    CHECK(rb_run(s,0,&result)==RB_OK && result==rb_fixnum(42));
    lookup_close(&t,&scope);
}
static void fast_boundaries(void) {
    static const int64_t values[]={RB_FIX_MIN,RB_FIX_MIN+1,-2147483648LL,-1,0,1,2147483647, RB_FIX_MAX-1,RB_FIX_MAX};
    static const char *const operators[]={"+","-","==","<","<=",">",">="};
    lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
    rb_code *code=lookup_compile(&scope,"7"); rb_target home={0,0}; rb_value result; rb_value selectors[7];
    size_t a,b,op,hits=0,overflow=0; uint64_t serial; uint32_t destination; rb_handle keep;
    s->flags &= ~RB_STRESS;
    for (op=0;op<7;++op) { selectors[op]=rb_intern(s,operators[op],strlen(operators[op])); CHECK(selectors[op]!=RB_UNDEF); }
    CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    CHECK(rb_stack_reserve(s,32,8,8)==RB_OK); destination=s->current->frames[0].base;
    for (op=0;op<7;++op) for (a=0;a<9;++a) for (b=0;b<9;++b) {
        rb_request *q=&s->current->request; int64_t x=values[a],y=values[b],z=0,n; size_t calls=t.calls;
        int fits;
        if (op<2) z=op==0 ? x+y : x-y;
        fits=op>=2 || rb_fix_fits(z);
        rb_root_store(s,&s->current->values[destination],rb_fixnum(y));
        rb_root_store(s,&q->receiver,rb_fixnum(x)); rb_root_store(s,&q->selector,selectors[op]);
        rb_root_store(s,&q->block,RB_NIL); rb_root_store(s,&q->keywords,RB_UNDEF);
        q->args_base=destination; q->argc=1; q->destination=destination; q->call_flags=0; q->lookup_origin=NULL;
        serial=s->next_identity; if (fits) t.fail_at=calls+1;
        CHECK(rb_start_call(s)==RB_OK); CHECK(s->next_identity==serial+1);
        CHECK(q->receiver==RB_NIL && q->selector==RB_NIL && q->block==RB_NIL &&
              q->keywords==RB_UNDEF && !q->lookup_origin && !q->argc);
        CHECK(s->current->frame_count==(RB_FAST_FIXNUM && fits ? 1u : 2u));
        if (s->current->frame_count==2) CHECK(rb_run(s,1,&result)==RB_OK);
        result=s->current->values[destination]; t.fail_at=0;
        if (op<2) {
            CHECK(rb_handle_push(&scope,result,&keep)==RB_OK);
            CHECK(rb_get_integer(&scope,keep,&n)==RB_OK && n==z);
        } else CHECK(result==((op==2 ? x==y : op==3 ? x<y : op==4 ? x<=y : op==5 ? x>y : x>=y) ? RB_TRUE : RB_FALSE));
        if (fits) ++hits; else { CHECK(rb_type(result,RB_T_BIGINT)); ++overflow; }
    }
    /* Serial exhaustion must reach the existing resource-error path, without
     * consuming or modifying the request's already evaluated operands. */
    {
        rb_request *q=&s->current->request;
        rb_root_store(s,&s->current->values[destination],rb_fixnum(2));
        rb_root_store(s,&q->receiver,rb_fixnum(1)); rb_root_store(s,&q->selector,selectors[0]);
        rb_root_store(s,&q->block,RB_NIL); rb_root_store(s,&q->keywords,RB_UNDEF);
        q->args_base=q->destination=destination; q->argc=1; q->call_flags=0;
        serial=s->next_identity; s->next_identity=UINT64_MAX;
        CHECK(rb_start_call(s)==RB_LIMIT && s->current->frame_count==1 && s->current->values[destination]==rb_fixnum(2));
        CHECK(q->receiver==RB_NIL && q->selector==RB_NIL && q->block==RB_NIL &&
              q->keywords==RB_UNDEF && !q->lookup_origin && !q->argc);
        s->next_identity=serial; rb_request_clear(s);
    }
    CHECK(rb_run(s,0,&result)==RB_OK && result==rb_fixnum(7)); lookup_close(&t,&scope);
    printf("fast Fixnum boundaries: %zu nonallocating results, %zu overflow fallbacks, serial exhaustion passed\n",hits,overflow);
}
static void fast_failures(void) {
    static const char text[]=
        "a=[]; a.push(1,2,3); h={}; h['abc']=a.pop; h.delete('abc'); z=1.0/0.0; :leaf.to_s; "
        "def join(x,y); x+':'+y; end; join('a','b'); join('xx','yy'); join('a','12345678901234567'); "
        "p=proc {|x|x+1}; p.call(1); begin; p.call(4611686018427387903); ensure; 1+2; end";
    size_t total,i;
    {
        lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
        rb_code *code=lookup_compile(&scope,text); rb_value result;
        lookup_collect(s,&t); total=t.calls;
        CHECK(lookup_execute(s,code,&result)==RB_OK && rb_type(result,RB_T_BIGINT));
        total=t.calls-total; lookup_close(&t,&scope);
    }
    for (i=1;i<=total;++i) {
        lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
        rb_code *code=lookup_compile(&scope,text); rb_value result; uint32_t roots=s->root_count;
        lookup_collect(s,&t); t.fail_at=t.calls+i;
        CHECK(lookup_execute(s,code,&result)==RB_OOM); t.fail_at=0;
        CHECK(s->root_count==roots && !s->current->frame_count && !s->current->cont_count && !s->current->value_count);
        lookup_collect(s,&t); lookup_number(&scope,"1+2",NULL,3); lookup_close(&t,&scope);
    }
    printf("fast leaf/overflow/ensure allocation-failure sweep: %zu points passed\n",total);
}
#if RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE
static void fast_constructor_guards(void) {
    lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
    rb_fiber *f=s->current; rb_site site; rb_target home={0,0};
    rb_code *code; rb_value result,klass,object; uint32_t pc,offset,dst,slots;
    rb_method *entry; rb_ancestor *origin; rb_request request={0};
    uint64_t serial; size_t calls;
    s->flags &= ~RB_STRESS;
    lookup_eval(&scope,"class Direct; def initialize(n); @n=n; return n; end; end; Direct.new(0)",NULL);
    klass=rb_heap_value(lookup_class(s,"Direct"));
    code=lookup_compile(&scope,"Direct.new(7)");
    lookup_collect(s,&t);
    CHECK(lookup_execute(s,code,&result)==RB_OK && rb_type(result,RB_T_OBJECT));
    for (pc=0;pc<code->word_count;pc+=4) if (rb_code_word(code,pc)==OP_SEND) break;
    CHECK(pc<code->word_count);
    offset=rb_code_word(code,pc+3); dst=rb_code_word(code,pc+1);
    memcpy(&site,code->metadata+offset,sizeof(site));
    CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    CHECK(rb_stack_reserve(s,64,4,4)==RB_OK);
    f->frames[0].pc=pc+4; f->values[site.args]=rb_fixnum(7);
    /* In a one-entry build, the private initialize lookup displaced new. */
    request.selector=code->constants[site.selector]; request.call_flags=site.flags;
    CHECK(rb_call_lookup_site(s,rb_lookup_class(s,klass),&request,&entry,&origin,f->frames));
    slots=f->value_count; calls=t.calls; serial=s->next_identity;
    s->next_identity=UINT64_MAX-1;
    CHECK(!rb_fast_send_site(s,f->frames,offset>>4,klass,site.args,dst));
    CHECK(t.calls==calls && s->next_identity==UINT64_MAX-1);
    s->next_identity=serial; t.fail_at=calls+1;
    CHECK(rb_fast_send_site(s,f->frames,offset>>4,klass,site.args,dst)==-1);
    CHECK(f->frame_count==1 && !f->cont_count && f->value_count==slots && s->next_identity==serial+1);
    CHECK(s->pending_error==s->core[RB_CORE_OOM] && f->values[site.args]==rb_fixnum(7));
    t.fail_at=0; s->pending_error=RB_NIL; s->gc.debt=4096; rb_gc_step(s,1);
    CHECK(rb_gc_marking(s));
    memset(&f->frames[1],0xcd,sizeof(rb_frame));
    CHECK(rb_fast_send_site(s,f->frames,offset>>4,klass,site.args,dst)==1);
    CHECK(f->frame_count==2 && !f->cont_count && s->next_identity==serial+3);
    CHECK(f->frames[1].flags & RB_F_CONSTRUCT);
    CHECK(!f->frames[1].env && !f->frames[1].break_home.invocation && !f->frames[1].break_home.fiber);
    object=f->frames[1].self; lookup_collect(s,&t);
    CHECK(rb_type(object,RB_T_OBJECT) && rb_heap_value(rb_class_of(s,object))==klass);
#if RB_IVAR_SHAPES
    CHECK(rb_header_of(object)->ivars==(rb_table *)rb_header_of(object));
    CHECK(!rb_shape_count(rb_header_of(object)->ivars));
#else
    CHECK(!rb_header_of(object)->ivars);
#endif
    CHECK(rb_run(s,0,&result)==RB_OK && result==object);
    CHECK(rb_ivar_get(result,rb_intern(s,"@n",2))==rb_fixnum(7));
    lookup_close(&t,&scope);
}
#endif
#if RB_FAST_FIXNUM
static void fast_text_leaf(void) {
    lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
    rb_code *code=lookup_compile(&scope,"[1,2,3,4]"); rb_target home={0,0};
    rb_leaf_args produce={1,RB_ARGS_TEXT|RB_TEXT_PRODUCE},consume={1,RB_TEXT_CONSUME};
    rb_value prefix,part,out; rb_string *text; uint32_t effects; size_t calls;
    CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    CHECK(s->current->value_count>=4);
    prefix=rb_string_new(s,"a",1); part=rb_string_new(s,"b",1);
    CHECK(prefix!=RB_UNDEF && part!=RB_UNDEF);
    rb_register_store(s,s->current,0,part);
    CHECK(rb_leaf_call(s,B_STRING_ADD,prefix,0,produce,&out,&effects)==1 && effects==RB_E_ALLOCATE);
    CHECK(out!=prefix && out!=part);
    prefix=out; text=(rb_string *)rb_header_of(out);
    CHECK(text->length==2 && (text->flags&RB_STR_TEMPORARY));
    rb_register_store(s,s->current,1,prefix);
    rb_register_store(s,s->current,2,rb_fixnum(1));
    lookup_collect(s,&t);
    calls=t.calls;
    CHECK(!rb_leaf_call(s,B_STRING_ADD,prefix,2,consume,&out,&effects));
    CHECK(text->length==2 && !memcmp(text->bytes,"ab",2) && (text->flags&RB_STR_TEMPORARY));
    CHECK(rb_leaf_call(s,B_STRING_ADD,prefix,0,consume,&out,&effects)==1 && !effects);
    CHECK(out==prefix && text->length==3 && !memcmp(text->bytes,"abb",3) && t.calls==calls);
    CHECK(!(text->flags&RB_STR_TEMPORARY));
    /* Spare capacity alone grants no permission to change a visible value. */
    t.fail_at=t.calls+1;
    CHECK(rb_leaf_call(s,B_STRING_ADD,prefix,0,consume,&out,&effects)==-1);
    CHECK(s->pending_error==s->core[RB_CORE_OOM] && text->length==3);
    t.fail_at=0; rb_root_store(s,&s->pending_error,RB_NIL);
    CHECK(rb_leaf_call(s,B_STRING_ADD,prefix,0,consume,&out,&effects)==1 && effects==RB_E_ALLOCATE);
    CHECK(out!=prefix && text->length==3 && !memcmp(text->bytes,"abb",3));
    CHECK(rb_run(s,0,&out)==RB_OK); lookup_close(&t,&scope);
}
static void fast_leaf_guards(void) {
    lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
    rb_value self=lookup_value(&scope,lookup_eval(&scope,"[]",NULL)),out;
    rb_array *a=(rb_array *)rb_header_of(self);
    rb_code *code=lookup_compile(&scope,"[1,2,3,4]"); rb_target home={0,0};
    uint32_t effects,i; size_t calls;
    CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    CHECK(s->current->value_count>=4);
    for (i=0;i<4;++i) s->current->values[i]=rb_fixnum(i+1);
    calls=t.calls;
    CHECK(!rb_leaf_call(s,B_NATIVE,self,0,(rb_leaf_args){1,0},&out,&effects));
    CHECK(!rb_leaf_call(s,B_ARRAY_PUSH,self,0,(rb_leaf_args){4,0},&out,&effects));
    CHECK(!rb_leaf_call(s,B_ARRAY_APPEND,self,0,(rb_leaf_args){2,0},&out,&effects));
    CHECK(!rb_leaf_call(s,B_ARRAY_STORE,self,0,(rb_leaf_args){2,0},&out,&effects));
    CHECK(!a->length && !a->mutation && t.calls==calls);
    CHECK(rb_leaf_call(s,B_ARRAY_PUSH,self,0,(rb_leaf_args){3,0},&out,&effects)==1 && out==self);
    CHECK(effects==RB_E_ALLOCATE && a->length==3 && a->mutation==1);
    calls=t.calls;
    CHECK(rb_leaf_call(s,B_ARRAY_STORE,self,0,(rb_leaf_args){2,0},&out,&effects)==1 && !effects);
    CHECK(rb_leaf_call(s,B_ARRAY_POP,self,RB_NO_INDEX,(rb_leaf_args){0,0},&out,&effects)==1 && !effects);
    CHECK(out==rb_fixnum(3) && a->length==2 && a->mutation==3 && t.calls==calls);
    CHECK(rb_run(s,0,&out)==RB_OK);
    lookup_close(&t,&scope);
}
#endif
static void fast_tests(void) {
    fast_semantics(); fast_sblock_limit(); fast_request_roots(); fast_boundaries(); fast_failures();
#if RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE
    fast_constructor_guards();
#endif
#if RB_FAST_FIXNUM
    fast_leaf_guards(); fast_text_leaf();
#endif
}
