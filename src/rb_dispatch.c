#include "rb_internal.h"

void rb_call_cache_clear(rb_state *s) {
#if RB_CALL_CACHE_SIZE
    memset(s->call_cache,0,sizeof(s->call_cache));
    memset(s->const_cache,0,sizeof(s->const_cache));
    memset(s->init_cache,0,sizeof(s->init_cache));
    memset(s->cache_victim,0,sizeof(s->cache_victim));
#else
    (void)s;
#endif
    s->fast_epoch=0;
    rb_quick_epoch_bump(s);
    RB_CACHE_EVENT(s,RB_CACHE_CLEAR);
}
#if RB_FAST_FIXNUM
static int builtin_public(const rb_state *s, unsigned core_class, unsigned core_sel, unsigned builtin_id) {
    rb_value cv=s->core[core_class], sv=s->core[core_sel];
    rb_class *klass; rb_ancestor *origin; rb_method *entry, *body;
    if (!rb_type(cv,RB_T_CLASS) || !rb_is_symbol(sv)) return 0;
    klass=(rb_class *)rb_header_of(cv);
    origin=klass->lookup_head;
    entry=rb_lookup_chain(&origin,sv);
    body=rb_method_body(entry,&origin);
    return body && !entry->visibility && !body->code && body->builtin_id==builtin_id;
}
#endif
uint32_t rb_fast_flags_refresh(rb_state *s) {
#if RB_FAST_FIXNUM
    uint32_t flags=0;
    if (s->fast_epoch && s->fast_epoch==s->lookup_epoch) return s->fast_flags;
    if (builtin_public(s,RB_CORE_STRING,RB_CORE_HASH_SELECTOR,B_HASH_STRING) &&
        builtin_public(s,RB_CORE_STRING,RB_CORE_EQL_SELECTOR,B_EQL_STRING))
        flags|=RB_FAST_STR_KEY;
    if (builtin_public(s,RB_CORE_INTEGER,RB_CORE_HASH_SELECTOR,B_HASH_INTEGER) &&
        builtin_public(s,RB_CORE_INTEGER,RB_CORE_EQL_SELECTOR,B_EQL_INTEGER))
        flags|=RB_FAST_INT_KEY;
    if (builtin_public(s,RB_CORE_HASH,RB_CORE_DEFAULT_SELECTOR,B_HASH_DEFAULT))
        flags|=RB_FAST_HASH_DEFAULT;
    if (builtin_public(s,RB_CORE_NIL_CLASS,RB_CORE_EQ_SELECTOR,B_IDENTITY))
        flags|=RB_FAST_NIL_EQ;
    if (builtin_public(s,RB_CORE_INTEGER,RB_CORE_EQ_SELECTOR,B_INTEGER_EQUAL))
        flags|=RB_FAST_INT_EQ;
    if ((flags & RB_FAST_NIL_EQ) &&
        builtin_public(s,RB_CORE_TRUE_CLASS,RB_CORE_EQ_SELECTOR,B_IDENTITY) &&
        builtin_public(s,RB_CORE_FALSE_CLASS,RB_CORE_EQ_SELECTOR,B_IDENTITY))
        flags|=RB_FAST_BOOL_EQ;
    if (builtin_public(s,RB_CORE_INTEGER,RB_CORE_LT_SELECTOR,B_LESS))
        flags|=RB_FAST_INT_LT;
    if (builtin_public(s,RB_CORE_SYMBOL,RB_CORE_EQ_SELECTOR,B_IDENTITY))
        flags|=RB_FAST_SYM_EQ;
    if ((flags & RB_FAST_NIL_EQ) && rb_type(s->core[RB_CORE_NIL_CLASS],RB_T_CLASS)) {
        rb_class *nil_cls=(rb_class *)rb_header_of(s->core[RB_CORE_NIL_CLASS]);
        if (!rb_lookup(nil_cls,s->core[RB_CORE_TO_STR_SELECTOR]) &&
            !rb_lookup(nil_cls,s->core[RB_CORE_TO_HASH_SELECTOR]) &&
            !rb_lookup(nil_cls,s->core[RB_CORE_TO_ARY_SELECTOR]))
            flags|=RB_FAST_NIL_PURE;
    }
    if (builtin_public(s,RB_CORE_INTEGER,RB_CORE_PLUS_SELECTOR,B_ADD))
        flags|=RB_FAST_INT_ADD;
    if (!(s->flags & RB_STATE_CUSTOM_EQ) &&
        builtin_public(s,RB_CORE_CLASS,RB_CORE_CASE_EQ_SELECTOR,B_MODULE_MATCH) &&
        (flags & (RB_FAST_NIL_EQ|RB_FAST_INT_EQ|RB_FAST_BOOL_EQ|RB_FAST_SYM_EQ|RB_FAST_NIL_PURE))==
            (RB_FAST_NIL_EQ|RB_FAST_INT_EQ|RB_FAST_BOOL_EQ|RB_FAST_SYM_EQ|RB_FAST_NIL_PURE))
        flags|=RB_FAST_NIL_CMP;
    s->fast_flags=flags;
    s->fast_epoch=s->lookup_epoch;
    return flags;
#else
    (void)s;
    return 0;
#endif
}
static rb_method *call_lookup(rb_state *s, rb_class *klass, const rb_request *q,
                              rb_method **entry, rb_ancestor **origin, const rb_frame *caller) {
    rb_method *body;
#if RB_CALL_CACHE_SIZE
    rb_fiber *f=s->current;
    rb_cref *cref=f->frame_count ? f->frames[f->frame_count-1].cref : NULL;
    rb_ancestor *from=(q->call_flags & RB_CALL_SUPER) ? q->lookup_origin : NULL;
    rb_call_cache *cache=NULL;
    uint32_t flags=q->call_flags, pc=0;
    /* Crefs are immutable lexical contexts (including their outer refinement
     * chain). Protected eligibility is deliberately not part of this result. */
    if (s->gc.phase!=RB_GC_SWEEP) {
        uint32_t index, way;
        if (caller) {
            pc=caller->pc-4;
            flags|=RB_CACHE_SITE;
            index=rb_receiver_index(s,caller->code,pc,rb_code_word(caller->code,pc+3)/sizeof(rb_site),klass);
        } else {
            /* The full lexical context and super origin remain key guards. */
            uint32_t hash=rb_symbol_index(q->selector)*31u + klass->cache_id*17u + flags;
            index=(hash^(hash>>16)) & (RB_CALL_CACHE_SIZE-1);
        }
        for (way=0;way<=RB_CACHE_OTHER;++way) {
            rb_call_cache *c=&s->call_cache[index^way];
            if (!c->epoch || c->epoch!=s->lookup_epoch) {
                if (!cache) cache=c;
            } else if (c->klass==klass && c->selector==q->selector && c->call_flags==flags &&
                       c->cref==cref && (caller ? c->code==caller->code && c->pc==pc : c->super_origin==from)) {
                RB_CACHE_EVENT(s,RB_CACHE_HIT);
                *entry=c->entry; *origin=c->origin; return c->body;
            }
        }
        if (!cache) {
            /* Alternate victims within a full pair, without writes on hits. */
            uint8_t *victim=&s->cache_victim[index>>4];
            uint8_t bit=(uint8_t)(1u<<((index>>1)&7u));
            cache=&s->call_cache[(index&~1u) | ((*victim&bit) ? RB_CACHE_OTHER : 0u)];
            *victim^=bit;
            RB_CACHE_EVENT(s,RB_CACHE_COLLISION);
        }
        RB_CACHE_EVENT(s,RB_CACHE_MISS);
    } else RB_CACHE_EVENT(s,RB_CACHE_BYPASS);
#else
    (void)s;
    (void)caller;
    RB_CACHE_EVENT(s,RB_CACHE_BYPASS);
#endif
    *origin=(q->call_flags & RB_CALL_SUPER) ? rb_ancestor_next(q->lookup_origin) : klass->lookup_head;
    *entry=rb_lookup_chain(origin,q->selector);
    body=rb_method_body(*entry,origin);
#if RB_CALL_CACHE_SIZE
    if (cache && !(klass->flags & RB_CLASS_SINGLETON_LEAF)) {
        klass->flags |= RB_CLASS_CACHED;
        cache->klass=klass; cache->selector=q->selector; cache->call_flags=flags;
        cache->cref=cref;
        cache->entry=*entry; cache->body=body; cache->origin=*origin;
        if (caller) { cache->code=caller->code; cache->pc=pc; }
        else {
            cache->super_origin=from;
            cache->kind=body ? RB_LOOKUP_FOUND : !*origin ? RB_LOOKUP_ABSENT :
                rb_table_get((*origin)->module->methods,q->selector)==RB_NIL ? RB_LOOKUP_UNDEF : RB_LOOKUP_UNRESOLVED;
        }
#if RB_FAST_FIXNUM
        /* Cache the public Integer operation, including an alias's resolved
         * body. Every replacement writes a new tag before publishing epoch. */
        s->fixnum_op[cache-s->call_cache]=caller && klass==(rb_class *)rb_header_of(s->core[RB_CORE_INTEGER]) &&
            body && !(*entry)->visibility && !body->code ? rb_fixnum_op(body->builtin_id) : 0;
#endif
        cache->epoch=s->lookup_epoch;
    }
#endif
    return body;
}

