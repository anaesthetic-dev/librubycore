/* One SEND as the 64th instruction. The next real poll must see its result,
 * released request roots, next PC and exactly one consumed invocation serial.
 * The second encoding uses an alias *to* addition and a 16-bit receiver. */
static void send_edges(rb_handle_scope *scope) {
    enum { WARM, MAXIMUM, MINIMUM, CANCEL, PROMOTE, DENIED, EXHAUSTED, RECOVER, SWEEPING };
    enum { CACHED=RB_FAST_FIXNUM ? RB_CALL_CACHE_SIZE!=0 : 0 };
    static const int64_t pair[][2]={{40,2},{RB_FIX_MAX,0},{-1,RB_FIX_MIN+1},{RB_FIX_MIN,RB_FIX_MAX},
                                     {RB_FIX_MAX,1},{RB_FIX_MIN,-1},{40,2},{-40,-2},{10,32}};
    static const char alias_add[]="class Integer; alias_method(:slice_plus,'+'); end";
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_target home={0,0}; rb_handle h; unsigned ad,i;
    CHECK(rb_eval(scope,alias_add,sizeof(alias_add)-1,NULL,&h)==RB_OK);
    for (ad=0;ad<2;++ad) {
        unsigned receiver=ad ? 256 : 0, offset=ad ? 0 : sizeof(rb_site);
        rb_code *code=stream(scope,65,ad ? 257 : 3,1); rb_site site={0,2,1,ad};
        rb_value selector=rb_intern(s,ad ? "slice_plus" : "+",ad ? 10 : 1);
        CHECK(rb_is_symbol(selector)); rb_gc_store(s,&code->h,code->constants,selector);
        code->metadata_bytes=offset+sizeof(site); code->metadata=rb_mem(s,NULL,0,code->metadata_bytes); CHECK(code->metadata);
        memset(code->metadata,0,offset); memcpy(code->metadata+offset,&site,sizeof(site)); code->flags=C_PROC;
        emit(code,63,OP_SEND,2,receiver); code->words[63*4+3]=offset; emit(code,64,OP_FINISH,2,0);
        CHECK(rb_code_seal(s,code,RB_SEAL_SOURCE)==RB_OK);
        if (!RB_CODE_FORCE_WIDE) CHECK((code->words[63]&255u)==OP_SEND+ad*RB_I_AD);
        rb_collect(s);
        for (i=WARM;i<=SWEEPING;++i) {
            int64_t z=pair[i][0]+pair[i][1],got; rb_value out; rb_status status;
            size_t limit=s->heap_limit; uint64_t serial; rb_request *q=&f->request;
            int trace=CACHED && i!=WARM && i!=EXHAUSTED && i!=SWEEPING && rb_fix_fits(z);
            CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
            CHECK(rb_stack_reserve(s,f->value_count+16,f->frame_count+2,f->cont_count+2)==RB_OK);
            rb_register_store(s,f,receiver,rb_fixnum(pair[i][0])); rb_register_store(s,f,2,rb_fixnum(pair[i][1]));
            serial=s->next_identity; s->gc.debt=0; /* keep this one site warm between invocations */
            if (trace) {
                rb_value obj=s->core[RB_CORE_OBJECT]; rb_ancestor *origin=((rb_class *)rb_header_of(obj))->lookup_head;
                rb_root_store(s,&q->receiver,obj); rb_root_store(s,&q->selector,selector); rb_root_store(s,&q->block,obj);
                rb_root_store(s,&q->keywords,RB_NIL); rb_gc_link(s,&f->h,&origin->h); q->lookup_origin=origin; q->argc=7;
                add_poll.serial=serial; add_poll.result=rb_fixnum(z); add_poll.visits=0; initial=s->instructions; polls=0; watching=1;
            }
            if (i==DENIED || trace) s->heap_limit=0; /* no growth permitted */
            if (i==EXHAUSTED) s->next_identity=UINT64_MAX;
            if (i==SWEEPING) {
                s->gc.debt=4096;
                while (s->gc.phase!=RB_GC_SWEEP) rb_gc_step(s,1);
                CHECK(s->gc.unswept);
            }
#ifdef RB_COUNT_SLICE
            memset(&profile,0,sizeof(profile)); profiling=1;
            if (i==SWEEPING) send_begin();
#endif
            status=rb_run(s,0,&out);
#ifdef RB_COUNT_SLICE
            profiling=0; CHECK(!profile.empty);
            if (i==SWEEPING) {
                send_finish(profile.send,0);
                CHECK(profile.send==(unsigned)!RB_CODE_FORCE_WIDE);
                if (CACHED && profile.send) CHECK(sends.rows[0].guard[SG_SWEEP]==1 && sends.rows[0].route[SR_LOOKUP_IMMEDIATE]==1);
            }
#ifdef RB_WIN64_ADD
            CHECK(profile.adds==(unsigned)(trace && !RB_CODE_FORCE_WIDE));
#endif
#endif
            watching=0; s->heap_limit=limit;
            if (trace) {CHECK(add_poll.visits==1 && polls==2 && s->instructions-initial==65); add_poll.serial=0;}
            if (i==EXHAUSTED) {
                CHECK(status==RB_EXCEPTION && s->next_identity==UINT64_MAX && rb_type(s->pending_error,RB_T_EXCEPTION) &&
                      rb_header_of(s->pending_error)->klass==(rb_class *)rb_header_of(s->core[RB_CORE_RANGE_ERROR]));
                s->next_identity=serial;
            } else if (i==DENIED) CHECK(status==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]);
            else {
                CHECK(status==RB_OK && rb_handle_push(scope,out,&h)==RB_OK && rb_get_integer(scope,h,&got)==RB_OK && got==z);
                if (i==PROMOTE) CHECK(rb_type(out,RB_T_BIGINT));
            }
            CHECK(!f->frame_count && !f->value_count && !f->cont_count);
            rb_root_store(s,&s->pending_error,RB_NIL); rb_request_clear(s);
        }
        printf("send edges ad=%u promotion, OOM, serial exhaustion, recovery and sweep passed\n",ad);
    }
}
