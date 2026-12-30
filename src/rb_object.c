#include "rb_internal.h"

/* Lookup occurrences are local to one host. Their tail follows the host's
 * current superclass head, so later superclass prepends remain observable. */
void rb_quick_epoch_bump(rb_state *s) {
    if (s->quick_epoch==UINT64_MAX) {
        rb_header *h, *lists[4] = { s->gc.objects, s->gc.old, s->gc.unswept, s->gc.unswept_old };
        unsigned list;
        for (list=0; list<4; ++list)
            for (h=lists[list]; h; h=h->alloc_next)
                if (h->type==RB_T_CODE) ((rb_code *)h)->ic_epoch=0;
        s->quick_epoch=1;
    } else ++s->quick_epoch;
}
void rb_lookup_changed(rb_state *s) {
#if RB_ENABLE_JIT
    if (s->jit_mode && s->jit) rb_jit_invalidate(s);
#endif
    RB_CACHE_EVENT(s,RB_CACHE_INVALIDATE);
    if (s->lookup_epoch==UINT64_MAX) {
        rb_header *h, *lists[4] = { s->gc.objects, s->gc.old, s->gc.unswept, s->gc.unswept_old };
        unsigned list;
        rb_call_cache_clear(s); /* Flush before an old epoch can be reused. */
        for (list=0; list<4; ++list)
            for (h=lists[list]; h; h=h->alloc_next)
                if (h->type==RB_T_CODE) ((rb_code *)h)->quick_epoch=0;
        RB_CACHE_EVENT(s,RB_CACHE_WRAP); s->lookup_epoch=1;
    } else ++s->lookup_epoch;
    rb_quick_epoch_bump(s);
    rb_sync_quick_epoch(s);
}
static rb_ancestor *occurrence(rb_state *s, rb_class *host, rb_class *module, rb_ancestor *source) {
    rb_ancestor *a=(rb_ancestor *)rb_object_new(s,RB_T_ANCESTOR,sizeof(*a),RB_CORE_COUNT);
    if (!a) return NULL;
    rb_gc_link(s,&a->h,&host->h); a->host=host;
    rb_gc_link(s,&a->h,&module->h); a->module=module;
    rb_gc_link(s,&a->h,(rb_header *)source); a->source=source;
    if (source && ((source->flags & RB_ANCESTOR_SPLIT) ||
        ((source->flags & RB_ANCESTOR_OWN) && source->host->lookup_head!=source))) a->flags=RB_ANCESTOR_SPLIT;
    return a;
}
rb_status rb_class_prepare(rb_state *s, rb_class *klass) {
    for (; klass; klass=klass->superclass) if (!klass->lookup_head) {
        rb_ancestor *a=occurrence(s,klass,klass,NULL);
        if (!a) return RB_OOM;
        a->flags=RB_ANCESTOR_OWN;
        if ((klass->flags & (RB_CLASS_SINGLETON_LEAF | RB_CLASS_CACHED)) != RB_CLASS_SINGLETON_LEAF)
            rb_lookup_changed(s);
        rb_gc_link(s,&klass->h,&a->h); klass->lookup_head=a;
    }
    return RB_OK;
}
rb_ancestor *rb_own_origin(rb_class *klass) {
    rb_ancestor *a;
    for (a=klass->lookup_head; a && !(a->flags & RB_ANCESTOR_OWN); a=a->next) {}
    return a;
}
rb_ancestor *rb_ancestor_next(rb_ancestor *a) {
    if (a->next) return a->next;
    return a->host->superclass ? a->host->superclass->lookup_head : NULL;
}
rb_method *rb_lookup_chain(rb_ancestor **origin, rb_value selector) {
    for (; *origin; *origin=rb_ancestor_next(*origin)) {
        rb_value m=rb_table_get((*origin)->module->methods,selector);
        if (m!=RB_UNDEF) return m==RB_NIL ? NULL : (rb_method *)rb_header_of(m);
    }
    return NULL;
}
int rb_class_has(rb_class *klass, rb_class *module) {
    for (; klass; klass=klass->superclass) {
        rb_ancestor *a;
        if (klass==module) return 1;
        for (a=klass->lookup_head; a; a=a->next) if (a->module==module) return 1;
    }
    return 0;
}
rb_status rb_singleton_class(rb_state *s, rb_value value, rb_class **out) {
    rb_class *old=rb_class_of(s,value);
    rb_status status;
    if (value==RB_NIL || value==RB_TRUE || value==RB_FALSE) { *out=old; return RB_OK; }
    if (!rb_is_heap(value) || rb_type(value,RB_T_BIGINT) || rb_type(value,RB_T_FLOAT) ||
        (rb_type(value,RB_T_STRING) && (((rb_string *)rb_header_of(value))->flags & RB_STR_INTERNED)))
        return rb_fail(s,RB_CORE_TYPE_ERROR,"can't define singleton");
    if (old->attached==value) { *out=old; return rb_class_prepare(s,old); }
    for (;;) {
        rb_value next=value; rb_class *parent=old,*meta;
        /* Prepare missing class-side parents from the top down without native
         * recursion or a separate hierarchy stack. Already published parents
         * remain usable if a later allocation fails. */
        while (rb_type(next,RB_T_CLASS)) {
            rb_class *superclass=((rb_class *)rb_header_of(next))->superclass;
            if (!superclass) { parent=(rb_class *)rb_header_of(s->core[RB_CORE_CLASS]); break; }
            parent=superclass->h.klass;
            if (parent->attached==rb_heap_value(superclass)) break;
            next=rb_heap_value(superclass);
        }
        meta=(rb_class *)rb_object_new(s,RB_T_CLASS,sizeof(*meta),RB_CORE_CLASS);
        if (!meta) return RB_OOM;
        meta->attached=meta->name=RB_NIL;
        if (rb_is_heap(next) && !rb_type(next,RB_T_CLASS) && !rb_type(next,RB_T_MODULE))
            meta->flags |= RB_CLASS_SINGLETON_LEAF;
        rb_gc_store(s,&meta->h,&meta->attached,next);
        rb_gc_link(s,&meta->h,&parent->h); meta->superclass=parent;
        status=rb_class_prepare(s,meta); if (status!=RB_OK) return status;
        rb_gc_link(s,rb_header_of(next),&meta->h); rb_header_of(next)->klass=meta;
        if (!(meta->flags & RB_CLASS_SINGLETON_LEAF)) rb_lookup_changed(s);
        if (next==value) { *out=meta; return RB_OK; }
    }
}