rb_method *rb_call_lookup(rb_state *s, rb_class *klass, const rb_request *q,
                         rb_method **entry, rb_ancestor **origin) {
    return call_lookup(s,klass,q,entry,origin,NULL);
}

rb_method *rb_call_lookup_site(rb_state *s, rb_class *klass, const rb_request *q,
                              rb_method **entry, rb_ancestor **origin, const rb_frame *caller) {
    return call_lookup(s,klass,q,entry,origin,caller);
}

rb_step rb_builtin_return(rb_state *s, rb_value value) {
    rb_fiber *f=s->current; rb_transfer *t=&f->transfer;
    t->kind=RB_X_RETURN; t->target.fiber=f->identity;
    t->target.invocation=f->frames[f->frame_count-1].invocation; t->origin_pc=0;
    rb_root_store(s,&t->value,value); return RB_STEP_TRANSFER;
}
rb_step rb_builtin_fail(rb_state *s, rb_status status) {
    rb_transfer *t=&s->current->transfer;
    if (status==RB_OOM) rb_root_store(s,&s->pending_error,s->core[RB_CORE_OOM]);
    t->kind=RB_X_RAISE; t->target.fiber=t->target.invocation=0; t->origin_pc=0;
    rb_root_store(s,&t->value,s->pending_error); return RB_STEP_TRANSFER;
}
rb_step rb_builtin_error(rb_state *s, unsigned klass, const char *message) {
    return rb_builtin_fail(s,rb_fail(s,klass,message));
}
static rb_step fail(rb_state *s, rb_status status) {
    if (status==RB_LIMIT) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"dispatch resource limit exceeded");
    return rb_builtin_fail(s,status);
}
/* A resolved selector and an indexed argument window; no lookup, allocation,
 * or callback occurs until the trampoline consumes the completed request. */
