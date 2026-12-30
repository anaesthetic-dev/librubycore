/* Included after the lookup helpers; also replayed by the instrumented probe. */
static rb_status guard_counter(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *context) {
    unsigned *count=context; int64_t increment; (void)self;
    CHECK(argc==1 && rb_get_integer(scope,args[0],&increment)==RB_OK);
    if (increment) ++*count;
    return rb_handle_push(scope,rb_fixnum(*count),out);
}
static void guard_semantics(void) {
    static const char *const cases[]={
#define GUARD_CASE(source) source,
#include "guard_cases.inc"
#undef GUARD_CASE
    };
    unsigned stress; size_t i;
    for (stress=0;stress<2;++stress) for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope); unsigned count=0;
        if (!stress) s->flags &= ~RB_STRESS;
        CHECK(rb_define(s,(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]),rb_intern(s,"gc",2),NULL,B_GC)==RB_OK);
        CHECK(rb_define_native(s,"guard_counter",guard_counter,&count)==RB_OK);
        CHECK(lookup_value(&scope,lookup_eval(&scope,cases[i],NULL))==RB_TRUE);
        lookup_collect(s,&t); lookup_close(&t,&scope);
    }
    printf("guard warmed semantic replay: %zu cases, production/stress passed\n",sizeof(cases)/sizeof(*cases));
}
static void guard_weak_ownership(void) {
    lookup_tracker t={0}; rb_handle_scope scope,temporary; rb_handle object;
    rb_state *s=lookup_open(&t,&scope); rb_request q={0}; rb_class *klass;
    rb_method *entry,*body; rb_ancestor *origin; rb_value selector; uint32_t index,generation;
    size_t calls; unsigned i;
    s->flags &= ~RB_STRESS;
    CHECK(rb_scope_open(s,&temporary)==RB_OK);
    object=lookup_eval(&temporary,"o=Object.new; def o.guard_weak_only(); 7; end; o",NULL);
    q.receiver=lookup_value(&temporary,object); selector=rb_intern(s,"guard_weak_only",15);
    q.selector=selector; klass=rb_class_of(s,q.receiver);
    index=rb_symbol_index(selector); generation=rb_symbol_generation(selector);
    lookup_collect(s,&t);
    calls=t.calls; t.fail_at=calls+1;
    for (i=0;i<1024;++i) {
        body=rb_call_lookup(s,klass,&q,&entry,&origin);
        CHECK(body && body==entry && origin && body->owner==klass);
    }
    CHECK(t.calls==calls);
    /* Reuse epoch one deliberately: a cache filled at one must be gone before
     * wrap publishes one again, even if the allocator is denying all growth. */
    rb_call_cache_clear(s); s->lookup_epoch=1;
    CHECK(rb_call_lookup(s,klass,&q,&entry,&origin));
    s->lookup_epoch=UINT64_MAX; rb_lookup_changed(s); CHECK(s->lookup_epoch==1);
#if RB_CALL_CACHE_SIZE
    for (i=0;i<RB_CALL_CACHE_SIZE;++i) CHECK(!s->call_cache[i].epoch);
#endif
    CHECK(rb_call_lookup(s,klass,&q,&entry,&origin));
    s->gc.debt=4096;
    while (s->gc.phase!=RB_GC_SWEEP) rb_gc_step(s,1);
    do {
        CHECK(rb_call_lookup(s,klass,&q,&entry,&origin));
#if RB_CALL_CACHE_SIZE
        for (i=0;i<RB_CALL_CACHE_SIZE;++i) CHECK(!s->call_cache[i].epoch);
#endif
        rb_gc_step(s,1);
    } while (s->gc.phase!=RB_GC_IDLE);
    CHECK(rb_call_lookup(s,klass,&q,&entry,&origin));
    CHECK(rb_scope_close(&temporary)==RB_OK);
    lookup_collect(s,&t); CHECK(t.calls==calls);
    CHECK(!s->symbols[index].name || s->symbols[index].generation!=generation);
    t.fail_at=0; lookup_close(&t,&scope);
    puts("guard weak ownership, sweep bypass, allocation-free wrap and release: passed");
}
static void guard_failures(void) {
    static const char source[]=
        "class GuardFault; def v(x,k:); yield(x+k); end; def read(x,k:,&b); v(x,k:k,&b); end; end; "
        "c=GuardFault.new; [1,2,3].each {c.read(2,k:3){|v|v}}; "
        "class GuardFault; alias old v; undef v; def method_missing(n,x,k:); yield(x+k+1); end; end; "
        "c.read(2,k:3){|v|v}";
    size_t total,i;
    {
        lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
        rb_code *code=lookup_compile(&scope,source); rb_value result;
        s->flags &= ~RB_STRESS; lookup_collect(s,&t); total=t.calls;
        CHECK(lookup_execute(s,code,&result)==RB_OK && result==rb_fixnum(6));
        total=t.calls-total; lookup_close(&t,&scope);
    }
    for (i=1;i<=total;++i) {
        lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
        rb_code *code=lookup_compile(&scope,source); rb_value result; uint32_t roots=s->root_count;
        s->flags &= ~RB_STRESS; lookup_collect(s,&t); t.fail_at=t.calls+i;
        CHECK(lookup_execute(s,code,&result)==RB_OOM); t.fail_at=0;
        CHECK(s->root_count==roots && !s->current->frame_count && !s->current->cont_count && !s->current->value_count);
        lookup_collect(s,&t);
        lookup_number(&scope,"class GuardFault; def v(x,k:); yield(x+k+2); end; def read(x,k:,&b); v(x,k:k,&b); end; end; GuardFault.new.read(2,k:3){|v|v}",NULL,7);
        lookup_close(&t,&scope);
    }
    printf("guard warmed allocation-failure sweep: %zu points passed\n",total);
}
static void guard_lookup_keys(void) {
    lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
    rb_request q={0}; rb_class *klass; rb_method *entry,*body; rb_ancestor *origin;
    rb_code *code; rb_target home={0,0}; rb_value result; rb_cref *crefs[2]; rb_handle keep;
    unsigned context,i,j; static const char *const names[]={"present","barrier","not_defined"};
    s->flags &= ~RB_STRESS;
    lookup_eval(&scope,"class GuardBase; def present(); 7; end; def barrier(); 9; end; end; class GuardKey<GuardBase; undef barrier; end",NULL);
    klass=lookup_class(s,"GuardKey"); code=lookup_compile(&scope,"7");
    for (i=0;i<2;++i) {
        crefs[i]=(rb_cref *)rb_object_new(s,RB_T_CREF,sizeof(rb_cref),RB_CORE_COUNT); CHECK(crefs[i]);
        crefs[i]->refinements=RB_NIL;
        CHECK(rb_handle_push(&scope,rb_heap_value(crefs[i]),&keep)==RB_OK);
    }
    lookup_collect(s,&t);
    CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    for (context=0;context<2;++context) {
        rb_gc_link(s,&s->current->h,&crefs[context]->h); s->current->frames[0].cref=crefs[context];
        for (j=0;j<3;++j) {
            q.selector=rb_intern(s,names[j],strlen(names[j])); CHECK(q.selector!=RB_UNDEF);
            for (i=0;i<8;++i) {
                q.call_flags=i;
                body=rb_call_lookup(s,klass,&q,&entry,&origin);
                CHECK(j ? !body : body && entry==body);
                CHECK(j==2 ? !origin : origin!=NULL);
                CHECK(rb_call_lookup(s,klass,&q,&entry,&origin)==body);
#if RB_CALL_CACHE_SIZE
                {
                    unsigned k,found=0;
                    for (k=0;k<RB_CALL_CACHE_SIZE;++k) {
                        rb_call_cache *c=&s->call_cache[k];
                        if (c->epoch==s->lookup_epoch && c->klass==klass && c->selector==q.selector &&
                            c->call_flags==i && c->cref==crefs[context]) {
                            CHECK(c->kind==(unsigned)(j==0 ? RB_LOOKUP_FOUND : j==1 ? RB_LOOKUP_UNDEF : RB_LOOKUP_ABSENT)); ++found;
                        }
                    }
                    CHECK(found==1);
                }
#endif
            }
        }
    }
    q.selector=rb_intern(s,"barrier",7);
#if RB_CALL_CACHE_SIZE
    /* A wrapped placement number can alias two classes. The parent defines
     * this method and the child explicitly undefines it. */
    CHECK(klass->cache_id!=klass->superclass->cache_id);
    klass->cache_id=klass->superclass->cache_id;
    rb_call_cache_clear(s);
    q.call_flags=0;
    for (i=0;i<2;++i) {
        CHECK(rb_call_lookup(s,klass->superclass,&q,&entry,&origin));
        CHECK(!rb_call_lookup(s,klass,&q,&entry,&origin) && origin);
    }
#endif
    q.call_flags=RB_CALL_SUPER;
    q.lookup_origin=rb_own_origin(klass);
    CHECK(rb_call_lookup(s,klass,&q,&entry,&origin));
    q.lookup_origin=rb_own_origin(klass->superclass);
    CHECK(!rb_call_lookup(s,klass,&q,&entry,&origin) && !origin);
    CHECK(rb_run(s,0,&result)==RB_OK && result==rb_fixnum(7));
    lookup_close(&t,&scope);
    puts("guard call-form/lexical/super keys and absent/undef distinction: passed");
}
#if RB_CALL_CACHE_SIZE
static void guard_cache_pair(void) {
    static const char *const source[]={"2+3","2+4","2*4"};
    lookup_tracker t={0}; rb_handle_scope scope; rb_state *s=lookup_open(&t,&scope);
    rb_code *code[3]; rb_value result; uint32_t i,pc,index,offset;
    rb_call_cache *pair;
    s->flags &= ~RB_STRESS;
    /* Force a range-counter wrap and three live owners of one placement.
     * A placement alias must never substitute for the code/PC guard. */
    for (i=0;i<3;++i) {
        s->next_site=UINT32_MAX;
        code[i]=lookup_compile(&scope,source[i]);
        CHECK(code[i]->site_base==UINT32_MAX && s->next_site<UINT32_MAX);
    }
    lookup_collect(s,&t);
    for (pc=0;pc<code[0]->word_count;pc+=4) if (rb_code_word(code[0],pc)==OP_SEND) break;
    CHECK(pc<code[0]->word_count);
    offset=rb_code_word(code[0],pc+3);
    index=rb_site_index(code[0],offset);
    pair=&s->call_cache[index&~1u];
    for (i=0;i<3;++i) CHECK(rb_code_word(code[i],pc+3)==offset && rb_site_index(code[i],offset)==index);
#if RB_CALL_CACHE_SIZE>=4
    {
        rb_frame caller={0}; rb_site site; rb_request q={0};
        rb_method *entry; rb_ancestor *origin;
        rb_class *first=lookup_class(s,"Array"), *other=lookup_class(s,"String");
        uint32_t saved=other->cache_id;
        caller.code=code[0]; caller.pc=pc+4;
        memcpy(&site,code[0]->metadata+offset,sizeof(site));
        q.selector=code[0]->constants[site.selector]; q.call_flags=site.flags;
        /* Force a distinct pair regardless of bootstrap class numbering.
         * The first receiver after clearing must regain the original slot. */
        other->cache_id=2;
        rb_call_cache_clear(s);
        rb_call_lookup_site(s,first,&q,&entry,&origin,&caller);
        CHECK(s->call_cache[index].klass==first);
        rb_call_lookup_site(s,other,&q,&entry,&origin,&caller);
        CHECK(rb_call_site_slot(s,&caller,offset,first,site.flags,q.selector)==&s->call_cache[index]);
        CHECK(rb_call_site_slot(s,&caller,offset,other,site.flags,q.selector)==
              &s->call_cache[(index+34u)&(RB_CALL_CACHE_SIZE-1)]);
        rb_call_cache_clear(s);
        rb_call_lookup_site(s,other,&q,&entry,&origin,&caller);
        CHECK(s->call_cache[index].klass==other);
        other->cache_id=saved;
        rb_call_cache_clear(s);
    }
#endif
    CHECK(lookup_execute(s,code[0],&result)==RB_OK && result==rb_fixnum(5));
#if RB_CALL_CACHE_SIZE>1 && RB_FAST_FIXNUM
    uint64_t start_steps=s->instructions, start_ids=s->next_identity;
#endif
    CHECK(lookup_execute(s,code[1],&result)==RB_OK && result==rb_fixnum(6));
#if RB_CALL_CACHE_SIZE>1
    CHECK(s->call_cache[index].code==code[0] && s->call_cache[index^1u].code==code[1]);
    for (i=0;i<2;++i) {
        rb_frame caller={0}; rb_site site;
        caller.code=code[i]; caller.pc=pc+4; caller.cref=code[i]->cref;
        memcpy(&site,code[i]->metadata+offset,sizeof(site));
        CHECK(rb_call_site_slot(s,&caller,offset,lookup_class(s,"Integer"),site.flags,
                                code[i]->constants[site.selector])==&s->call_cache[index^i]);
    }
#if RB_FAST_FIXNUM
    /* The same send hits the secondary way. Its result, charged steps
     * and serials must match the preceding miss. */
    uint64_t hit_steps=s->instructions, hit_ids=s->next_identity;
#endif
    CHECK(lookup_execute(s,code[1],&result)==RB_OK && result==rb_fixnum(6));
#if RB_FAST_FIXNUM
    CHECK(s->instructions-hit_steps==hit_steps-start_steps);
    CHECK(s->next_identity-hit_ids==hit_ids-start_ids);
#endif
    CHECK(lookup_execute(s,code[0],&result)==RB_OK && result==rb_fixnum(5));
#endif
    CHECK(lookup_execute(s,code[2],&result)==RB_OK && result==rb_fixnum(8));
    CHECK(pair[0].code==code[2]);
#if RB_FAST_FIXNUM
    CHECK(s->fixnum_op[index&~1u]==RB_FOP_MUL);
#endif
#if RB_CALL_CACHE_SIZE>1
    CHECK(lookup_execute(s,code[index&1u],&result)==RB_OK && result==rb_fixnum(index&1u ? 6 : 5));
    CHECK(pair[1].code==code[index&1u] && pair[0].code==code[2]);
#endif
    rb_lookup_changed(s);
    CHECK(lookup_execute(s,code[1],&result)==RB_OK && result==rb_fixnum(6));
    CHECK(s->call_cache[index].epoch==s->lookup_epoch && s->call_cache[index].code==code[1]);
#if RB_FAST_FIXNUM
    CHECK(s->fixnum_op[index]==RB_FOP_ADD);
    /* Keep exactly the same code, PC and selector across a target change.
     * The first invocation refills the slot and the second tests the hit. */
    lookup_eval(&scope,"class Integer; def +(x); 17; end; end",NULL);
    CHECK(lookup_execute(s,code[1],&result)==RB_OK && result==rb_fixnum(17));
    CHECK(s->call_cache[index].code==code[1] && !s->fixnum_op[index]);
    CHECK(lookup_execute(s,code[1],&result)==RB_OK && result==rb_fixnum(17));
#endif
    lookup_collect(s,&t);
    CHECK(!pair[0].epoch && !pair[RB_CACHE_OTHER].epoch && !s->cache_victim[index>>4]);
    lookup_close(&t,&scope);
}
static void guard_bytecode_sites(void) {
    lookup_tracker t={0}; rb_handle_scope scope, temporary; rb_state *s=lookup_open(&t,&scope);
    rb_code *code; const rb_call_cache *cache; rb_header *h;
    rb_value value; uint32_t pc; uintptr_t address;
    rb_target home={0,0};
    s->flags &= ~RB_STRESS;
    CHECK(rb_scope_open(s,&temporary)==RB_OK);
    code=lookup_compile(&temporary,"2+3");
    address=(uintptr_t)code;
    CHECK(lookup_execute(s,code,&value)==RB_OK && value==rb_fixnum(5));
    for (pc=0;pc<code->word_count;pc+=4) if (rb_code_word(code,pc)==OP_SEND) break;
    CHECK(pc<code->word_count);
    cache=&s->call_cache[rb_site_index(code,rb_code_word(code,pc+3))];
    CHECK((cache->call_flags & RB_CACHE_SITE) && cache->epoch==s->lookup_epoch && cache->code==code && cache->pc==pc);
    /* An interrupted call can leave rooted request values while unwinding. */
    rb_root_store(s,&s->current->request.receiver,rb_heap_value(code));
    CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    CHECK(rb_run(s,0,&value)==RB_OK && value==rb_fixnum(5));
    CHECK(s->current->request.receiver==RB_NIL);
    CHECK(rb_scope_close(&temporary)==RB_OK);
    lookup_collect(s,&t);
    CHECK(!cache->epoch);
    for (h=s->gc.objects;h;h=h->alloc_next) CHECK((uintptr_t)h!=address);
    lookup_close(&t,&scope);
}
#endif

static void guard_tests(void) {
    guard_semantics(); guard_lookup_keys(); guard_weak_ownership(); guard_failures();
#if RB_CALL_CACHE_SIZE
    guard_cache_pair(); guard_bytecode_sites();
#endif
}