/* Transactional insertion plans reuse all published occurrences. Preparation
 * has no Ruby calls or GC safepoints; all allocation finishes before links and
 * the epoch are committed. Failed preparation leaves every lookup order intact.
 * Scratch buffers are allocator-accounted and released on every exit. */
typedef struct chain_plan {
    struct chain_plan *next;
    rb_class *host;
    rb_ancestor **items;
    size_t count,capacity;
} chain_plan;
static rb_status plan_space(rb_state *s, chain_plan *p, size_t need) {
    size_t cap=p->capacity ? p->capacity : 8; rb_ancestor **items;
    if (need<=p->capacity) return RB_OK;
    while (cap<need) { if (cap>SIZE_MAX/2) return RB_LIMIT; cap*=2; }
    if (cap>UINT32_MAX/sizeof(*items)) return RB_LIMIT;
    items=rb_mem(s,p->items,p->capacity*sizeof(*items),cap*sizeof(*items));
    if (!items) return RB_OOM;
    p->items=items; p->capacity=cap; return RB_OK;
}
static rb_status plan_new(rb_state *s, chain_plan **plans, rb_class *host, chain_plan **out) {
    rb_ancestor *a; rb_status status; chain_plan *p=rb_mem(s,NULL,0,sizeof(*p));
    if (!p) return RB_OOM;
    memset(p,0,sizeof(*p)); p->host=host; p->next=*plans; *plans=p; *out=p;
    for (a=host->lookup_head; a; a=a->next) {
        status=plan_space(s,p,p->count+1); if (status!=RB_OK) return status;
        p->items[p->count++]=a;
    }
    return RB_OK;
}
static size_t position(chain_plan *p, rb_ancestor *a) {
    size_t i; for (i=0;i<p->count && p->items[i]!=a;++i) {} return i;
}
static int copied_from(rb_ancestor *a, rb_ancestor *source) {
    for (; a; a=a->source) if (a==source) return 1;
    return 0;
}
static size_t prefix_start(chain_plan *p, rb_ancestor *anchor, rb_class *module) {
    size_t start=position(p,anchor);
    while (start) {
        rb_ancestor *a;
        for (a=module->lookup_head; a && !(a->flags & RB_ANCESTOR_OWN); a=a->next)
            if (copied_from(p->items[start-1],a) || p->items[start-1]->module==a->module) break;
        if (!a || (a->flags & RB_ANCESTOR_OWN)) break;
        --start;
    }
    return start;
}
static rb_status import_chain(rb_state *s, chain_plan *p, rb_ancestor *anchor,
                               rb_class *module, rb_ancestor **source, rb_ancestor **mapping,
                               size_t count, int prepend, int propagation) {
    size_t cursor=prepend ? (propagation ? prefix_start(p,anchor,module) : 0) : position(p,anchor)+1;
    size_t start=propagation ? cursor : 0, i;
    rb_ancestor *end=prepend ? anchor : NULL;
    int inherited=!prepend;
    if (propagation && !prepend) {
        rb_ancestor *own=rb_own_origin(p->host);
        if (position(p,anchor)<position(p,own)) { end=own; inherited=0; }
    }
    for (i=0;i<count;++i) {
        size_t j,limit=end ? position(p,end) : p->count;
        rb_ancestor *found=NULL, *a; rb_status status;
        for (j=start;j<limit;++j) if (p->items[j]->module==source[i]->module) { found=p->items[j]; break; }
        if (!found && inherited) {
            rb_class *superclass=p->host->superclass;
            for (a=superclass ? superclass->lookup_head : NULL; a; a=rb_ancestor_next(a))
                if (a->module==source[i]->module) { found=a; break; }
        }
        if (found) { if (j<limit && j>=cursor) cursor=j+1; }
        else {
            status=plan_space(s,p,p->count+1); if (status!=RB_OK) return status;
            found=occurrence(s,p->host,source[i]->module,source[i]); if (!found) return RB_OOM;
            memmove(p->items+cursor+1,p->items+cursor,(p->count-cursor)*sizeof(*p->items));
            p->items[cursor++]=found; ++p->count;
        }
        if (mapping) mapping[i]=found;
    }
    return RB_OK;
}
static rb_status mixin(rb_state *s, rb_class *host, rb_class *module, int prepend) {
    chain_plan *plans=NULL,*base=NULL,*p; rb_ancestor *a,**source=NULL,**mapping=NULL;
    rb_header *h,*lists[4]; rb_status status; size_t count=0,i,old_count; unsigned list;
    if (rb_class_has(module,host)) return rb_fail(s,RB_CORE_ARGUMENT_ERROR,"cyclic include or prepend detected");
    status=rb_class_prepare(s,host); if (status!=RB_OK) return status;
    status=rb_class_prepare(s,module); if (status!=RB_OK) return status;
    for (a=module->lookup_head;a;a=a->next) ++count;
    if (count>SIZE_MAX/(2*sizeof(*source))) return RB_LIMIT;
    source=rb_mem(s,NULL,0,2*count*sizeof(*source)); if (!source) return RB_OOM;
    mapping=source+count;
    for (a=module->lookup_head,i=0;a;a=a->next) source[i++]=a;
    status=plan_new(s,&plans,host,&base); if (status!=RB_OK) goto done;
    old_count=base->count;
    status=import_chain(s,base,rb_own_origin(host),host,source,mapping,count,prepend,0);
    if (status!=RB_OK || old_count==base->count) goto done;
    if (host->h.type==RB_T_MODULE) {
        lists[0]=s->gc.objects; lists[1]=s->gc.old; lists[2]=s->gc.unswept; lists[3]=s->gc.unswept_old;
        for (list=0;list<4;++list) for (h=lists[list];h;h=h->alloc_next) {
            rb_class *other=(rb_class *)h;
            if ((h->type!=RB_T_CLASS && h->type!=RB_T_MODULE) || other==host) continue;
            /* An unmarked unswept host may already have swept children. */
            if (s->gc.phase==RB_GC_SWEEP && h->epoch!=s->gc.epoch) continue;
            for (a=other->lookup_head;a && a->module!=host;a=a->next) {}
            if (!a) continue;
            status=plan_new(s,&plans,other,&p); if (status!=RB_OK) goto done;
            for (a=other->lookup_head;a;a=a->next) if (a->module==host) {
                status=import_chain(s,p,a,host,mapping,NULL,count,prepend,1);
                if (status!=RB_OK) goto done;
                /* An occurrence imported after its module already had a
                 * prepend prefix retains a second insertion point after the
                 * origin. This is observable in Ruby 3.4 late propagation. */
                if (prepend && (a->flags & RB_ANCESTOR_SPLIT)) {
                    status=import_chain(s,p,a,host,mapping,NULL,count,0,1);
                    if (status!=RB_OK) goto done;
                }
            }
        }
    }
    for (p=plans;p;p=p->next) {
        for (i=0;i<p->count;++i) {
            rb_ancestor *next=i+1<p->count ? p->items[i+1] : NULL;
            rb_gc_link(s,&p->items[i]->h,(rb_header *)next); p->items[i]->next=next;
        }
        rb_gc_link(s,&p->host->h,&p->items[0]->h); p->host->lookup_head=p->items[0];
    }
    if (!(s->flags & RB_BOOT) && !(s->flags & RB_STATE_CUSTOM_EQ)) {
        for (i=0;i<count;++i) {
            rb_table *mt=source[i]->module->methods;
            if (!mt) continue;
            if (rb_table_get(mt,s->core[RB_CORE_EQ_SELECTOR])!=RB_UNDEF) {
                s->flags |= RB_STATE_CUSTOM_EQ; break;
            }
            for (uint32_t j=0;j<mt->used;++j) {
                rb_value k=mt->pairs[j].key;
                if (rb_is_symbol(k)) {
                    uint32_t si=rb_symbol_index(k);
                    if (si<s->symbol_count && s->symbols[si].name &&
                        s->symbols[si].generation==rb_symbol_generation(k)) {
                        const rb_name *nm=(const rb_name *)s->symbols[si].name;
                        if (nm->length==2 && nm->bytes[0]=='!' && nm->bytes[1]=='=') {
                            s->flags |= RB_STATE_CUSTOM_EQ; break;
                        }
                    }
                }
            }
            if (s->flags & RB_STATE_CUSTOM_EQ) break;
        }
    }
    rb_lookup_changed(s);
done:
    while (plans) {
        p=plans; plans=p->next;
        if (p->items) rb_mem(s,p->items,p->capacity*sizeof(*p->items),0);
        rb_mem(s,p,sizeof(*p),0);
    }
    rb_mem(s,source,2*count*sizeof(*source),0); return status;
}
static rb_step object_fail(rb_state *s, rb_status status) {
    if (status==RB_LIMIT) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"object model resource limit exceeded");
    return rb_builtin_fail(s,status);
}
rb_step rb_object_step(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    uint32_t base=r->base,argc=r->argc,slot=base+argc,i; rb_class *klass; rb_status status;
    if (id==B_CLASS_OF || id==B_SINGLETON_CLASS) {
        if (argc) goto arity;
        klass=rb_class_of(s,r->self);
        if (id==B_SINGLETON_CLASS) { status=rb_singleton_class(s,r->self,&klass); if (status!=RB_OK) return object_fail(s,status); }
        else while (klass->attached!=RB_NIL) klass=klass->superclass;
        return rb_builtin_return(s,rb_heap_value(klass));
    }
    if (!rb_type(r->self,RB_T_CLASS) && !rb_type(r->self,RB_T_MODULE)) goto type;
    klass=(rb_class *)rb_header_of(r->self);
    if (id==B_INCLUDED || id==B_PREPENDED) { if (argc!=1) goto arity; return rb_builtin_return(s,RB_NIL); }
    if (id==B_MODULE_NAME || id==B_SUPERCLASS) {
        if (argc) goto arity;
        if (id==B_MODULE_NAME) return rb_builtin_return(s,klass->name);
        if (klass->h.type!=RB_T_CLASS) goto type;
        return rb_builtin_return(s,klass->superclass ? rb_heap_value(klass->superclass) : RB_NIL);
    }
    if (id==B_MODULE_INCLUDE_P) {
        if (argc!=1) goto arity;
        if (!rb_type(f->values[base],RB_T_MODULE)) goto type;
        return rb_builtin_return(s,f->values[base]!=r->self && rb_class_has(klass,(rb_class *)rb_header_of(f->values[base])) ? RB_TRUE : RB_FALSE);
    }
    if (id==B_APPEND_FEATURES || id==B_PREPEND_FEATURES) {
        if (argc!=1) goto arity;
        if (klass->h.type!=RB_T_MODULE || (!rb_type(f->values[base],RB_T_CLASS) && !rb_type(f->values[base],RB_T_MODULE))) goto type;
        status=mixin(s,(rb_class *)rb_header_of(f->values[base]),klass,id==B_PREPEND_FEATURES);
        return status==RB_OK ? rb_builtin_return(s,r->self) : object_fail(s,status);
    }
    if (id==B_INCLUDE || id==B_PREPEND) {
        const char *method; rb_value selector;
        if (!argc) goto arity;
        if (!c->stage) {
            /* Validate the whole argument list before the first user hook. */
            for (i=0;i<argc;++i) if (!rb_type(f->values[base+i],RB_T_MODULE)) goto type;
            c->cursor=argc; c->stage=1;
        }
        if (c->stage==3) { --c->cursor; c->stage=1; }
        if (!c->cursor) return rb_builtin_return(s,r->self);
        method=c->stage==1 ? (id==B_INCLUDE ? "append_features" : "prepend_features") :
            (id==B_INCLUDE ? "included" : "prepended");
        selector=rb_intern(s,method,strlen(method)); if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        rb_root_store(s,&f->values[slot+1],r->self);
        ++c->stage; return rb_private_request(s,f->values[base+(uint32_t)c->cursor-1],selector,slot+1,1,slot);
    }
    if (id==B_ANCESTORS) {
        rb_array *result; rb_ancestor *a; uint32_t count=0,work=128;
        if (argc) goto arity;
        if (!c->stage) {
            status=rb_class_prepare(s,klass); if (status!=RB_OK) return object_fail(s,status);
            for (a=klass->lookup_head;a;a=rb_ancestor_next(a)) { if (count==UINT32_MAX) return object_fail(s,RB_LIMIT); ++count; }
            result=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*result),RB_CORE_ARRAY);
            if (!result) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[slot],rb_heap_value(result));
            result->items=rb_mem(s,NULL,0,(size_t)count*sizeof(*result->items));
            if (!result->items) return rb_builtin_fail(s,RB_OOM);
            result->capacity=count;
            rb_root_store(s,&f->values[slot+1],rb_heap_value(klass->lookup_head)); c->stage=1;
        }
        result=(rb_array *)rb_header_of(f->values[slot]);
        a=f->values[slot+1]==RB_NIL ? NULL : (rb_ancestor *)rb_header_of(f->values[slot+1]);
        while (a && work--) {
            rb_gc_store(s,&result->h,&result->items[result->length++],rb_heap_value(a->module)); a=rb_ancestor_next(a);
        }
        rb_root_store(s,&f->values[slot+1],a ? rb_heap_value(a) : RB_NIL);
        return a ? RB_STEP_DISPATCH : rb_builtin_return(s,f->values[slot]);
    }
    return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,"unknown object operation");