rb_step rb_private_request(rb_state *s, rb_value receiver, rb_value selector,
                           uint32_t args, uint32_t argc, uint32_t destination) {
    rb_fiber *f=s->current;
    rb_root_store(s,&f->request.receiver,receiver); rb_root_store(s,&f->request.selector,selector);
    f->request.block = RB_NIL; f->request.keywords = RB_UNDEF;
    f->request.args_base=args; f->request.argc=argc; f->request.destination=destination; f->request.call_flags=4;
    return RB_STEP_CALL;
}
/* Keep the possibly allocating intern separate from request publication: def
 * roots its result before interning; bytecode alias/undef root it afterwards. */
rb_value rb_method_hook_name(rb_state *s, rb_class *owner, unsigned mutation) {
    const char *name=mutation==B_REMOVE_METHOD ? "singleton_method_removed" :
                     mutation==B_UNDEF_METHOD ? "singleton_method_undefined" : "singleton_method_added";
    if (owner->attached==RB_NIL) name+=sizeof("singleton_")-1;
    return rb_intern(s,name,strlen(name));
}
rb_step rb_method_hook_call(rb_state *s, rb_class *owner, rb_value hook, uint32_t arg, uint32_t destination) {
    return rb_private_request(s,owner->attached==RB_NIL ? rb_heap_value(owner) : owner->attached,hook,arg,1,destination);
}
static rb_step send_to(rb_state *s, uint32_t frame, rb_value receiver, const char *name,
                       uint32_t args, uint32_t argc, unsigned stage) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame];
    rb_value selector=rb_intern(s,name,strlen(name));
    if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
    f->continuations[r->continuation].stage=(uint16_t)stage;
    return rb_private_request(s,receiver,selector,args,argc,r->base+r->argc);
}
rb_step rb_dispatch_step(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    uint32_t base=r->base,argc=r->argc,slot=base+argc,i; rb_value name; rb_status status;
    if (id==B_RESPOND_MISSING) { if (argc!=2) goto arity; return rb_builtin_return(s,RB_FALSE); }
    if (id==B_METHOD_MISSING) {
        if (!argc) goto arity;
        if (!rb_is_symbol(f->values[base])) goto type;
        return rb_builtin_error(s,RB_CORE_NO_METHOD_ERROR,"undefined or inaccessible method");
    }
    if (c->stage==3) return rb_builtin_return(s,f->values[slot]);
    if (id==B_MISSING_DRIVER) {
        /* This rooted frame owns the extra selector and the original keyword /
         * block packet. Caller operands are never shifted or evaluated again. */
        name=f->values[slot+2];
        for (i=argc;i;--i) rb_root_store(s,&f->values[base+i],f->values[base+i-1]);
        rb_root_store(s,&f->values[base],name);
        status=RB_OK;
        {
            rb_step step=send_to(s,frame,r->self,"method_missing",base,argc+1,3);
            if (step!=RB_STEP_CALL) return step;
        }
        rb_root_store(s,&f->request.block,r->block); rb_root_store(s,&f->request.keywords,r->keywords);
        return RB_STEP_CALL;
    }
    if (!argc || (id==B_ALIAS_METHOD && argc!=2) || (id==B_RESPOND_TO && argc>2)) goto arity;
    if (id<=B_UNDEF_METHOD && !rb_type(r->self,RB_T_CLASS) && !rb_type(r->self,RB_T_MODULE)) goto type;
    if (c->stage==2) return rb_builtin_return(s,rb_truthy(f->values[slot]) ? RB_TRUE : RB_FALSE);
    if (c->stage==1) {
        if (id==B_ALIAS_METHOD) return rb_builtin_return(s,f->values[base]);
        ++c->cursor; c->stage=0;
    }
    if (c->stage>=10) {
        i=c->stage-10;
        if (!rb_type(f->values[slot],RB_T_STRING)) goto type;
        rb_root_store(s,&f->values[base+i],f->values[slot]); c->stage=0;
    }
    for (i=(uint32_t)c->cursor;i<(id==B_ALIAS_METHOD ? 2u : id<=B_UNDEF_METHOD ? argc : 1u);++i) {
        rb_value v=f->values[base+i];
        if (rb_type(v,RB_T_STRING)) {
            rb_string *str=(rb_string *)rb_header_of(v);
            v=rb_intern(s,(const char *)str->bytes,str->length); if (v==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[base+i],v);
        } else if (!rb_is_symbol(v)) {
            rb_value convert=rb_intern(s,"to_str",6); if (convert==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            if (!rb_lookup(rb_lookup_class(s,v),convert)) goto type;
            return send_to(s,frame,v,"to_str",slot+1,0,10+i);
        }
        /* remove/undef convert and commit each name before visiting the next. */
        if (id==B_REMOVE_METHOD || id==B_UNDEF_METHOD) break;
    }
    name=f->values[base];
    if (id==B_SEND || id==B_PUBLIC_SEND) {
        rb_root_store(s,&f->request.receiver,r->self); rb_root_store(s,&f->request.selector,name);
        rb_root_store(s,&f->request.block,r->block); rb_root_store(s,&f->request.keywords,r->keywords);
        f->request.args_base=base+1; f->request.argc=argc-1; f->request.destination=slot;
        f->request.call_flags=id==B_SEND ? 4u : RB_CALL_PUBLIC; c->stage=3; return RB_STEP_CALL;
    }
    if (id==B_RESPOND_TO) {
        rb_class *klass=rb_lookup_class(s,r->self); rb_ancestor *origin; rb_method *entry;
        status=rb_class_prepare(s,klass); if (status!=RB_OK) return fail(s,status);
        origin=klass->lookup_head; entry=rb_lookup_chain(&origin,name);
        if (rb_method_body(entry,&origin) && (!entry->visibility || (argc==2 && rb_truthy(f->values[base+1])))) return rb_builtin_return(s,RB_TRUE);
        rb_root_store(s,&f->values[slot+1],name);
        rb_root_store(s,&f->values[slot+2],argc==2 && rb_truthy(f->values[base+1]) ? RB_TRUE : RB_FALSE);
        f->continuations[r->continuation].stage=2;
        return rb_private_request(s,r->self,s->core[RB_CORE_RESPOND_MISSING_SELECTOR],slot+1,2,slot);
    }
    if (c->cursor>=argc) return rb_builtin_return(s,r->self);
    {
        rb_class *owner=(rb_class *)rb_header_of(r->self);
        rb_value hook;
        name=f->values[base+(uint32_t)c->cursor];
        status=rb_method_mutate(s,owner,name,id==B_ALIAS_METHOD ? f->values[base+1] : RB_NIL,id);
        if (status!=RB_OK) return fail(s,status);
        rb_root_store(s,&f->values[slot+1],name);
        hook=rb_method_hook_name(s,owner,id); if (hook==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        c->stage=1; return rb_method_hook_call(s,owner,hook,slot+1,slot);
    }
arity: return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"wrong number of arguments");
type: return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"method name must be a Symbol or String");
}
rb_status rb_dispatch_init(rb_state *s) {
    unsigned i; rb_status status=rb_install_methods(s,RB_BOOT_DISPATCH); if (status!=RB_OK) return status;
    for (i=0;i<2;++i) {
        rb_method *m=(rb_method *)rb_object_new(s,RB_T_METHOD,sizeof(*m),RB_CORE_COUNT); if (!m) return RB_OOM;
        m->selector=RB_NIL; m->builtin_id=i ? B_CHECK_SPLAT : B_MISSING_DRIVER;
        rb_root_store(s,&s->core[i ? RB_CORE_CHECK_SPLAT : RB_CORE_MISSING_DRIVER],rb_heap_value(m));
    }
    return RB_OK;
}