arity: return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"wrong number of arguments");
type: return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"class or module required");
}
rb_status rb_objects_init(rb_state *s) {
    size_t i; rb_status status;
    for (i=0;i<RB_CORE_TOP_SELF;++i) {
        status=rb_class_prepare(s,(rb_class *)rb_header_of(s->core[i])); if (status!=RB_OK) return status;
    }
    {
        static const unsigned enumerable[]={RB_CORE_ARRAY,RB_CORE_HASH,RB_CORE_ENUMERATOR,RB_CORE_RANGE};
        static const unsigned comparable[]={RB_CORE_FLOAT,RB_CORE_INTEGER,RB_CORE_STRING};
        for (i=0;i<sizeof(enumerable)/sizeof(*enumerable);++i) {
            status=mixin(s,(rb_class *)rb_header_of(s->core[enumerable[i]]),
                (rb_class *)rb_header_of(s->core[RB_CORE_ENUMERABLE]),0);
            if (status!=RB_OK) return status;
        }
        for (i=0;i<sizeof(comparable)/sizeof(*comparable);++i) {
            status=mixin(s,(rb_class *)rb_header_of(s->core[comparable[i]]),
                (rb_class *)rb_header_of(s->core[RB_CORE_COMPARABLE]),0);
            if (status!=RB_OK) return status;
        }
    }
    return rb_install_methods(s,RB_BOOT_OBJECTS);
}
