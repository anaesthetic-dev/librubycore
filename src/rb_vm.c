#include "rb_internal.h"

/* Visibility forwarding continues after the selected stable occurrence. */
rb_method *rb_method_body(rb_method *m, rb_ancestor **origin) {
    while (m && (m->flags & M_VISIBILITY)) {
        if (!*origin) return NULL;
        *origin=rb_ancestor_next(*origin); m=rb_lookup_chain(origin,m->selector);
    }
    if (m && m->alias_origin && *origin) {
        rb_ancestor *a=*origin,*source;
        for (source=a;source && source!=m->alias_origin;source=source->source) {}
        if (!source) for (a=a->host->lookup_head;a;a=rb_ancestor_next(a)) {
            for (source=a;source && source!=m->alias_origin;source=source->source) {}
            if (source) break;
        }
        if (!a) return NULL;
        *origin=a;
    }
    return m;
}
static rb_status install_method(rb_state *s, rb_class *owner, rb_value name,
                                rb_code *code, unsigned builtin, unsigned visibility,
                                unsigned flags, rb_method *original, rb_ancestor *alias_origin) {
    rb_handle_scope roots;
    rb_handle keep;
    rb_method *m;
    rb_status status = rb_scope_open(s, &roots);
    if (status != RB_OK) return status;
    status = rb_handle_push(&roots, name, &keep);
    if (status != RB_OK) { rb_scope_close(&roots); return status; }
    m = (rb_method *)rb_object_new(s, RB_T_METHOD, sizeof(*m), RB_CORE_COUNT);
    if (!m) { rb_scope_close(&roots); return RB_OOM; }
    m->selector = RB_NIL;
    rb_gc_link(s, &m->h, (rb_header *)code); m->code = code;
    rb_gc_link(s, &m->h, &owner->h); m->owner = owner;
    rb_gc_store(s, &m->h, &m->selector, original ? original->selector : name);
    rb_gc_link(s,&m->h,(rb_header *)alias_origin); m->alias_origin=alias_origin;
    m->builtin_id = builtin; m->visibility = visibility; m->flags = flags;
    rb_root_store(s, &s->roots[keep.index].value, rb_heap_value(m));
    if (!owner->methods) {
        rb_table *t = rb_table_new(s,RB_TABLE_PAIRS);
        if (!t) status = RB_OOM;
        else {
            if ((owner->flags & (RB_CLASS_SINGLETON_LEAF | RB_CLASS_CACHED)) != RB_CLASS_SINGLETON_LEAF)
                rb_lookup_changed(s);
            rb_gc_link(s, &owner->h, &t->h); owner->methods = t;
        }
    }
    if (status == RB_OK) {
        /* No hook or safepoint can observe a new entry under an old epoch. */
        int eq_mut = !(s->flags & RB_BOOT) && (name == s->core[RB_CORE_EQ_SELECTOR] ||
            (owner->attached == s->core[RB_CORE_RANGE] && name == s->core[RB_CORE_CASE_EQ_SELECTOR]) ||
            (rb_is_symbol(name) && rb_symbol_index(name) < s->symbol_count &&
             s->symbols[rb_symbol_index(name)].name &&
             ((const rb_name *)s->symbols[rb_symbol_index(name)].name)->length == 2 &&
             !memcmp(((const rb_name *)s->symbols[rb_symbol_index(name)].name)->bytes, "!=", 2)));
        if (eq_mut) s->flags |= RB_STATE_CUSTOM_EQ;
        if (eq_mut || (owner->flags & (RB_CLASS_SINGLETON_LEAF | RB_CLASS_CACHED)) != RB_CLASS_SINGLETON_LEAF)
            rb_lookup_changed(s);
        status = rb_table_set(s, owner->methods, name, rb_heap_value(m));
    }
    rb_scope_close(&roots);
    return status;
}
rb_status rb_define_private(rb_state *s,rb_class *owner,rb_value name,unsigned builtin) {
    return install_method(s,owner,name,NULL,builtin,1,0,NULL,NULL);
}
rb_status rb_const_store(rb_state *s,rb_class *scope,rb_value name,rb_value value) {
    if (scope->h.flags & RB_OBJ_FROZEN) return rb_fail(s,RB_CORE_FROZEN_ERROR,"frozen namespace");
    if (!scope->constants) {
        rb_table *table=rb_table_new(s,RB_TABLE_PAIRS);
        if (!table) return RB_OOM;
        rb_gc_link(s,&scope->h,&table->h); scope->constants=table;
    }
    rb_lookup_changed(s);
    return rb_table_set(s,scope->constants,name,value);
}
/* No safepoints before publication. Both Ruby and native definitions use the
 * same ancestry and fully qualified frozen name. */
rb_status rb_namespace_new(rb_state *s,rb_class *scope,rb_value name,rb_class *superclass,rb_class **out) {
    rb_class *klass,*object=(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
    rb_status status;
    int module=!superclass;
    klass = (rb_class *)rb_object_new(s, module ? RB_T_MODULE : RB_T_CLASS, sizeof(*klass), module ? RB_CORE_MODULE : RB_CORE_CLASS);
    if (!klass) return RB_OOM;
    klass->attached = klass->name = RB_NIL;
    if (!module) { rb_gc_link(s, &klass->h, &superclass->h); klass->superclass = superclass; }
    status=rb_class_prepare(s,klass); if (status!=RB_OK) return status;
    {
        rb_name *part = (rb_name *)s->symbols[rb_symbol_index(name)].name;
        rb_string *prefix = scope != object && rb_type(scope->name, RB_T_STRING) ?
            (rb_string *)rb_header_of(scope->name) : NULL;
        size_t offset=prefix ? (size_t)prefix->length+2 : 0;
        size_t length=offset+part->length;
        rb_string *text;
        if (length>UINT32_MAX) return RB_LIMIT;
        text=rb_string_alloc(s,(uint32_t)length);
        if (!text) return RB_OOM;
        if (prefix) {
            if (prefix->length) memcpy(text->bytes,prefix->bytes,prefix->length);
            memcpy(text->bytes+prefix->length,"::",2);
        }
        if (part->length) memcpy(text->bytes+offset,part->bytes,part->length);
        text->length=(uint32_t)length; text->h.flags|=RB_OBJ_FROZEN;
        rb_gc_store(s,&klass->h,&klass->name,rb_heap_value(text));
    }
    *out=klass;
    return rb_const_store(s,scope,name,rb_heap_value(klass));
}
static int selector_is(rb_state *s, rb_value symbol, const char *text) {
    uint32_t index;
    rb_name *name;
    if (!rb_is_symbol(symbol)) return 0;
    index = rb_symbol_index(symbol);
    if (index >= s->symbol_count || !s->symbols[index].name ||
        s->symbols[index].generation != rb_symbol_generation(symbol)) return 0;
    name = (rb_name *)s->symbols[index].name;
    return name->length == strlen(text) && !memcmp(name->bytes, text, name->length);
}
rb_status rb_define(rb_state *s, rb_class *owner, rb_value name, rb_code *code, unsigned builtin) {
    unsigned visibility = selector_is(s, name, "initialize") || builtin == B_BINDING ||
        (builtin>=B_REQUIRE && builtin<=B_AUTOLOAD_P && owner==(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT])) ||
        builtin == B_RAISE || builtin == B_PUBLIC || builtin == B_PRIVATE || builtin == B_PROTECTED ||
        builtin == B_METHOD_ADDED || builtin==B_LAMBDA || builtin==B_PROC_FROM_BLOCK || builtin==B_METHOD_MISSING || builtin==B_RESPOND_MISSING ||
        (builtin>=B_APPEND_FEATURES && builtin<=B_PREPENDED) ||
        (builtin == B_EVAL && owner == (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]));
    return install_method(s, owner, name, code, builtin, visibility, 0, NULL, NULL);
}
static rb_status named_visibility(rb_state *s, rb_class *owner, rb_value name, unsigned visibility) {
    rb_ancestor *origin=rb_own_origin(owner);
    rb_method *m = rb_lookup_chain(&origin,name);
    if (!rb_method_body(m,&origin)) return rb_fail(s, RB_CORE_NAME_ERROR, "undefined method for visibility change");
    if (m->visibility == visibility) return RB_OK;
    if (m->owner != owner)
        return install_method(s, owner, name, NULL, 0, visibility, M_VISIBILITY, NULL, NULL);
    /* Published descriptors, including those retained by active frames, are immutable. */
    return install_method(s, owner, name, m->code, m->builtin_id, visibility, m->flags, m, m->alias_origin);
}
rb_status rb_method_mutate(rb_state *s, rb_class *owner, rb_value name, rb_value old, unsigned id) {
    rb_ancestor *origin=owner->lookup_head; rb_method *entry,*body; rb_status status;
    if (id==B_REMOVE_METHOD) {
        rb_table *t=owner->methods; uint32_t i;
        if (t) for (i=0;i<t->used;++i) if (t->pairs[i].key==name && t->pairs[i].value!=RB_NIL) {
            t->pairs[i].key=t->pairs[i].value=RB_UNDEF; --t->live; ++t->mutation;
            if (!(s->flags & RB_BOOT) && (name==s->core[RB_CORE_EQ_SELECTOR] ||
                (owner->attached==s->core[RB_CORE_RANGE] && name==s->core[RB_CORE_CASE_EQ_SELECTOR]) ||
                selector_is(s,name,"!=")))
                s->flags |= RB_STATE_CUSTOM_EQ;
            rb_lookup_changed(s); return RB_OK;
        }
        return rb_fail(s,RB_CORE_NAME_ERROR,"method not defined in receiver");
    }
    entry=rb_lookup_chain(&origin,id==B_ALIAS_METHOD ? old : name);
    if (!entry && owner->h.type==RB_T_MODULE) {
        origin=((rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]))->lookup_head;
        entry=rb_lookup_chain(&origin,id==B_ALIAS_METHOD ? old : name);
    }
    body=rb_method_body(entry,&origin);
    if (!body) return rb_fail(s,RB_CORE_NAME_ERROR,"undefined method for mutation");
    if (id==B_ALIAS_METHOD)
        return install_method(s,owner,name,body->code,body->builtin_id,entry->visibility,0,body,origin);
    if (!owner->methods) {
        rb_table *t=rb_table_new(s,RB_TABLE_PAIRS); if (!t) return RB_OOM;
        rb_gc_link(s,&owner->h,&t->h); owner->methods=t;
    }
    status=rb_table_set(s,owner->methods,name,RB_NIL);
    if (status==RB_OK) {
        if (!(s->flags & RB_BOOT) && (name==s->core[RB_CORE_EQ_SELECTOR] ||
            (owner->attached==s->core[RB_CORE_RANGE] && name==s->core[RB_CORE_CASE_EQ_SELECTOR]) ||
            selector_is(s,name,"!=")))
            s->flags |= RB_STATE_CUSTOM_EQ;
        rb_lookup_changed(s);
    }
    return status;
}
rb_cref *rb_new_cref(rb_state *s, rb_class *scope, rb_cref *outer, unsigned visibility) {
    rb_cref *cref = (rb_cref *)rb_object_new(s, RB_T_CREF, sizeof(*cref), RB_CORE_COUNT);
    if (!cref) return NULL;
    cref->refinements = RB_NIL; cref->default_visibility = visibility;
    rb_gc_link(s, &cref->h, &scope->h); cref->scope = scope;
    rb_gc_link(s, &cref->h, (rb_header *)outer); cref->outer = outer;
    return cref;
}
static rb_cref *visibility_cref(rb_state *s, rb_cref *old, unsigned visibility) {
    rb_class *scope = old ? old->scope : (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
    rb_cref *cref = rb_new_cref(s, scope, old ? old->outer : NULL, visibility);
    if (cref && old) {
        rb_gc_store(s, &cref->h, &cref->refinements, old->refinements);
        cref->flags = old->flags;
    }
    return cref;
}

static rb_step transfer(rb_state *s, unsigned kind, rb_target target, rb_value value) {
    rb_fiber *f = s->current;
    rb_transfer *t = &f->transfer;
    t->kind = kind; t->target = target;
    t->origin_pc = f->frame_count ? f->frames[f->frame_count-1].pc : 0;
    if (t->origin_pc >= 4) t->origin_pc -= 4;
    rb_root_store(s, &t->value, value);
    return RB_STEP_TRANSFER;
}
static void clear_transfer(rb_fiber *f) {
    f->transfer.kind = RB_X_NONE;
    f->transfer.value = RB_NIL;
}
static int live_target(rb_fiber *f, rb_target target) {
    uint32_t i;
    if (target.fiber != f->identity || !target.invocation) return 0;
    for (i = 0; i < f->frame_count; ++i)
        if (f->frames[i].invocation == target.invocation) return 1;
    return 0;
}
static rb_step raised(rb_state *s) {
    if (s->pending_error==RB_NIL) rb_fail(s,RB_CORE_RANGE_ERROR,"execution resource limit exceeded");
    rb_target none = {0, 0}; return transfer(s, RB_X_RAISE, none, s->pending_error);
}
static rb_step failed(rb_state *s, rb_status status) {
    /* An ensure may retain an older pending_error. A fresh resource failure
     * replaces it; the original transfer remains rooted in its continuation. */
    if (status == RB_LIMIT) rb_fail(s, RB_CORE_RANGE_ERROR, "execution resource limit exceeded");
    else if (status == RB_OOM) rb_root_store(s, &s->pending_error, s->core[RB_CORE_OOM]);
    return raised(s);
}
static rb_step vm_error(rb_state *s, unsigned klass, const char *message) {
    return failed(s,rb_fail(s,klass,message));
}
static rb_step returned(rb_state *s, rb_value value) {
    rb_fiber *f = s->current;
    rb_target home = {f->identity, f->frames[f->frame_count-1].invocation};
    return transfer(s, RB_X_RETURN, home, value);
}
static void region_restore(rb_state *s, rb_frame *r, const rb_handler *h) {
    rb_fiber *f = s->current;
    rb_value previous = f->values[r->base+h->value_slot];
    rb_gc_store(s, &f->h, &f->handled_exception, previous);
    rb_root_store(s, &s->pending_error, previous);
}
static rb_handler *frame_region(rb_fiber *f, rb_frame *r, uint32_t id) {
    rb_code *code=r->code; rb_handler *h;
    if (!code->handlers || id>=code->handler_count || id>=code->unwind_reserve ||
        r->unwind_base>f->cont_count || id>=f->cont_count-r->unwind_base) return NULL;
    h=&code->handlers[id];
    return h->value_slot<r->nslot && (h->next==RB_NO_INDEX || h->next<id) ? h : NULL;
}
static rb_handler *exception_region(rb_fiber *f, rb_frame *r, uint32_t id) {
    rb_handler *h=frame_region(f,r,id);
    return h && !(h->kind & ~(RB_H_ENSURE|RB_H_RESCUE)) ? h : NULL;
}
static rb_step restart(rb_state *s, rb_frame *r, uint32_t pc) {
    rb_target home={s->current->identity,r->invocation};
    (void)transfer(s,RB_X_REDO,home,RB_NIL); s->current->transfer.origin_pc=pc;
    return RB_STEP_TRANSFER;
}
static rb_step outer_redo(rb_state *s, uint32_t operands) {
    rb_fiber *f=s->current; uint32_t i=f->frame_count-1,pc,id;
    rb_frame *r=&f->frames[i]; rb_code *code=r->code;
    if (operands || !(code->h.flags & RB_CODE_REDO_CATCH)) goto invalid;
    if ((code->flags & (C_PROC|C_CLASS|C_METHOD|C_RAW_ARGS))!=C_CLASS) {
        pc=rb_code_redo_body(code); if (pc==RB_NO_INDEX || r->pc>pc) goto invalid;
    }
    for (id=r->handler;id!=RB_NO_INDEX;) {
        rb_handler *h=exception_region(f,r,id); if (!h) goto invalid;
        id=h->next;
    }
    /* No borrowed frame pointer or origin Fiber survives the search. Freeze a
     * live invocation and logical PC before running any intervening cleanup. */
    while (i) {
        r=&f->frames[--i]; code=r->code;
        if (!code || !(code->h.flags & RB_CODE_REDO_CATCH)) continue;
        for (id=r->handler;id!=RB_NO_INDEX;) {
            rb_handler *h=frame_region(f,r,id); if (!h) goto invalid;
            if (h->kind==RB_H_LOOP) {
                if ((h->end_pc&3u) || h->end_pc>=code->word_count || r->pc<=h->start_pc || r->pc>h->entry_pc) goto invalid;
                return restart(s,r,h->end_pc);
            }
            id=h->next;
        }
        if ((code->flags & (C_PROC|C_RAW_ARGS))!=C_PROC) continue;
        pc=rb_code_redo_body(code); if (pc==RB_NO_INDEX) goto invalid;
        if (pc<r->pc) return restart(s,r,pc);
    }
    return vm_error(s,RB_CORE_LOCAL_JUMP_ERROR,"unexpected redo");
invalid:
    return vm_error(s,RB_CORE_RUNTIME_ERROR,"invalid outer redo");
}
/* Loops own indexed records, not invocations or exception contexts. All routing
 * uses the already reserved vectors and publishes before the next VM poll. */
static rb_step loop_step(rb_state *s, unsigned op, uint32_t a, uint32_t b, uint32_t action) {
    rb_fiber *f=s->current;
    rb_frame *r=&f->frames[f->frame_count-1]; rb_code *code=r->code;
    uint32_t id=op==OP_LOOP_CONTROL ? b : a, at;
    rb_handler *h;
    rb_target home={f->identity,r->invocation}; rb_value value;
    if (op==OP_LOOP_CONTROL && action==RB_X_REDO) {
        if (a || b>=r->pc || b!=rb_code_redo_body(code)) goto invalid;
        id=RB_NO_INDEX; value=RB_NIL; goto route;
    }
    h=frame_region(f,r,id);
    if (!h || h->kind!=RB_H_LOOP || h->transfer_mask || h->value_slot<code->local_count) goto invalid;
    if (op!=OP_LOOP_CONTROL) {
        if (action || b>(uint32_t)(op==OP_LOOP_ENTER)) goto invalid;
        if (op==OP_LOOP_ENTER) {
            uint32_t branch, back, leave;
            if (r->handler!=h->next || r->pc!=h->start_pc ||
                ((h->end_pc|h->entry_pc|h->resume_pc)&3u) ||
                h->start_pc>=h->end_pc || h->end_pc>=h->entry_pc || h->entry_pc>=h->resume_pc ||
                h->resume_pc-h->entry_pc!=4 || h->resume_pc>=code->word_count) goto invalid;
            branch=h->end_pc-4; back=h->entry_pc-4; leave=h->entry_pc;
            if ((rb_code_word(code,branch)!=OP_BRANCH_TRUE && rb_code_word(code,branch)!=OP_BRANCH_FALSE) ||
                rb_code_word(code,branch+1)>=r->nslot || rb_code_word(code,branch+2)!=leave || rb_code_word(code,branch+3) ||
                rb_code_word(code,back)!=OP_JUMP || rb_code_word(code,back+1) || rb_code_word(code,back+2)!=h->start_pc || rb_code_word(code,back+3) ||
                rb_code_word(code,leave)!=OP_LOOP_LEAVE || rb_code_word(code,leave+1)!=id || rb_code_word(code,leave+2) || rb_code_word(code,leave+3)) goto invalid;
            f->values[r->base+h->value_slot] = RB_NIL;
            r->handler=id;
            if (b) r->pc=h->end_pc; /* post-test: first entry uses the validated redo destination */
        } else {
            if (r->handler!=id || r->pc!=h->resume_pc) goto invalid;
            r->handler=h->next;
        }
        return RB_STEP_DISPATCH;
    }
    if (r->pc<=h->start_pc || r->pc>h->entry_pc || action<RB_X_LOOP_BREAK || action>RB_X_LOOP_REDO ||
        (action==RB_X_LOOP_REDO ? a!=0 : a>=r->nslot)) goto invalid;
    value=action==RB_X_LOOP_REDO ? RB_NIL : f->values[r->base+a];
route:
    /* Only the lexically nearest active loop may receive this instruction. */
    for (at=r->handler;at!=id;at=code->handlers[at].next) {
        if (!exception_region(f,r,at)) goto invalid;
    }
    (void)transfer(s,action,home,value); f->transfer.origin_pc=action==RB_X_REDO ? b : id;
    return RB_STEP_TRANSFER;
invalid:
    return vm_error(s,RB_CORE_RUNTIME_ERROR,"invalid loop region or control");
}
static int exception_class(rb_state *s, rb_class *klass) {
    rb_class *exception = (rb_class *)rb_header_of(s->core[RB_CORE_EXCEPTION]);
    for (; klass; klass = klass->superclass) if (klass == exception) return 1;
    return 0;
}
static rb_step builtin_call(rb_state *s, rb_index frame, rb_value self, const char *method,
                            uint32_t args, uint32_t argc, uint32_t destination) {
    rb_fiber *f = s->current;
    rb_value name = rb_intern(s, method, strlen(method));
    if (name == RB_UNDEF) return failed(s, RB_OOM);
    f->continuations[f->frames[frame].continuation].stage = 1;
    return rb_private_request(s,self,name,args,argc,destination);
}
static rb_value env_get(rb_state *s, rb_frame *r, uint32_t depth, uint32_t slot) {
    rb_fiber *f = s->current;
    rb_env *e;
    rb_upvalue *u;
    while (depth && (r->flags & RB_F_LIVE_OUTER)) {
        --depth;
        r = &f->frames[r->outer_frame];
    }
    if (!depth) return rb_local_get(s, (uint32_t)(r - f->frames), slot);
    e = r->env;
    if (r->flags & RB_F_LAZY_ENV) --depth;
    while (depth--) e = e->outer;
    u = e->cells[slot];
    assert(u);
    return u->state == RB_UV_CLOSED ? u->closed : u->owner->values[u->slot];
}
static void env_set(rb_state *s, rb_frame *r, uint32_t depth, uint32_t slot, rb_value v) {
    rb_fiber *f = s->current;
    rb_env *e;
    rb_upvalue *u;
    while (depth && (r->flags & RB_F_LIVE_OUTER)) {
        --depth;
        r = &f->frames[r->outer_frame];
    }
    if (!depth) { rb_local_set(s, (uint32_t)(r - f->frames), slot, v); return; }
    e = r->env;
    if (r->flags & RB_F_LAZY_ENV) --depth;
    while (depth--) e = e->outer;
    u = e->cells[slot]; assert(u);
    if (u->state == RB_UV_CLOSED) rb_gc_store(s, &u->h, &u->closed, v);
    else rb_root_store(s, &u->owner->values[u->slot], v);
}
rb_value rb_lookup_constant(rb_state *s, rb_cref *cref, rb_value name) {
    rb_cref *key_cref = cref;
    rb_class *scope = cref ? cref->scope : (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
    rb_value v = RB_UNDEF; rb_ancestor *a;
    for (; cref; cref = cref->outer) {
        v = rb_table_get(cref->scope->constants, name);
        if (v != RB_UNDEF) goto found;
    }
    for (a=scope->lookup_head;a;a=rb_ancestor_next(a)) {
        v = rb_table_get(a->module->constants, name);
        if (v != RB_UNDEF) goto found;
    }
    if (scope->h.type==RB_T_MODULE) {
        rb_class *object=(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
        for (a=object->lookup_head;a;a=rb_ancestor_next(a)) {
            v=rb_table_get(a->module->constants,name); if (v!=RB_UNDEF) goto found;
        }
    }
    return RB_UNDEF;
found:
    if (rb_type(v,RB_T_AUTOLOAD)) return v;
#if RB_CALL_CACHE_SIZE
    if (s->gc.phase != RB_GC_SWEEP) {
        uint32_t idx = (rb_symbol_index(name) ^ (uint32_t)((uintptr_t)key_cref >> 5)) & (RB_CONST_CACHE_SIZE - 1);
        rb_const_cache *cc = &s->const_cache[idx];
        cc->cref = key_cref; cc->name = name; cc->value = v;
        cc->epoch = s->lookup_epoch;
    }
#else
    (void)key_cref;
#endif
    return v;
}

#if RB_FAST_FIXNUM
static inline int fixnum_compare(unsigned fop, rb_value left, rb_value right) {
    /* Tagged Fixnums store 2*n + 1 in two's complement, preserving signed order. */
    int64_t a = (int64_t)left, b = (int64_t)right;
    switch (fop) {
    case RB_FOP_EQ: return a == b;
    case RB_FOP_LT: return a < b;
    case RB_FOP_LE: return a <= b;
    case RB_FOP_GT: return a > b;
    default:        return a >= b;
    }
}

static inline rb_value fixnum_arith(unsigned fop, rb_value left, rb_value right) {
    if (fop == RB_FOP_ADD) {
#if defined(__GNUC__) || defined(__clang__)
        int64_t z;
        if (__builtin_add_overflow((int64_t)left, (int64_t)(right ^ UINT64_C(1)), &z)) return RB_UNDEF;
        return (rb_value)z;
#else
        int64_t z = rb_fixnum_get(left) + rb_fixnum_get(right);
        return rb_fix_fits(z) ? rb_fixnum(z) : RB_UNDEF;
#endif
    }
    if (fop == RB_FOP_SUB) {
#if defined(__GNUC__) || defined(__clang__)
        int64_t z;
        if (__builtin_sub_overflow((int64_t)left, (int64_t)(right ^ UINT64_C(1)), &z)) return RB_UNDEF;
        return (rb_value)z;
#else
        int64_t z = rb_fixnum_get(left) - rb_fixnum_get(right);
        return rb_fix_fits(z) ? rb_fixnum(z) : RB_UNDEF;
#endif
    }
    if (fop == RB_FOP_MUL) {
#if defined(__GNUC__) || defined(__clang__)
        int64_t z;
        if (__builtin_mul_overflow((int64_t)(left ^ UINT64_C(1)), rb_fixnum_get(right), &z)) return RB_UNDEF;
        return (rb_value)z | UINT64_C(1);
#else
        int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right), z;
        bool negative = (x < 0) != (y < 0);
        uint64_t u = (uint64_t)(x < 0 ? -x : x), v = (uint64_t)(y < 0 ? -y : y);
        uint64_t limit = (uint64_t)RB_FIX_MAX + (unsigned)negative;
        uint64_t u_high = u >> 32, v_high = v >> 32;
        uint64_t low = (uint64_t)(uint32_t)u * (uint32_t)v, middle, magnitude;
        if (u_high && v_high) return RB_UNDEF;
        middle = u_high * (uint32_t)v + v_high * (uint32_t)u;
        if (low > limit || middle > ((limit - low) >> 32)) return RB_UNDEF;
        magnitude = low + (middle << 32);
        z = negative ? -(int64_t)magnitude : (int64_t)magnitude;
        return rb_fix_fits(z) ? rb_fixnum(z) : RB_UNDEF;
#endif
    }
    if (fop == RB_FOP_MOD || fop == RB_FOP_DIV) {
        int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right), z;
        if (!y) return RB_UNDEF;
        if (fop == RB_FOP_MOD) {
            if (((uint64_t)x | (uint64_t)y) <= UINT32_MAX)
                return rb_fixnum((uint32_t)x % (uint32_t)y);
            z = x % y;
            if (z && ((x < 0) != (y < 0))) z += y;
            return rb_fixnum(z);
        }
        if (((uint64_t)x | (uint64_t)y) <= UINT32_MAX)
            return rb_fixnum((uint32_t)x / (uint32_t)y);
        z = x / y; /* Fixnum operands exclude INT64_MIN. */
        if ((x < 0) != (y < 0) && x % y) --z;
        return rb_fix_fits(z) ? rb_fixnum(z) : RB_UNDEF;
    }
    if (fop == RB_FOP_AND) return left & right;
    if (fop == RB_FOP_OR) return left | right;
    return (left ^ right) | UINT64_C(1);
}

static inline rb_value fixnum_result(unsigned fop, rb_value left, rb_value right) {
    if (fop >= RB_FOP_EQ) return fixnum_compare(fop, left, right) ? RB_TRUE : RB_FALSE;
    return fixnum_arith(fop, left, right);
}

#if RB_THREADED_DISPATCH && RB_CALL_CACHE_SIZE && !defined(RB_MEASURE_LOOKUP)
static RB_NOINLINE uint32_t vm_quicken_fixnum(rb_state *s, const rb_frame *r, rb_code *code,
                                              const uint32_t *insnp, unsigned fop, rb_value right);
#endif
/* Resolution and visibility have already selected this immutable builtin body.
 * Only allocation/callback-free results can bypass the ordinary invocation.
 * Misses leave the evaluated request and every frame/transfer untouched. */
static int immediate_call(rb_state *s, rb_method *m, const rb_request *q, const rb_class *site_class) {
    rb_fiber *f=s->current; unsigned fop=rb_fixnum_op(m->builtin_id); rb_value result;
    if (m->code || !fop) return 0;
    if (!f->frame_count || q->destination>=f->value_count || q->argc!=1 ||
        q->args_base>=f->value_count || q->block!=RB_NIL || rb_keyword_count(q->keywords) ||
        !((q->receiver & f->values[q->args_base]) & UINT64_C(1)) ||
        s->next_identity==UINT64_MAX) goto fallback;
    result=fixnum_result(fop,q->receiver,f->values[q->args_base]);
    if (result==RB_UNDEF) goto fallback;
#if RB_THREADED_DISPATCH && RB_CALL_CACHE_SIZE && !defined(RB_MEASURE_LOOKUP)
    /* A displaced site may never hit the primary cache way. Once the code
     * is specializing, use this resolved call too. Read the divisor before
     * storing the result, since the destination can overlap the argument. */
    if (site_class==(rb_class *)rb_header_of(s->core[RB_CORE_INTEGER]) &&
        s->gc.phase!=RB_GC_SWEEP && !(q->call_flags & ~1u)) {
        const rb_frame *r=&f->frames[f->frame_count-1];
        rb_code *code=r->code;
        if ((r->flags & RB_F_BYTECODE) && rb_direct_local(r) &&
            (code->h.flags & RB_CODE_SEALED) && (code->flags & C_WORD_MASK)==C_COMPACT &&
            (code->quick_epoch==s->lookup_epoch || code->handler_count || (code->flags & (C_METHOD|C_BLOCK))) &&
            r->pc && !(r->pc & 3u) && r->pc<=code->word_count) {
            const uint32_t *ip=code->words+(r->pc>>2)-1;
            if ((*ip & 255u)==OP_SEND && (*ip>>24)<code->metadata_bytes/sizeof(rb_site)) {
                const rb_site *sp=&((const rb_site *)code->metadata)[*ip>>24];
                if (!(sp->flags & ~1u) && sp->args<=255u)
                    (void)vm_quicken_fixnum(s,r,code,ip,fop,f->values[q->args_base]);
            }
        }
    }
#else
    (void)site_class;
#endif
    ++s->next_identity; /* Even an unmaterialized invocation consumes its serial. */
    rb_call_store(s,f,q->destination,result); /* Fixnum or boolean. */
    RB_CACHE_EVENT(s,RB_FAST_HIT); return 1;
fallback:
    RB_CACHE_EVENT(s,RB_FAST_MISS); return 0;
}
#endif

static rb_status prepare_call(rb_state *s, int site, const rb_call_cache *resolved) {
    rb_fiber *f = s->current;
    rb_request q = f->request;
    rb_method *entry, *m;
    rb_ancestor *origin=NULL;
    rb_class *recv_klass=NULL;
    rb_status status;
    rb_frame *r;
    uint32_t i, count=q.argc, slots; int missing=0;
    if (resolved) {
        entry=resolved->entry; m=resolved->body; origin=resolved->origin; recv_klass=resolved->klass;
    } else if (q.call_flags & RB_CALL_AUTOLOAD) {
        if (!rb_type(q.receiver,RB_T_AUTOLOAD) || q.argc) return RB_BAD_HANDLE;
        entry=m=(rb_method *)rb_header_of(s->core[RB_CORE_AUTOLOAD_DRIVER]);
    } else if (q.call_flags & RB_CALL_HASH_STORE) {
        if (!rb_type(q.receiver, RB_T_HASH) || q.argc != 2)
            return rb_fail(s, RB_CORE_RUNTIME_ERROR, "invalid literal Hash insertion");
        entry = m = (rb_method *)rb_header_of(s->core[RB_CORE_HASH_STORE]);
    } else if (q.call_flags & RB_CALL_ENUM_RESUME) {
        if (!rb_type(q.receiver,RB_T_FIBER) || q.argc>1)
            return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid Enumerator resume");
        entry=m=(rb_method *)rb_header_of(s->core[RB_CORE_ENUM_RESUME]);
    } else if (q.call_flags & RB_CALL_HASH_PROBE) {
        if (!rb_type(q.receiver,RB_T_HASH) || q.argc!=1)
            return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid Hash probe");
        entry=m=(rb_method *)rb_header_of(s->core[RB_CORE_HASH_PROBE]);
    } else if (q.call_flags & (RB_CALL_TO_A|RB_CALL_TO_HASH|RB_CALL_TO_ARY)) {
        if (q.argc || q.selector!=RB_NIL) return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid splat conversion");
        entry=m=(rb_method *)rb_header_of(s->core[RB_CORE_CHECK_SPLAT]);
    } else if (q.call_flags & RB_CALL_HASH_MERGE) {
        if (!rb_type(q.receiver,RB_T_HASH) || q.argc!=1)
            return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid Hash merge");
        entry=m=(rb_method *)rb_header_of(s->core[RB_CORE_HASH_MERGE]);
    } else if (q.call_flags & RB_CALL_RANGE_SIZE) {
        if (!rb_type(q.receiver,RB_T_RANGE) || q.argc)
            return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid Range size probe");
        entry=m=(rb_method *)rb_header_of(s->core[RB_CORE_RANGE_SIZE]);
    } else {
        rb_class *klass=rb_lookup_class(s,q.receiver);
        recv_klass=klass;
        status=rb_class_prepare(s,klass); if (status!=RB_OK) return status;
        if ((q.call_flags & RB_CALL_SUPER) && !q.lookup_origin)
            return rb_fail(s,RB_CORE_NO_METHOD_ERROR,"super called outside of method");
        m=site ? rb_call_lookup_site(s,klass,&q,&entry,&origin,&f->frames[f->frame_count-1]) :
            rb_call_lookup(s,klass,&q,&entry,&origin);
    }
    if (m && !(q.call_flags & 4u)) {
        if ((q.call_flags & RB_CALL_PUBLIC) && entry->visibility) missing=1;
        if (entry->visibility==1 && !(q.call_flags & 1u)) missing=1;
        if (entry->visibility==2) {
            rb_class *caller=f->frame_count ? rb_lookup_class(s,f->frames[f->frame_count-1].self) : NULL;
            if (!rb_class_has(caller,entry->owner)) missing=1;
        }
    }
    /* A bound call reuses the original argument packet, including its block,
     * without re-resolving a possibly redefined selector or caching the target
     * against Method's class. The request roots the descriptor until push. */
    while (m && !missing && m->builtin_id==B_BOUND_CALL) {
        if (!rb_type(q.receiver,RB_T_DATA)) return rb_fail(s,RB_CORE_TYPE_ERROR,"invalid Method");
        rb_data *d=(rb_data *)rb_header_of(q.receiver);
        if (!rb_type(d->reference,RB_T_ARRAY)) return RB_BAD_HANDLE;
        rb_array *a=(rb_array *)rb_header_of(d->reference);
        if (a->length!=4 || !rb_type(a->items[1],RB_T_METHOD) || !rb_type(a->items[2],RB_T_ANCESTOR))
            return RB_BAD_HANDLE;
        q.receiver=a->items[0]; q.selector=a->items[3];
        entry=m=(rb_method *)rb_header_of(a->items[1]);
        origin=(rb_ancestor *)rb_header_of(a->items[2]);
        site=0; recv_klass=NULL;
    }
    if (!m || missing) {
        if (!m && selector_is(s,q.selector,"method_missing")) return rb_fail(s,RB_CORE_NO_METHOD_ERROR,"undefined method_missing");
        m=(rb_method *)rb_header_of(s->core[RB_CORE_MISSING_DRIVER]); origin=NULL; missing=1;
    }
#if RB_THREADED_DISPATCH && RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE && !defined(RB_MEASURE_LOOKUP)
    /* A protected call needs the caller check again at the next SEND. */
    if (missing || !site || !entry || entry->visibility==2) recv_klass=NULL;
#else
    (void)recv_klass;
#endif
    if (rb_is_sblock(q.block) &&
        (q.keywords != RB_UNDEF ||
         (m->code ? !(m->code->h.flags & RB_CODE_BLOCK_BORROW)
                  : !( (!q.argc && (
                        ((m->builtin_id == B_EACH || m->builtin_id == B_ARRAY_MAP) && rb_type(q.receiver, RB_T_ARRAY)) ||
                        (m->builtin_id == B_TIMES && (rb_is_fixnum(q.receiver) || rb_type(q.receiver, RB_T_BIGINT))) ||
                        (m->builtin_id == B_RANGE_EACH && rb_type(q.receiver, RB_T_RANGE)) ||
                        (m->builtin_id >= B_HASH_EACH && m->builtin_id <= B_HASH_EACH_VALUE && rb_type(q.receiver, RB_T_HASH)))) ||
                       (m->builtin_id == B_ENUM_FIND && q.argc <= 1 && rb_type(q.receiver, RB_T_ARRAY)))))) {
        rb_target bh = (q.call_flags & RB_CALL_LITERAL) ? (rb_target){0, 0} : f->frames[f->frame_count - 1].break_home;
        status = rb_materialize_sblock(s, f, q.block, bh, &q.block);
        if (status != RB_OK) return status;
        rb_root_store(s, &f->request.block, q.block);
    }
    /* A cold or displaced SEND still has a resolved, visibility-checked
     * target. Never bypass B_CALL for API entry or block forwarding. */
#if RB_CALL_CACHE_SIZE && RB_FAST_FIXNUM
    /* A cache miss must not add a builtin step before the first yield.
     * The request's argc excludes the block slot counted by the site. */
    if (site && !m->code && rb_is_sblock(q.block) && !q.argc &&
        q.keywords==RB_UNDEF && rb_core_iter_id(m->builtin_id) &&
        q.args_base<f->value_count && f->values[q.args_base]==q.block &&
        s->next_identity<UINT64_MAX && s->gc.phase!=RB_GC_SWEEP) {
        int fast=rb_fast_core_iter(s,f,&f->frames[f->frame_count-1],m,origin,
                                   q.receiver,q.args_base,1,q.call_flags,q.destination);
        if (fast<0) return RB_OOM;
        if (fast>0) return RB_OK;
    }
#endif
    if (site && (m->code || m->builtin_id==B_CALL) && q.keywords==RB_UNDEF &&
        !(q.call_flags&~(3u|RB_CALL_LITERAL))) {
        int pushed=rb_fast_push_method(s,m,origin,q.receiver,q.block,q.call_flags,q.args_base,q.argc,q.destination);
        if (pushed<0) return RB_OOM;
        if (pushed>0) {
#if RB_THREADED_DISPATCH && RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE && !defined(RB_MEASURE_LOOKUP)
            if (!missing && recv_klass && m->code && f->frame_count >= 2)
                rb_quicken_cold_send(s, &f->frames[f->frame_count - 2], recv_klass, m, origin, q.receiver);
#endif
            if ((q.call_flags & 2u) && rb_is_sblock(q.block)) f->values[q.args_base + q.argc] = RB_NIL;
            return RB_OK;
        }
    }
    if (f->frame_count && m->code && (m->code->simple_arity & RB_SIMPLE_KW_FLAG) && q.block==RB_NIL &&
        !(q.call_flags & ~(3u|4u|RB_CALL_PUBLIC|RB_CALL_LITERAL|RB_CALL_SUPER))) {
        int pushed=rb_fast_push_kw(s,f,m->code,NULL,m->code->cref,m,origin,q.receiver,
                                   q.call_flags,q.args_base,q.argc,q.keywords,q.destination,0,0);
        if (pushed<0) return RB_OOM;
        if (pushed>0) return RB_OK;
    }
#if RB_FAST_FIXNUM
    if (!resolved && immediate_call(s,m,&q,entry && !entry->visibility ? recv_klass : NULL)) return RB_OK;
    if (!m->code && f->frame_count && q.destination<f->value_count && q.block==RB_NIL &&
        !rb_keyword_count(q.keywords) && s->next_identity<UINT64_MAX &&
        (!q.argc || (q.args_base<f->value_count && q.argc<=f->value_count-q.args_base))) {
        rb_value result; uint32_t effects;
        int fast=rb_leaf_call(s,m->builtin_id,q.receiver,q.args_base,(rb_leaf_args){q.argc,0},&result,&effects);
        if (fast<0) return RB_OOM;
        if (fast>0) {
            ++s->next_identity;
            rb_call_store(s,f,q.destination,result);
#if RB_THREADED_DISPATCH && RB_CALL_CACHE_SIZE && !defined(RB_MEASURE_LOOKUP)
            if (site && !missing && recv_klass && !(q.call_flags & ~(3u|RB_CALL_LITERAL|RB_TEXT_CHAIN)))
                rb_quicken_cold_send(s, &f->frames[f->frame_count - 1], recv_klass, m, origin, q.receiver);
#endif
            return RB_OK;
        }
    }
#if RB_CALL_CACHE_SIZE
    if (site && !m->code && m->builtin_id==B_NEW && f->frame_count && q.block==RB_NIL &&
        !(q.call_flags & ~(1u|RB_CALL_LITERAL))) {
        int fast=rb_fast_construct(s,f,q.receiver,q.args_base,q.argc,q.keywords,q.destination);
        if (fast<0) return RB_OOM;
        if (fast>0) {
#if RB_THREADED_DISPATCH && !defined(RB_MEASURE_LOOKUP)
            if (fast==1 && q.keywords==RB_UNDEF && recv_klass && f->frame_count >= 2)
                rb_quicken_cold_send(s, &f->frames[f->frame_count - 2], recv_klass, m, origin, q.receiver);
#endif
            return RB_OK;
        }
    }
#endif
#endif
    if (m->code) {
        status = rb_push_code_keywords(s,m->code,q.receiver,q.argc,q.args_base,q.destination,q.keywords);
        if (status != RB_OK) return status;
        r = &f->frames[f->frame_count-1];
    } else {
        unsigned id=m->builtin_id;
        int transport=id==B_CALL || id==B_NEW || id==B_EXCEPTION_BUILD || id==B_FIBER_RESUME || id==B_TO_ENUM ||
            id==B_SEND || id==B_PUBLIC_SEND || id==B_MISSING_DRIVER || id==B_PROC_PARAMETERS ||
            (id>=B_NATIVE && (s->natives[id-B_NATIVE].native_flags & RB_NATIVE_KW));
        if (!transport && rb_keyword_count(q.keywords)) { if (count==UINT32_MAX) return RB_LIMIT; ++count; }
        slots=count+8;
        if (slots < q.argc || slots > UINT32_MAX - f->value_count || s->next_identity == UINT64_MAX ||
            f->frame_count==UINT32_MAX || f->cont_count==UINT32_MAX)
            return RB_LIMIT;
        status = rb_stack_reserve(s, f->value_count + slots, f->frame_count + 1, f->cont_count + 1);
        if (status != RB_OK) return status;
        r = &f->frames[f->frame_count]; memset(r, 0, sizeof(*r));
        r->invocation = ++s->next_identity; r->previous = f->frame_count ? f->frame_count-1 : RB_NO_INDEX;
        r->base = f->value_count; r->nslot = slots; r->flags = RB_F_BUILTIN;
        r->handler = RB_NO_INDEX; r->destination = q.destination; r->unwind_base = f->cont_count;
        r->continuation = f->cont_count;
        r->self = r->block = RB_NIL; r->keywords = RB_UNDEF; r->argc=count;
        for (i = 0; i < slots; ++i) f->values[f->value_count+i] = RB_NIL;
        memset(&f->continuations[f->cont_count], 0, sizeof(rb_cont));
        f->continuations[f->cont_count].pending.value = RB_NIL;
        ++f->cont_count; ++f->frame_count; f->value_count += slots;
        RB_PROFILE(RB_PROF_BUILTIN,id);
        for (i=0;i<count;++i) rb_root_store(s,&f->values[r->base+i],i==q.argc ? q.keywords : f->values[q.args_base+i]);
        if (missing) rb_root_store(s,&f->values[r->base+count+2],q.selector);
    }
    r->arg_base = r->base; r->call_flags = q.call_flags;
    rb_gc_link(s, &f->h, &m->h); r->method = m;
    rb_gc_link(s,&f->h,(rb_header *)origin); r->lookup_origin=origin;
    if (!(r->flags & RB_F_LAZY_ENV) && r->env) {
        rb_gc_link(s,&r->env->h,&m->h); r->env->method=m;
        rb_gc_link(s,&r->env->h,(rb_header *)origin); r->env->lookup_origin=origin;
    }
    rb_gc_store(s, &f->h, &r->self, q.receiver);
    rb_gc_store(s, &f->h, &r->block, q.block);
    rb_block_parameter(s,f->frame_count-1,q.block);
    rb_gc_store(s, &f->h, &r->keywords, q.keywords);
    if (rb_is_sblock(q.block)) {
        if (q.call_flags & RB_CALL_LITERAL) {
            r->break_home.fiber = f->identity; r->break_home.invocation = r->invocation;
        } else {
            r->break_home = f->frames[r->previous].break_home;
        }
        if (q.call_flags & 2u) f->values[q.args_base + q.argc] = RB_NIL;
    } else if (rb_type(q.block, RB_T_PROC)) {
        rb_proc *p = (rb_proc *)rb_header_of(q.block);
        /* Only a newly attached literal gets a home. Forwarding, including
         * Class#new -> initialize, retains the original call's weak identity. */
        if ((p->code->flags & C_BLOCK) && !p->break_home.invocation) {
            p->break_home.fiber = f->identity; p->break_home.invocation = r->invocation;
        }
    }
    return RB_OK;
}

static rb_status start_call(rb_state *s, int site, const rb_call_cache *resolved) {
    rb_status status=prepare_call(s,site,resolved);
    /* A published packet owns its roots through lookup and setup. No
     * success or failure path may carry them into the next dispatch. */
    rb_request_clear(s);
    return status;
}

static rb_step construct(rb_state *s, rb_index frame, rb_value self) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    uint32_t base = r->base, argc = r->argc;
    rb_header *o;
    rb_class *at, *klass;
    unsigned i;
    rb_value initialize;
    if (!rb_type(self, RB_T_CLASS)) {
        return vm_error(s,RB_CORE_TYPE_ERROR, "constructor receiver must be a class");
    }
    klass=(rb_class *)rb_header_of(self);
    if (klass->flags & RB_PLAIN_INSTANCES) goto plain;
    for (at=klass; at && rb_heap_value(at)!=s->core[RB_CORE_RANGE] && rb_heap_value(at)!=s->core[RB_CORE_HASH]; at=at->superclass) {}
    if (at && rb_heap_value(at)==s->core[RB_CORE_RANGE]) {
        rb_range *range=(rb_range *)rb_object_new(s,RB_T_RANGE,sizeof(*range),RB_CORE_RANGE);
        if (!range) return failed(s,RB_OOM);
        range->first=range->last=RB_NIL; o=&range->h;
    } else if (at) {
        rb_value hash = rb_hash_new(s);
        if (hash == RB_UNDEF) return failed(s, RB_OOM);
        o = rb_header_of(hash);
    } else if (exception_class(s,klass)) {
        rb_exception *e = (rb_exception *)rb_object_new(s, RB_T_EXCEPTION, sizeof(*e), RB_CORE_COUNT);
        if (!e) return failed(s, RB_OOM);
        e->message = e->backtrace = e->cause = e->result = RB_NIL; o = &e->h;
    } else {
        for (at=klass; at; at=at->superclass) {
            for (i=0; i<RB_CORE_TOP_SELF; ++i)
                if (i!=RB_CORE_OBJECT && i!=RB_CORE_BASIC_OBJECT && rb_heap_value(at)==s->core[i]) {
                    return vm_error(s,RB_CORE_TYPE_ERROR,"constructor not available in this slice");
                }
        }
        klass->flags|=RB_PLAIN_INSTANCES;
plain:
        o = rb_object_new(s, RB_T_OBJECT, sizeof(*o), RB_CORE_COUNT);
        if (!o) return raised(s);
    }
    rb_gc_link(s,o,&klass->h); o->klass=klass;
    rb_root_store(s, &f->values[base+argc], rb_heap_value(o));
    initialize = rb_is_symbol(s->core[RB_CORE_INITIALIZE_SELECTOR]) ?
        s->core[RB_CORE_INITIALIZE_SELECTOR] : rb_intern(s, "initialize", 10);
    if (initialize == RB_UNDEF) return failed(s, RB_OOM);
    rb_root_store(s, &f->request.receiver, rb_heap_value(o));
    rb_root_store(s, &f->request.selector, initialize);
    rb_root_store(s, &f->request.block, r->block);
    rb_root_store(s, &f->request.keywords, r->keywords);
    f->request.args_base = base; f->request.argc = argc;
    f->request.destination = base+argc+1; f->request.call_flags = 4;
    f->continuations[r->continuation].stage = 1; return RB_STEP_CALL;
}

rb_step rb_builtin_step(rb_state *s, rb_index frame) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    rb_cont *c = &f->continuations[r->continuation];
    uint32_t base = r->base, argc = r->argc;
    rb_value self = r->self, result;
    rb_status status;
    unsigned id = r->method->builtin_id;
    if ((id >= B_CORE_FIRST && id < B_CORE_LAST) || id==B_ADD || id==B_SUB) return rb_core_step(s, frame, id);
    if (id >= B_FIBER_NEW && id <= B_FIBER_ALIVE) return rb_fiber_builtin(s, frame, id);
    if (id>=B_INCLUDE && id<=B_MODULE_NAME) return rb_object_step(s,frame,id);
    if (id>=B_LAMBDA && id<=B_PROC_TO_PROC) return rb_proc_step(s,frame,id);
    if (id>=B_ALIAS_METHOD && id<=B_MISSING_DRIVER) return rb_dispatch_step(s,frame,id);
    if (id>=B_REQUIRE && id<=B_AUTOLOAD_DRIVER) return rb_load_step(s,frame,id);
    if (id >= B_NATIVE) {
        rb_handle_scope roots;
        rb_handle receiver, args[128], output = {0};
        rb_native_entry native = s->natives[id-B_NATIVE];
        uint32_t i;
        if (argc > 128) goto arity;
        if (s->api_depth >= 32) {
            return vm_error(s,RB_CORE_RUNTIME_ERROR,"native reentry limit exceeded");
        }
        status=rb_scope_open(s,&roots);
        if (status!=RB_OK) return failed(s, status);
        status=rb_handle_push(&roots,self,&receiver);
        for (i=0; status==RB_OK && i<argc; ++i)
            status=rb_handle_push(&roots,f->values[base+i],&args[i]);
        if (status==RB_OK) {
            ++s->api_depth;
            status=native.function(&roots,receiver,argc,args,&output,native.context);
            --s->api_depth;
        }
        result=RB_NIL;
        if (status==RB_OK && f->transfer.kind==RB_X_NONE) status=rb_handle_get(&roots,output,&result);
        /* Foreign reentry may relocate every vector. Only f/base survive. */
        rb_root_store(s,&f->values[base+argc],result);
        s->root_count=roots.base; s->scope_token=roots.previous_token; s->scope_depth=roots.depth-1;
        /* A foreign return code cannot discard a pending nonlocal transfer. */
        if (f->transfer.kind!=RB_X_NONE) return RB_STEP_TRANSFER;
        if (status!=RB_OK) {
            if (status==RB_OOM) rb_root_store(s,&s->pending_error,s->core[RB_CORE_OOM]);
            else if (status==RB_LIMIT) rb_fail(s,RB_CORE_RANGE_ERROR,"native callback resource limit exceeded");
            else if (status!=RB_EXCEPTION || s->pending_error==RB_NIL)
                rb_fail(s,RB_CORE_RUNTIME_ERROR,"native callback failed");
            return raised(s);
        }
        return returned(s,f->values[base+argc]);
    }
    if (id == B_NEG) {
        if (argc) goto arity;
        result=rb_integer_add(s,rb_fixnum(0),self,1);
        return result==RB_UNDEF ? raised(s) : returned(s,result);
    }
    if (id == B_INITIALIZE) { if (argc) goto arity; return returned(s,RB_NIL); }
    if (id == B_MODULE_MATCH) {
        if (argc != 1) goto arity;
        return returned(s,rb_class_has(rb_lookup_class(s,f->values[base]),(rb_class *)rb_header_of(self)) ? RB_TRUE : RB_FALSE);
    }
    if (id >= B_EXCEPTION_INIT && id <= B_EXCEPTION_TEXT) {
        rb_exception *e = (rb_exception *)rb_header_of(self);
        if (id == B_EXCEPTION_INIT) {
            if (argc > 1) goto arity;
            rb_gc_store(s, &e->h, &e->message, argc ? f->values[base] : RB_NIL);
            return returned(s, self);
        }
        if (id == B_EXCEPTION_COPY) {
            rb_exception *copy;
            if (argc > 1) goto arity;
            if (!argc || f->values[base] == self) return returned(s, self);
            copy = (rb_exception *)rb_object_new(s, RB_T_EXCEPTION, sizeof(*copy), RB_CORE_COUNT);
            if (!copy) return failed(s, RB_OOM);
            rb_gc_link(s, &copy->h, &e->h.klass->h); copy->h.klass = e->h.klass;
            status=rb_ivars_copy(s,&copy->h,e->h.ivars);
            if (status!=RB_OK) return failed(s,status);
            rb_gc_store(s, &copy->h, &copy->message, f->values[base]);
            rb_gc_store(s, &copy->h, &copy->cause, e->cause);
            rb_gc_store(s, &copy->h, &copy->backtrace, e->backtrace);
            rb_gc_store(s, &copy->h, &copy->result, e->result);
            return returned(s, rb_heap_value(copy));
        }
        if (argc) goto arity;
        if (id == B_EXCEPTION_CAUSE) return returned(s, e->cause);
        if (id == B_EXCEPTION_TRACE) return returned(s,e->backtrace);
        if (c->stage) return returned(s, f->values[base]);
        if (id == B_EXCEPTION_MESSAGE) return builtin_call(s, frame, self, "to_s", base, 0, base);
        if (e->message == RB_NIL) return returned(s, e->h.klass->name);
        if (rb_type(e->message, RB_T_STRING)) return returned(s, e->message);
        return builtin_call(s, frame, e->message, "to_s", base, 0, base);
    }
    if (id == B_METHOD_ADDED) { if (argc != 1) goto arity; return returned(s,RB_NIL); }
    if (id==B_LOGICAL_NOT) {
        if (argc) goto arity;
        return returned(s,rb_truthy(self) ? RB_FALSE : RB_TRUE);
    }
    if (id == B_PUBLIC || id == B_PRIVATE || id == B_PROTECTED || id==B_MODULE_FUNCTION) {
        unsigned visibility = id==B_MODULE_FUNCTION ? 3u : id == B_PUBLIC ? 0u : (id == B_PRIVATE ? 1u : 2u);
        rb_class *owner;
        uint32_t i;
        if (!rb_type(self, RB_T_CLASS) && !rb_type(self, RB_T_MODULE)) {
            return vm_error(s,RB_CORE_TYPE_ERROR, "visibility receiver must be a class or module");
        }
        owner = (rb_class *)rb_header_of(self);
        if (!argc) {
            rb_cref *cref;
            uint32_t caller = r->previous;
            while (caller != RB_NO_INDEX && (f->frames[caller].flags & RB_F_BUILTIN))
                caller = f->frames[caller].previous;
            if (caller == RB_NO_INDEX) {
                return vm_error(s,RB_CORE_RUNTIME_ERROR, "visibility declaration requires a Ruby caller");
            }
            /* Copy the lexical head: retained methods/Bindings keep their context. */
            cref = visibility_cref(s, f->frames[caller].cref, visibility);
            if (!cref) return raised(s);
            rb_gc_link(s, &f->h, &cref->h);
            f->frames[caller].cref = cref;
            f->frames[caller].flags &= ~RB_F_FAST_RETURN;
            return returned(s, RB_NIL);
        }
        for (i = 0; i < argc; ++i) {
            rb_value name = f->values[base+i];
            if (rb_type(name, RB_T_STRING)) {
                rb_string *text = (rb_string *)rb_header_of(name);
                name = rb_intern(s, (const char *)text->bytes, text->length);
                if (name == RB_UNDEF) return raised(s);
            } else if (!rb_is_symbol(name)) {
                return vm_error(s,RB_CORE_TYPE_ERROR, "method name must be Symbol or String");
            }
            rb_root_store(s, &f->values[base+argc], name);
            if (id==B_MODULE_FUNCTION) {
                rb_class *singleton;
                rb_ancestor *at=owner->lookup_head;
                rb_method *body=rb_method_body(rb_lookup_chain(&at,name),&at);
                if (!body) return vm_error(s,RB_CORE_NAME_ERROR,"undefined module function");
                status=rb_singleton_class(s,self,&singleton);
                if (status==RB_OK) status=install_method(s,singleton,name,body->code,body->builtin_id,0,0,body,NULL);
                if (status!=RB_OK) return failed(s,status);
            }
            status = named_visibility(s, owner, name, visibility==3 ? 1 : visibility);
            if (status != RB_OK) return failed(s, status);
        }
        if (argc == 1) return returned(s, f->values[base]);
        {
            rb_array *names = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*names), RB_CORE_ARRAY);
            if (!names) return raised(s);
            rb_root_store(s, &f->values[base+argc], rb_heap_value(names));
            names->items = rb_mem(s, NULL, 0, (size_t)argc * sizeof(*names->items));
            if (!names->items) return raised(s);
            names->length = names->capacity = argc;
            for (i = 0; i < argc; ++i) rb_gc_store(s, &names->h, &names->items[i], f->values[base+i]);
            return returned(s, f->values[base+argc]);
        }
    }
    if (id == B_BINDING) {
        if (argc || r->previous == RB_NO_INDEX) goto arity;
        status = rb_bind_value(s, r->previous, &result);
        if (status != RB_OK) return failed(s, status);
        return returned(s, result);
    }
    if (id == B_CALL) {
        rb_value block=r->block;
        if (!rb_type(self, RB_T_PROC)) {
            return vm_error(s,RB_CORE_TYPE_ERROR, "Proc required");
        }
        if (c->stage) return returned(s, f->values[base+argc]);
        c->stage = 1;
        status = rb_push_proc_keywords(s,(rb_proc *)rb_header_of(self),argc,base,base+argc,r->keywords);
        if (status != RB_OK) return failed(s, status);
        rb_block_parameter(s,f->frame_count-1,block);
        return RB_STEP_DISPATCH;
    }
    if (id == B_EVAL) {
        rb_binding *b;
        rb_code *code;
        int bound=rb_type(self,RB_T_BINDING); uint32_t file_at=bound ? 1u : 2u,slot=base+argc;
        rb_value file=RB_NIL; int64_t line=1;
        if (!argc || argc>file_at+2) goto arity;
        if (c->stage) return returned(s, f->values[slot+1]);
        if (argc>file_at) {file=f->values[base+file_at];if (!rb_type(file,RB_T_STRING)) return vm_error(s,RB_CORE_TYPE_ERROR,"filename must be String");}
        if (argc>file_at+1) {rb_value n=f->values[base+file_at+1];if (!rb_is_fixnum(n)) return vm_error(s,RB_CORE_TYPE_ERROR,"line must be Integer");line=rb_fixnum_get(n);}
        if (bound) b = (rb_binding *)rb_header_of(self);
        else if (argc>=2 && f->values[base+1]!=RB_NIL) {
            if (!rb_type(f->values[base+1],RB_T_BINDING)) return vm_error(s,RB_CORE_TYPE_ERROR,"Binding required");
            b=(rb_binding *)rb_header_of(f->values[base+1]);
        }
        else {
            if (r->previous == RB_NO_INDEX) return failed(s, RB_LIMIT);
            status = rb_bind_value(s, r->previous, &result);
            if (status != RB_OK) return failed(s, status);
            b = (rb_binding *)rb_header_of(result);
        }
        rb_root_store(s, &f->values[slot], rb_heap_value(b));
        c->stage = 1;
        status = rb_compile_named(s,f->values[base],b,file,line,&code);
        if (status != RB_OK) return failed(s, status);
        status = rb_push_code(s, code, b->env, b, b->self, b->return_home, 0, 0, slot+1);
        if (status != RB_OK) return failed(s, status);
        return RB_STEP_DISPATCH;
    }
    if (id == B_EACH) {
        rb_array *a = (rb_array *)rb_header_of(self);
        if (argc) goto arity;
        if (!rb_type(r->block, RB_T_PROC) && !rb_is_sblock(r->block)) {
            rb_value name=rb_intern(s,"each",4);
            if (name==RB_UNDEF) return failed(s,RB_OOM);
            result=rb_enumerator_new(s,self,name,RB_NIL,RB_NIL,RB_ENUM_ARRAY_SIZE);
            return result==RB_UNDEF ? failed(s,RB_OOM) : returned(s,result);
        }
        if (c->stage) { ++c->cursor; c->stage = 0; }
        if (c->cursor >= a->length) return returned(s, self);
        rb_root_store(s, &f->values[base], a->items[c->cursor]);
        c->stage = 1;
        return rb_push_iter_block(s, frame, base, 1, base+1);
    }
    /* Exception.exception is a constructor entry, not a send to replaceable new. */
    if (id == B_NEW || id == B_EXCEPTION_BUILD) {
        if (c->stage) return returned(s,f->values[base+argc]);
        return construct(s, frame, self);
    }
    if (id == B_GC) { rb_collect(s); return returned(s, RB_NIL); }
    if (id == B_RAISE) {
        rb_exception *e;
        rb_value value;
        if (argc > 2) goto arity;
        if (c->stage) value = f->values[base+argc];
        else if (!argc && f->handled_exception != RB_NIL) value = f->handled_exception;
        else if (argc == 1 && rb_type(f->values[base], RB_T_STRING))
            return construct(s, frame, s->core[RB_CORE_RUNTIME_ERROR]);
        else if (!argc) {
            e = (rb_exception *)rb_object_new(s, RB_T_EXCEPTION, sizeof(*e), RB_CORE_RUNTIME_ERROR);
            if (!e) return raised(s);
            e->message = e->backtrace = e->cause = e->result = RB_NIL;
            value = rb_heap_value(e);
        } else {
            value = f->values[base];
            {
                rb_value selector = rb_intern(s, "exception", 9);
                if (selector == RB_UNDEF) return failed(s, RB_OOM);
                if (!rb_lookup(rb_lookup_class(s,value),selector)) {
                    return vm_error(s,RB_CORE_TYPE_ERROR, "exception class/object expected");
                }
            }
            return builtin_call(s, frame, value, "exception", base+1, argc-1, base+argc);
        }
        if (!rb_type(value, RB_T_EXCEPTION)) {
            return vm_error(s,RB_CORE_TYPE_ERROR, "exception object expected");
        }
        e = (rb_exception *)rb_header_of(value);
        if (e->cause == RB_NIL && f->handled_exception != RB_NIL && value != s->core[RB_CORE_OOM]) {
            rb_value at = f->handled_exception;
            while (rb_type(at, RB_T_EXCEPTION) && at != value) at = ((rb_exception *)rb_header_of(at))->cause;
            if (at != value) rb_gc_store(s, &e->h, &e->cause, f->handled_exception);
        }
        rb_root_store(s, &s->pending_error, value); return raised(s);
    }
    return vm_error(s,RB_CORE_RUNTIME_ERROR, "unknown builtin");
arity:
    return vm_error(s,RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
}

static rb_step enter_class(rb_state *s, uint32_t destination, rb_class_site site) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[f->frame_count-1];
    rb_code *code = r->code, *body;
    rb_class *object = (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
    rb_class *scope = r->cref ? r->cref->scope : object, *klass, *superclass = object;
    rb_cref *outer = r->cref, *cref;
    rb_value name, found;
    rb_status status;
    rb_target home = {0, 0};
    uint32_t slot = r->base + destination;
    int module=(site.flags & RB_CLASS_MODULE)!=0, singleton=(site.flags & RB_CLASS_SINGLETON)!=0;
    if (destination >= r->nslot || (!singleton && site.name >= code->constant_count) ||
        site.body >= code->constant_count || !rb_type(code->constants[site.body], RB_T_CODE) ||
        (!singleton && !rb_is_symbol(code->constants[site.name])) ||
        (site.flags & ~(RB_META_CLASS | 7u)) || !(site.flags & RB_META_CLASS) ||
        (module && (singleton || (site.flags & RB_CLASS_SUPER))) || (singleton && (site.flags & RB_CLASS_SUPER))) {
        return vm_error(s,RB_CORE_RUNTIME_ERROR, "invalid class metadata");
    }
    name = singleton ? RB_NIL : code->constants[site.name]; body = (rb_code *)rb_header_of(code->constants[site.body]);
    if (singleton) {
        if (site.superclass>=r->nslot) return vm_error(s,RB_CORE_RUNTIME_ERROR,"invalid singleton receiver");
        status=rb_singleton_class(s,f->values[r->base+site.superclass],&klass);
        if (status!=RB_OK) return failed(s,status);
        rb_root_store(s,&f->values[slot],rb_heap_value(klass)); goto body_scope;
    }
    if (site.flags & 1u) {
        rb_value value;
        if (site.superclass >= r->nslot) {
            return vm_error(s,RB_CORE_RUNTIME_ERROR, "invalid superclass register");
        }
        /* The compiler has already evaluated this expression exactly once. */
        value = f->values[r->base+site.superclass];
        if (!rb_type(value, RB_T_CLASS)) {
            return vm_error(s,RB_CORE_TYPE_ERROR, "superclass must be a Class");
        }
        superclass = (rb_class *)rb_header_of(value);
        if (value == s->core[RB_CORE_CLASS] || superclass->attached != RB_NIL) {
            return vm_error(s,RB_CORE_TYPE_ERROR, "invalid superclass");
        }
    }
    found = rb_table_get(scope->constants, name);
    if (found == RB_UNDEF || rb_type(found,RB_T_AUTOLOAD)) {
        status=rb_namespace_new(s,scope,name,module ? NULL : superclass,&klass);
        if (status!=RB_OK) return failed(s,status);
        rb_root_store(s,&f->values[slot],rb_heap_value(klass));
    } else if (!rb_type(found, module ? RB_T_MODULE : RB_T_CLASS)) {
        return vm_error(s,RB_CORE_TYPE_ERROR, module ? "constant is not a module" : "constant is not a class");
    } else {
        klass = (rb_class *)rb_header_of(found);
        if ((site.flags & 1u) && klass->superclass != superclass) {
            return vm_error(s,RB_CORE_TYPE_ERROR, "superclass mismatch for class");
        }
        rb_root_store(s, &f->values[slot], found);
    }
body_scope:
    cref = rb_new_cref(s, klass, outer, 0);
    if (!cref) return raised(s);
    rb_root_store(s, &f->values[slot], rb_heap_value(cref));
    status = rb_push_code(s, body, NULL, NULL, rb_heap_value(klass), home, 0, 0, slot);
    if (status != RB_OK) return failed(s, status);
    rb_gc_link(s, &f->h, &cref->h); f->frames[f->frame_count-1].cref = cref;
    f->values[slot] = RB_NIL;
    return RB_STEP_DISPATCH;
}

rb_status rb_start_call(rb_state *s) {
    return start_call(s,0,NULL);
}

static RB_NOINLINE rb_step vm_send_slow(rb_state *s, rb_fiber *f, rb_frame *r, rb_code *code,
                                        uint32_t a, rb_site site, rb_value receiver, uint32_t args,
                                        const rb_call_cache *resolved, int single) {
    uint32_t base = r->base;
    uint32_t extra = ((site.flags & 2u) != 0) + ((site.flags & RB_ARGS_KEYWORDS) != 0);
    uint32_t count = site.argc - extra;
    rb_value block, keywords, value;
    rb_status status;
    if (site.flags & RB_TEXT_CHAIN) {
        /* This covers single stepping, sweep, cold sites and overrides. */
        if ((site.flags & RB_TEXT_CONSUME) && rb_type(receiver, RB_T_STRING))
            ((rb_string *)rb_header_of(receiver))->flags &= ~RB_STR_TEMPORARY;
        site.flags &= ~RB_TEXT_CHAIN;
    }
    if (site.flags & RB_ARGS_TEXT) {
        /* A miss, a Ruby override or a single step must see a fresh
         * mutable String. The other operands are already evaluated. */
        if (site.flags != RB_ARGS_TEXT || !count || count > 2 || !rb_type(f->values[args], RB_T_STRING))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid literal argument");
        value = rb_string_copy(s, (const rb_string *)rb_header_of(f->values[args]));
        if (value == RB_UNDEF) return failed(s, RB_OOM);
        rb_register_store(s, f, args, value);
        site.flags = 0;
    }
    block = site.flags & 2u ? f->values[args + site.argc - 1] : RB_NIL;
    if (rb_is_sblock(block) && (single || (site.flags & (RB_ARGS_PACKED | RB_ARGS_KEYWORDS)))) {
        rb_target bh = (site.flags & RB_CALL_LITERAL) ? (rb_target){0, 0} : r->break_home;
        status = rb_materialize_sblock(s, f, block, bh, &block);
        if (status != RB_OK) return failed(s, status);
        r = &f->frames[f->frame_count - 1];
        rb_register_store(s, f, args + site.argc - 1, block);
    }
    keywords = site.flags & RB_ARGS_KEYWORDS ? f->values[args + count] : RB_UNDEF;
    if (site.flags & RB_ARGS_PACKED) {
        status = rb_argument_window(s, f->frame_count - 1, f->values[args], &args, &count);
        if (status != RB_OK) return failed(s, status);
    }
    rb_root_store(s, &f->request.receiver, receiver);
    rb_root_store(s, &f->request.selector, code->constants[site.selector]);
    rb_root_store(s, &f->request.block, block);
    rb_root_store(s, &f->request.keywords, keywords);
    f->request.argc = count;
    f->request.args_base = args; f->request.destination = base + a;
    f->request.call_flags = site.flags & ~(RB_ARGS_PACKED | RB_ARGS_KEYWORDS);
    if (resolved) {
        /* A numeric miss still resolved a public builtin. Request stores
         * do not poll or run Ruby, so this weak slot is still valid. */
        status = start_call(s, 1, resolved);
        return status == RB_OK ? RB_STEP_DISPATCH : failed(s, status);
    }
    return single ? RB_STEP_CALL : RB_STEP_SEND;
}

static RB_NOINLINE rb_step vm_yield_slow(rb_state *s, rb_fiber *f, rb_frame *r, rb_site site,
                                         uint32_t a, uint32_t args) {
    uint32_t extra = (site.flags & RB_ARGS_KEYWORDS) != 0;
    uint32_t count = site.argc - extra;
    rb_value keywords = extra ? f->values[args + count] : RB_UNDEF;
    rb_status status;
    if (rb_is_sblock(r->block)) {
        rb_value real_proc;
        status = rb_materialize_sblock(s, f, r->block, r->break_home, &real_proc);
        if (status != RB_OK) return failed(s, status);
        r = &f->frames[f->frame_count - 1];
        rb_gc_store(s, &f->h, &r->block, real_proc);
    }
    if (site.flags & RB_ARGS_PACKED) {
        status = rb_argument_window(s, f->frame_count - 1, f->values[args], &args, &count);
        if (status != RB_OK) return failed(s, status);
    }
    status = rb_push_proc_keywords(s, (rb_proc *)rb_header_of(r->block), count, args, r->base + a, keywords);
    if (status != RB_OK) return failed(s, status);
    return RB_STEP_DISPATCH;
}

static RB_NOINLINE rb_step vm_cold_op(rb_state *s, rb_fiber *f, rb_frame *r, rb_code *code,
                                      uint32_t op, uint32_t a, uint32_t b, uint32_t c, int *stay) {
    uint32_t base = r->base;
    rb_value value = RB_NIL;
    rb_status status;
    *stay = 0;
    switch (op) {
    case OP_LOOP_ENTER: case OP_LOOP_LEAVE: case OP_LOOP_CONTROL: {
        rb_step step = loop_step(s, op, a, b, c);
        if (step != RB_STEP_DISPATCH) return step;
        *stay = 1; return RB_STEP_DISPATCH;
    }
    case OP_OUTER_REDO: return outer_redo(s, a | b | c);
    case OP_CASE_NEXT: {
        rb_array *list; int64_t i;
        if (a >= r->nslot || r->nslot - a < 3 || b >= r->nslot || c ||
            !rb_is_fixnum(f->values[base + a]) || !rb_type(f->values[base + b], RB_T_ARRAY))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid when list");
        list = (rb_array *)rb_header_of(f->values[base + b]); i = rb_fixnum_get(f->values[base + a]);
        if (i < 0 || i >= list->length) { f->values[base + a + 2] = RB_FALSE; *stay = 1; return RB_STEP_DISPATCH; }
        rb_register_store(s, f, base + a + 1, list->items[i]); f->values[base + a + 2] = RB_TRUE;
        value = rb_fixnum(i + 1); break;
    }
    case OP_PROBE: {
        rb_value receiver, selector; rb_class *klass; rb_method *m; rb_ancestor *origin;
        if (a >= r->nslot || r->nslot - a < 2 || b >= r->nslot)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid defined? operands");
        receiver = f->values[base + b]; selector = f->values[base + a]; value = RB_FALSE;
        if (c == RB_PROBE_YIELD) { if (rb_type(r->block, RB_T_PROC) || rb_is_sblock(r->block)) value = RB_TRUE; break; }
        if (c == RB_PROBE_SUPER) {
            rb_env *e;
            status = rb_method_environment(s, f->frame_count - 1, &e); if (status != RB_OK) return failed(s, status);
            if (e && e->lookup_origin && e->method) {
                origin = rb_ancestor_next(e->lookup_origin); m = rb_lookup_chain(&origin, e->method->selector);
                if (rb_method_body(m, &origin)) value = RB_TRUE;
            }
            goto store_and_poll;
        }
        if (!rb_is_symbol(selector)) return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid defined? selector");
        if (c == RB_PROBE_CONST) { if (rb_lookup_constant(s, r->cref, selector) != RB_UNDEF) value = RB_TRUE; break; }
        if (c == RB_PROBE_AT) {
            if (rb_type(receiver, RB_T_MODULE) || rb_type(receiver, RB_T_CLASS))
                for (origin = ((rb_class *)rb_header_of(receiver))->lookup_head; origin; origin = rb_ancestor_next(origin))
                    if (rb_table_get(origin->module->constants, selector) != RB_UNDEF) { value = RB_TRUE; break; }
            break;
        }
        klass = rb_lookup_class(s, receiver); status = rb_class_prepare(s, klass); if (status != RB_OK) return failed(s, status);
        origin = klass->lookup_head; m = rb_lookup_chain(&origin, selector);
        if (rb_method_body(m, &origin)) {
            if (!m->visibility || (c == RB_PROBE_IMPLICIT && m->visibility == 1) ||
                (m->visibility == 2 && rb_class_has(rb_lookup_class(s, r->self), m->owner))) value = RB_TRUE;
        } else {
            rb_value hook = rb_intern(s, "respond_to_missing?", 19); if (hook == RB_UNDEF) return failed(s, RB_OOM);
            m = rb_lookup(klass, hook); if (m && m->builtin_id != B_RESPOND_MISSING) {
                f->values[base + a + 1] = c == RB_PROBE_IMPLICIT ? RB_TRUE : RB_FALSE;
                return rb_private_request(s, receiver, hook, base + a, 2, base + a);
            }
        }
        goto store_and_poll;
    }
    case OP_UNIT: {
        rb_target home = {0, 0};
        if (a >= r->nslot || b >= code->constant_count || c || !rb_type(code->constants[b], RB_T_CODE))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid prelude unit");
        status = rb_push_code(s, (rb_code *)rb_header_of(code->constants[b]), NULL, NULL, r->self, home, 0, 0, base + a);
        return status == RB_OK ? RB_STEP_DISPATCH : failed(s, status);
    }
    case OP_RANGE_COMPARE: {
        rb_value left, right, cmp;
        if (a >= r->nslot || b >= r->nslot || r->nslot - b < 2 || c)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid range comparison");
        left = f->values[base + b]; right = f->values[base + b + 1];
        if (left == RB_NIL || right == RB_NIL || (rb_is_fixnum(left) && rb_is_fixnum(right))) { value = RB_TRUE; break; }
        cmp = rb_intern(s, "<=>", 3); if (cmp == RB_UNDEF) return failed(s, RB_OOM);
        return rb_private_request(s, left, cmp, base + b + 1, 1, base + a);
    }
    case OP_RANGE: {
        rb_range *range;
        if (a >= r->nslot || b >= r->nslot || r->nslot - b < 2 || c > 1)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid range operands");
        if (f->values[base + a] == RB_NIL) return vm_error(s, RB_CORE_ARGUMENT_ERROR, "bad value for range");
        range = (rb_range *)rb_object_new(s, RB_T_RANGE, sizeof(*range), RB_CORE_RANGE);
        if (!range) return failed(s, RB_OOM);
        rb_gc_store(s, &range->h, &range->first, f->values[base + b]);
        rb_gc_store(s, &range->h, &range->last, f->values[base + b + 1]);
        range->exclusive = c; range->initialized = 1; range->h.flags |= RB_OBJ_FROZEN; value = rb_heap_value(range);
        goto store_and_poll;
    }
    case OP_STRINGIFY:
        if (a >= r->nslot || b >= r->nslot || c > 1)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid string conversion");
        value = f->values[base + b];
        if (!c && !rb_type(value, RB_T_STRING)) {
            rb_value selector = rb_intern(s, "to_s", 4); if (selector == RB_UNDEF) return failed(s, RB_OOM);
            return rb_private_request(s, value, selector, base + a, 0, base + a);
        }
        if (c) {
            if (rb_type(f->values[base + a], RB_T_STRING)) { *stay = 1; return RB_STEP_DISPATCH; }
            value = rb_object_text(s, value);
            if (value == RB_UNDEF) return failed(s, RB_OOM);
            goto store_and_poll;
        }
        break;
    case OP_INTERN_TEXT: {
        rb_string *str;
        if (a >= r->nslot || b >= r->nslot || c || !rb_type(f->values[base + b], RB_T_STRING))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid symbol text");
        str = (rb_string *)rb_header_of(f->values[base + b]);
        value = rb_intern(s, (const char *)str->bytes, str->length);
        if (value == RB_UNDEF) return failed(s, RB_OOM);
        goto store_and_poll;
    }
    case OP_TEXT_JOIN: {
        uint32_t i, total = 0, at = 0; rb_string *out;
        if (a >= r->nslot || b > r->nslot || c > r->nslot - b)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid string window");
        for (i = 0; i < c; ++i) {
            rb_value v = f->values[base + b + i];
            if (!rb_type(v, RB_T_STRING)) return vm_error(s, RB_CORE_TYPE_ERROR, "String required");
            uint32_t n = ((rb_string *)rb_header_of(v))->length;
            if (n > UINT32_MAX - total) return failed(s, RB_LIMIT);
            total += n;
        }
        out = rb_string_alloc(s, total); if (!out) return failed(s, RB_OOM);
        for (i = 0; i < c; ++i) {
            rb_string *part = (rb_string *)rb_header_of(f->values[base + b + i]);
            if (part->length) { memcpy(out->bytes + at, part->bytes, part->length); at += part->length; }
        }
        out->length = total; value = rb_heap_value(out);
        goto store_and_poll;
    }
    case OP_ENUM_DRIVE: return rb_enumerator_drive(s, f->frame_count - 1);
    case OP_ENUM_YIELD:
        if (!(code->flags & C_RAW_ARGS))
            return vm_error(s, RB_CORE_FIBER_ERROR, "invalid Enumerator producer");
        if (rb_type(r->self, RB_T_ARRAY)) {
            uint32_t yframe = f->frame_count - 1;
            int done = 0;
            rb_step ystep = rb_enum_yield_step(s, yframe, &done);
            if (done == 2) return transfer(s, RB_X_RETURN, f->frames[yframe].return_home,
                                           f->values[f->frames[yframe].base + f->frames[yframe].argc + 2]);
            if (done == 1) { value = RB_NIL; break; }
            f->frames[yframe].pc = 0;
            return ystep;
        }
        if (!(f->flags & RB_FIBER_ENUMERATOR) ||
            !rb_type(r->self, RB_T_ENUMERATOR) || ((rb_enumerator *)rb_header_of(r->self))->producer != f)
            return vm_error(s, RB_CORE_FIBER_ERROR, "invalid Enumerator producer");
        return rb_fiber_yield_values(s, base, r->argc, base + r->argc, 1);
    case OP_HASH:
        if (a >= r->nslot || b || c)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid Hash literal instruction");
        value = rb_hash_new(s);
        if (value == RB_UNDEF) return failed(s, RB_OOM);
        goto store_and_poll;
    case OP_KEY_INIT:
        if (a > r->nslot || !b || b > r->nslot - a || c)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid keyword initialization");
        for (c = 1; c < b; ++c) f->values[base + a + c] = RB_NIL;
        value = RB_UNDEF; break;
    case OP_EXCEPTION: value = f->handled_exception; break;
    case OP_CELL_GET: value = ((rb_upvalue *)rb_header_of(code->constants[b]))->closed; break;
    case OP_CELL_SET: {
        rb_upvalue *u = (rb_upvalue *)rb_header_of(code->constants[b]);
        rb_gc_store(s, &u->h, &u->closed, f->values[base + a]);
        *stay = 1; return RB_STEP_DISPATCH;
    }
    case OP_NAMED: {
        rb_table *globals=(rb_table *)rb_header_of(s->core[RB_CORE_GLOBALS]);
        rb_value key;
        if (b>=code->constant_count || !rb_is_symbol(code->constants[b]) || c>RB_CONSTANT_WRITE)
            return vm_error(s,RB_CORE_RUNTIME_ERROR,"invalid named variable");
        key=code->constants[b];
        if (c==RB_GLOBAL_READ) {
            value=rb_table_get(globals,key);
            if (value==RB_UNDEF) value=RB_NIL;
            break;
        }
        value=f->values[base+a];
        if (c==RB_CONSTANT_WRITE)
            status=rb_const_store(s,r->cref ? r->cref->scope : (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]),key,value);
        else {
            rb_value old=rb_table_get(globals,key);
            if ((old==s->core[RB_CORE_FEATURES] || old==s->core[RB_CORE_LOAD_PATH]) &&
                (selector_is(s,key,"$LOAD_PATH") || selector_is(s,key,"$LOADED_FEATURES") ||
                 selector_is(s,key,"$:") || selector_is(s,key,"$\"")))
                return vm_error(s,RB_CORE_NAME_ERROR,"read-only global variable");
            status=rb_table_set(s,globals,key,value);
        }
        if (status!=RB_OK) return failed(s,status);
        *stay=2; return RB_STEP_DISPATCH;
    }
    case OP_CONSTANT:
        value = rb_lookup_constant(s, r->cref, code->constants[b]);
        goto resolve_constant;
    case OP_CONSTANT_AT: {
        rb_class *klass; rb_ancestor *at;
        if (a >= r->nslot || b >= r->nslot || c >= code->constant_count || !rb_is_symbol(code->constants[c]))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid qualified constant instruction");
        if (!rb_type(f->values[base + b], RB_T_CLASS) && !rb_type(f->values[base + b], RB_T_MODULE))
            return vm_error(s, RB_CORE_TYPE_ERROR, "constant namespace must be a class or module");
        klass = (rb_class *)rb_header_of(f->values[base + b]); value = rb_table_get(klass->constants, code->constants[c]);
        for (at = klass->lookup_head; value == RB_UNDEF && at; at = rb_ancestor_next(at))
            value = rb_table_get(at->module->constants, code->constants[c]);
resolve_constant:
        if (value == RB_UNDEF) return vm_error(s, RB_CORE_NAME_ERROR, "uninitialized constant");
        if (rb_type(value,RB_T_AUTOLOAD)) {
            rb_request_clear(s);
            rb_root_store(s,&f->request.receiver,value);
            f->request.args_base=base; f->request.destination=base+a;
            f->request.call_flags=RB_CALL_AUTOLOAD;
            return RB_STEP_CALL;
        }
        break;
    }
    case OP_SUPER: {
        rb_site site; rb_env *e; rb_method *sm; rb_ancestor *so; uint32_t count, args, extra; rb_value block, keywords;
        if (c || a >= r->nslot || b > code->metadata_bytes || sizeof(site) > code->metadata_bytes - b)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid super metadata");
        memcpy(&site, code->metadata + b, sizeof(site));
        extra = ((site.flags & 2u) != 0) + ((site.flags & RB_ARGS_KEYWORDS) != 0);
        if (!(site.flags & RB_META_SUPER) || (site.flags & ~(RB_META_SUPER | RB_ARGS_PACKED | RB_ARGS_KEYWORDS | RB_CALL_LITERAL | 2u)) ||
            site.args > r->nslot || site.argc > r->nslot - site.args || site.argc < extra ||
            ((site.flags & RB_ARGS_PACKED) && site.argc != extra + 1))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid super argument window");
        if (r->method) {
            sm = r->method;
            so = r->lookup_origin;
        } else {
            status = rb_method_environment(s, f->frame_count - 1, &e);
            if (status != RB_OK) return failed(s, status);
            r = &f->frames[f->frame_count - 1];
            sm = e ? e->method : NULL;
            so = e ? e->lookup_origin : NULL;
        }
        if (!sm || !so) return vm_error(s, RB_CORE_NO_METHOD_ERROR, "super called outside of method");
        count = site.argc - extra;
        block = site.flags & 2u ? f->values[base + site.args + site.argc - 1] : r->block; args = base + site.args;
        if (rb_is_sblock(block)) {
            rb_target bh = (site.flags & 2u) && (site.flags & RB_CALL_LITERAL) ? (rb_target){0, 0} : r->break_home;
            status = rb_materialize_sblock(s, f, block, bh, &block);
            if (status != RB_OK) return failed(s, status);
            r = &f->frames[f->frame_count - 1];
            if (site.flags & 2u) rb_register_store(s, f, base + site.args + site.argc - 1, block);
            else rb_gc_store(s, &f->h, &r->block, block);
        }
        keywords = site.flags & RB_ARGS_KEYWORDS ? f->values[args + count] : RB_UNDEF;
        if (site.flags & RB_ARGS_PACKED) {
            status = rb_argument_window(s, f->frame_count - 1, f->values[args], &args, &count);
            if (status != RB_OK) return failed(s, status);
        }
        rb_root_store(s, &f->request.receiver, f->frames[f->frame_count - 1].self);
        rb_root_store(s, &f->request.selector, sm->selector);
        rb_root_store(s, &f->request.block, block);
        rb_root_store(s, &f->request.keywords, keywords);
        rb_gc_link(s, &f->h, &so->h); f->request.lookup_origin = so;
        f->request.args_base = args; f->request.argc = count; f->request.destination = base + a;
        f->request.call_flags = RB_CALL_SUPER | 4u | (site.flags & RB_CALL_LITERAL); return RB_STEP_CALL;
    }
    case OP_PATTERN: *stay = 1; return RB_STEP_DISPATCH;
    case OP_ARG_CONVERT:
    case OP_AUTOSPLIT: case OP_PART: case OP_DEFAULT: case OP_DECOMPOSE: case OP_ARG_CHECK: case OP_ARG_APPEND: case OP_FORWARD:
    case OP_KEY_DEFAULT: case OP_KEY_MERGE: case OP_KEY_FORWARD: {
        rb_step step = rb_argument_step(s, f->frame_count - 1, op, a, b, c);
        if (step != RB_STEP_DISPATCH) return step;
        *stay = 2; return RB_STEP_DISPATCH;
    }
    case OP_ARRAY: {
        rb_array *v = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*v), RB_CORE_ARRAY);
        uint32_t i;
        if (!v) return raised(s);
        if (c) {
            v->items = rb_mem(s, NULL, 0, (size_t)c * 8);
            if (!v->items) return raised(s);
        }
        v->capacity = v->length = c;
        for (i = 0; i < c; ++i) rb_gc_store(s, &v->h, &v->items[i], f->values[base + b + i]);
        value = rb_heap_value(v); goto store_and_poll;
    }
    case OP_PROC: {
        rb_proc *p;
        if (a >= r->nslot || b >= code->constant_count || !rb_type(code->constants[b], RB_T_CODE) || (c & ~RB_PROC_LAMBDA))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid Proc instruction");
        status = rb_capture_environment(s, f->frame_count - 1);
        if (status != RB_OK) return failed(s, status);
        r = &f->frames[f->frame_count - 1];
        if (rb_is_sblock(r->block)) {
            rb_value real_block;
            status = rb_materialize_sblock(s, f, r->block, r->break_home, &real_block);
            if (status != RB_OK) return failed(s, status);
            r = &f->frames[f->frame_count - 1];
            rb_gc_store(s, &f->h, &r->block, real_block);
        }
        p = (rb_proc *)rb_object_new(s, RB_T_PROC, sizeof(*p), RB_CORE_PROC);
        if (!p) return raised(s);
        r = &f->frames[f->frame_count - 1];
        p->self = p->block = RB_NIL; p->flags = c;
        rb_gc_link(s, &p->h, rb_header_of(code->constants[b])); p->code = (rb_code *)rb_header_of(code->constants[b]);
        rb_gc_link(s, &p->h, (rb_header *)r->env); p->env = r->env;
        rb_gc_link(s, &p->h, (rb_header *)r->cref); p->cref = r->cref;
        rb_gc_store(s, &p->h, &p->self, r->self); p->return_home = r->return_home;
        rb_gc_store(s, &p->h, &p->block, r->block);
        value = rb_heap_value(p); goto store_and_poll;
    }
    case OP_RETURN: {
        unsigned kind = RB_X_RETURN;
        if (code->flags & C_METHOD) {
            uint32_t id;
            kind = RB_X_METHOD_RETURN;
            for (id = r->handler; id != RB_NO_INDEX; id = code->handlers[id].next) {
                const rb_cont *u = &f->continuations[r->unwind_base + id];
                unsigned old = u->pending.kind;
                if (u->stage == RB_REGION_RESCUE || u->stage == RB_REGION_MATCH ||
                    (u->stage == RB_REGION_ENSURE && (old == RB_X_RAISE || old == RB_X_RETURN ||
                     old == RB_X_BREAK || old == RB_X_LOOP_RESCUE_NEXT))) { kind = RB_X_RETURN; break; }
            }
        }
        return transfer(s, kind, r->return_home, f->values[base + a]);
    }
    case OP_BREAK: return transfer(s, RB_X_BREAK, r->break_home, f->values[base + a]);
    case OP_NEXT: {
        uint32_t handler;
        rb_target home = {f->identity, r->invocation};
        if (!(code->flags & C_PROC))
            return vm_error(s, RB_CORE_LOCAL_JUMP_ERROR, "unexpected next");
        for (handler = r->handler; handler != RB_NO_INDEX; handler = code->handlers[handler].next) {
            rb_cont *u = &f->continuations[r->unwind_base + handler];
            if (u->stage == RB_REGION_RESCUE) break;
            if (u->stage == RB_REGION_ENSURE && u->pending.kind != RB_X_NONE && u->pending.kind != RB_X_NEXT) {
                f->transfer = u->pending; rb_root_store(s, &f->transfer.value, u->pending.value);
                if (u->pending.kind == RB_X_RAISE) rb_root_store(s, &s->pending_error, u->pending.value);
                return RB_STEP_TRANSFER;
            }
        }
        return transfer(s, RB_X_NEXT, home, f->values[base + a]);
    }
    case OP_ENTER: {
        rb_cont *u; rb_handler *h = exception_region(f, r, a);
        if (!h || r->handler != h->next || b || c) goto bad_region;
        u = &f->continuations[r->unwind_base + a];
        rb_root_store(s, &f->values[base + h->value_slot], f->handled_exception);
        u->stage = RB_REGION_BODY; u->pending.kind = RB_X_NONE;
        u->pending.value = RB_NIL;
        r->handler = a; *stay = 1; return RB_STEP_DISPATCH;
    }
    case OP_RESCUE_ELSE: case OP_RESCUE_BODY: case OP_RERAISE:
        if (a != r->handler || !exception_region(f, r, a) || !(code->handlers[a].kind & RB_H_RESCUE) || b || c) goto bad_region;
        if (op == OP_RERAISE) {
            rb_root_store(s, &s->pending_error, f->continuations[r->unwind_base + a].pending.value); return raised(s);
        }
        f->continuations[r->unwind_base + a].stage = op == OP_RESCUE_ELSE ? RB_REGION_ELSE : RB_REGION_RESCUE;
        *stay = 1; return RB_STEP_DISPATCH;
    case OP_CAUGHT:
        if (b != r->handler || !exception_region(f, r, b) || !(code->handlers[b].kind & RB_H_RESCUE) || a >= r->nslot || c) goto bad_region;
        value = f->continuations[r->unwind_base + b].pending.value; break;
    case OP_RESCUE_MATCH: {
        rb_value klass = f->values[base + b];
        if (!rb_type(klass, RB_T_CLASS) && !rb_type(klass, RB_T_MODULE))
            return vm_error(s, RB_CORE_TYPE_ERROR, "class or module required for rescue clause");
        return rb_private_request(s, klass, s->core[RB_CORE_CASE_EQ_SELECTOR], base + c, 1, base + a);
    }
    case OP_RETRY: {
        rb_target home = {f->identity, r->invocation};
        if (!exception_region(f, r, a) || !(code->handlers[a].kind & RB_H_RESCUE) || b || c) goto bad_region;
        rb_step step = transfer(s, RB_X_RETRY, home, RB_NIL);
        f->transfer.origin_pc = a; return step;
    }
    case OP_LEAVE: {
        rb_cont *u; rb_handler *h = exception_region(f, r, a);
        if (!h || r->handler != a || b >= r->nslot || c >= r->nslot) goto bad_region;
        u = &f->continuations[r->unwind_base + a];
        region_restore(s, r, h);
        if (!(h->kind & RB_H_ENSURE)) {
            rb_root_store(s, &f->values[base + c], f->values[base + b]);
            u->pending.kind = RB_X_NONE; u->pending.value = RB_NIL;
            r->handler = h->next; r->pc = h->resume_pc; *stay = 1; return RB_STEP_DISPATCH;
        }
        u->kind = RB_C_ENSURE; u->stage = RB_REGION_ENSURE;
        u->pending.kind = RB_X_NONE; u->root_base = base + c;
        rb_root_store(s, &u->pending.value, f->values[base + b]);
        r->pc = h->end_pc;
        *stay = 1; return RB_STEP_DISPATCH;
    }
    case OP_END_ENSURE: {
        rb_cont *u;
        if (a != r->handler || !exception_region(f, r, a) || !(code->handlers[a].kind & RB_H_ENSURE) || b || c) goto bad_region;
        u = &f->continuations[r->unwind_base + a];
        if (u->stage != RB_REGION_ENSURE) goto bad_region;
        region_restore(s, r, &code->handlers[a]); r->handler = code->handlers[a].next;
        if (u->pending.kind != RB_X_NONE) {
            f->transfer = u->pending;
            rb_root_store(s, &f->transfer.value, u->pending.value);
            if (u->pending.kind == RB_X_RAISE) rb_root_store(s, &s->pending_error, u->pending.value);
            u->pending.kind = RB_X_NONE; u->pending.value = RB_NIL;
            return RB_STEP_TRANSFER;
        }
        rb_root_store(s, &f->values[u->root_base], u->pending.value);
        u->pending.value = RB_NIL;
        r->pc = code->handlers[a].resume_pc; *stay = 1; return RB_STEP_DISPATCH;
    }
    case OP_ALIAS: case OP_UNDEF: {
        rb_class *owner = r->cref ? r->cref->scope : (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
        unsigned mutation = op == OP_ALIAS ? B_ALIAS_METHOD : B_UNDEF_METHOD; rb_value hook;
        status = rb_method_mutate(s, owner, code->constants[b], op == OP_ALIAS ? code->constants[c] : RB_NIL, mutation);
        if (status != RB_OK) return failed(s, status);
        hook = rb_method_hook_name(s, owner, mutation); if (hook == RB_UNDEF) return failed(s, RB_OOM);
        rb_root_store(s, &f->values[base + a], code->constants[b]);
        return rb_method_hook_call(s, owner, hook, base + a, RB_NO_INDEX);
    }
    case OP_DEF: case OP_DEF_EXT: {
        rb_class *owner = r->cref ? r->cref->scope : (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
        rb_code *body;
        unsigned visibility = r->cref ? r->cref->default_visibility : 1u;
        rb_value hook;
        if (op == OP_DEF_EXT) {
            rb_site site;
            if (c || b > code->metadata_bytes || sizeof(site) > code->metadata_bytes - b)
                return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid singleton definition metadata");
            memcpy(&site, code->metadata + b, sizeof(site));
            if (site.flags != RB_META_SINGLE_DEF || site.args >= r->nslot || site.selector >= code->constant_count ||
                site.argc >= code->constant_count || !rb_is_symbol(code->constants[site.selector]) ||
                !rb_type(code->constants[site.argc], RB_T_CODE))
                return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid singleton definition");
            status = rb_singleton_class(s, f->values[base + site.args], &owner);
            if (status != RB_OK) return failed(s, status);
            b = site.selector; c = site.argc; visibility = 0;
        }
        body = (rb_code *)rb_header_of(code->constants[c]);
        if (!body->cref) {
            rb_cref *cref = r->cref;
            if (!cref || cref->default_visibility) cref = visibility_cref(s, cref, 0);
            if (!cref) return raised(s);
            rb_gc_link(s, &body->h, &cref->h); body->cref = cref;
        }
        if (visibility==3) {
            rb_class *singleton;
            status=rb_singleton_class(s,rb_heap_value(owner),&singleton);
            if (status==RB_OK) status=install_method(s,singleton,code->constants[b],body,0,0,0,NULL,NULL);
            if (status!=RB_OK) return failed(s,status);
            visibility=1;
        }
        if (owner->attached == RB_NIL && selector_is(s, code->constants[b], "initialize")) visibility = 1;
        status = install_method(s, owner, code->constants[b], body, 0, visibility, 0, NULL, NULL);
        if (status != RB_OK) return failed(s, status);
        rb_root_store(s, &f->values[base + a], code->constants[b]);
        hook = rb_method_hook_name(s, owner, B_METHOD_ADDED);
        if (hook == RB_UNDEF) return raised(s);
        return rb_method_hook_call(s, owner, hook, base + a, RB_NO_INDEX);
    }
    case OP_CLASS: {
        rb_class_site site = {b, c, 0, RB_META_CLASS};
        return enter_class(s, a, site);
    }
    case OP_CLASS_EXT: {
        rb_class_site site;
        if (c || b > code->metadata_bytes || sizeof(site) > code->metadata_bytes - b)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid class metadata offset");
        memcpy(&site, code->metadata + b, sizeof(site));
        return enter_class(s, a, site);
    }
    default: return vm_error(s, RB_CORE_RUNTIME_ERROR, "unknown opcode");
    }
    rb_register_store(s, f, base + a, value);
    *stay = 1; return RB_STEP_DISPATCH;
store_and_poll:
    rb_register_store(s, f, base + a, value);
    *stay = 2; return RB_STEP_DISPATCH;
bad_region:
    return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid exception region");
}

static RB_NOINLINE rb_status vm_poll_slow(rb_state *s) {
    rb_gc_poll(s);
    return rb_thread_check_interrupts(s);
}

static RB_NOINLINE rb_step vm_exec_general(rb_state *s, int single, uint32_t limit) {
    rb_fiber *f = s->current;
    rb_frame *r;
    rb_code *code;
    uint32_t op, a, b, c, instruction[4], base, endpc;
    unsigned countdown;
    int form;
    rb_value value;
    rb_status status;
    (void)limit;
    assert(single || (f->request.receiver == RB_NIL && f->request.selector == RB_NIL &&
        f->request.block == RB_NIL && f->request.keywords == RB_UNDEF &&
        !f->request.argc && !f->request.lookup_origin));
    r = &f->frames[f->frame_count - 1];
    if (r->flags & RB_F_BUILTIN) {
        if (!single) {
            ++s->instructions;
            if (RB_UNLIKELY(vm_poll_slow(s) != RB_OK)) return raised(s);
        }
        return rb_builtin_step(s, f->frame_count - 1);
    }
    code = r->code; base = r->base; countdown = 1;
    endpc = rb_code_limit(code);
dispatch:
    if (!single) {
        if (!--countdown) {
            if (RB_UNLIKELY(vm_poll_slow(s) != RB_OK)) return raised(s);
            countdown = s->flags & RB_STRESS ? 1u : 64u;
        }
        ++s->instructions;
    }
    form = rb_fetch_at(code, r->pc, endpc, instruction);
    if (!form) return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
    op = instruction[0]; a = instruction[1]; b = instruction[2]; c = instruction[3];
    RB_PROFILE(RB_PROF_OPCODE, op);
    r->pc += 4;
    value = RB_NIL;
    switch (op) {
    case OP_JUMP: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE:
        if (c || b % 4 || b >= code->word_count || (op != OP_JUMP && a >= r->nslot))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid branch target or condition");
        if (op != OP_JUMP)
            value = a < code->local_count && !rb_direct_local(r) ? rb_local_get(s, f->frame_count - 1, a) : f->values[base + a];
        if (op == OP_JUMP || (op == OP_BRANCH_TRUE) == rb_truthy(value)) {
            if (b < r->pc) { RB_JIT_LOOP(s, code, b); countdown = 1; }
            r->pc = b;
        }
        goto next;
    case OP_CONST:
        if (a >= r->nslot || b >= code->constant_count) return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid constant operand");
        value = code->constants[b];
        if (rb_type(value, RB_T_STRING) && !(rb_header_of(value)->flags & RB_OBJ_FROZEN)) {
            value = rb_string_copy(s, (const rb_string *)rb_header_of(value));
            if (value == RB_UNDEF) return failed(s, RB_OOM);
            countdown = 1;
        }
        break;
    case OP_MOVE:
        if (a >= r->nslot || b >= r->nslot) return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid move operand");
        value = f->values[base + b]; break;
    case OP_SELF: value = r->self; break;
    case OP_IVAR_GET: case OP_IVAR_SET:
        if (a >= r->nslot || b >= code->constant_count || !rb_is_symbol(code->constants[b]) || c > (uint32_t)(op == OP_IVAR_GET))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instance variable instruction");
        if (op == OP_IVAR_GET) {
            value = rb_ivar_get(r->self, code->constants[b]);
            value = c ? (value == RB_UNDEF ? RB_FALSE : RB_TRUE) : (value == RB_UNDEF ? RB_NIL : value);
            break;
        }
        status = rb_ivar_set(s, r->self, code->constants[b],
                             a < code->local_count && !rb_direct_local(r) ? rb_local_get(s, f->frame_count - 1, a) : f->values[base + a]);
        if (status != RB_OK) return failed(s, status);
        countdown = 1;
        goto next;
    case OP_GET:
        if (a >= r->nslot || (!b && (c >= code->local_count || c >= r->nslot)))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid local read operand");
        if (!b && rb_direct_local(r)) { value = f->values[base + c]; break; }
        value = env_get(s, r, b, c); break;
    case OP_SET:
        if (!b && rb_direct_local(r)) { value = f->values[base + a]; a = c; break; }
        env_set(s, r, b, c, f->values[base + a]); goto next;
    case OP_SEND: {
        rb_site site; uint32_t args, extra; rb_value receiver;
        if (a >= r->nslot || b >= r->nslot || c > code->metadata_bytes || sizeof(site) > code->metadata_bytes - c)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid call metadata");
        memcpy(&site, code->metadata + c, sizeof(site));
        extra = ((site.flags & 2u) != 0) + ((site.flags & RB_ARGS_KEYWORDS) != 0);
        if (site.selector >= code->constant_count || site.args > r->nslot || site.argc > r->nslot - site.args ||
            site.argc < extra || ((site.flags & RB_ARGS_PACKED) && site.argc != extra + 1))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid call argument window");
        args = base + site.args; receiver = f->values[base + b];
        if (!rb_direct_local(r)) {
            if (b < code->local_count) receiver = rb_local_get(s, f->frame_count - 1, b);
            if (site.argc && site.args < code->local_count) {
                uint32_t tmp = a < code->local_count ? code->local_count : a;
                if (site.argc != 1 || (site.flags & ~(1u | RB_TEXT_CHAIN)) || tmp >= r->nslot ||
                    (a < code->local_count && tmp == b))
                    return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid local argument");
                args = base + tmp;
                rb_register_store(s, f, args, rb_local_get(s, f->frame_count - 1, site.args));
            }
        }
        return vm_send_slow(s, f, r, code, a, site, receiver, args, NULL, single);
    }
    case OP_YIELD: {
        rb_site site; uint32_t args;
        if (c || a >= r->nslot || b > code->metadata_bytes || sizeof(site) > code->metadata_bytes - b)
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid yield metadata offset");
        memcpy(&site, code->metadata + b, sizeof(site));
        if (!rb_yield_window(site, r->nslot, code->local_count, a))
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid yield argument window");
        if (!rb_type(r->block, RB_T_PROC) && !rb_is_sblock(r->block))
            return vm_error(s, RB_CORE_LOCAL_JUMP_ERROR, "no block given");
        args = base + site.args;
        if (site.argc && site.args < code->local_count && !rb_direct_local(r)) {
            args = base + a;
            rb_register_store(s, f, args, rb_local_get(s, f->frame_count - 1, site.args));
        }
        return vm_yield_slow(s, f, r, site, a, args);
    }
    case OP_ARG_CONVERT:
        goto cold;
    case OP_FINISH:
        value = f->values[base + a];
        return returned(s, value);
    default:
    cold: {
        int stay = 0;
        rb_step step = vm_cold_op(s, f, r, code, op, a, b, c, &stay);
        if (!stay) return step;
        if (stay == 2) countdown = 1;
        r = &f->frames[f->frame_count - 1];
        goto next;
    }
    }
    rb_register_store(s, f, base + a, value);
next:
    if (!single) goto dispatch;
    return RB_STEP_DISPATCH;
}

static RB_NOINLINE int vm_ivar_set_step(rb_state *s, rb_fiber *f, rb_frame *r, rb_code *code,
                                        uint32_t a, uint32_t b) {
    uint64_t debt = s->gc.debt;
    rb_value self = r->self, name = code->constants[b];
    rb_value val = a < code->local_count && !rb_direct_local(r) ?
        rb_local_get(s, f->frame_count - 1, a) : f->values[r->base + a];
#if RB_IVAR_SHAPES
    rb_table *pre_tab = rb_is_heap(self) ? rb_header_of(self)->ivars : NULL;
    int was_shaped = pre_tab && (pre_tab->h.flags & RB_TABLE_SHAPED);
    rb_shape *old_shape = was_shaped ? pre_tab->shape : NULL;
#endif
    rb_status status = rb_ivar_set(s, self, name, val);
    if (status != RB_OK) return -(int)status;
#if RB_IVAR_SHAPES
    if (was_shaped && (pre_tab->h.flags & RB_TABLE_SHAPED) && pre_tab->shape) {
        rb_shape *ns = pre_tab->shape;
        uint32_t slot;
        if (ns != old_shape) {
            slot = ns->slot;
        } else {
            const rb_shape *cur = ns;
            while (cur && cur->name != name) cur = cur->parent;
            slot = cur ? cur->slot : RB_INLINE_FIELDS;
        }
        if (slot < RB_INLINE_FIELDS) {
            rb_ivar_set_cache *ic = &s->ivar_set_cache[(code->site_base + b) & (RB_IVAR_CACHE_SIZE - 1)];
            ic->old_shape = old_shape;
            ic->new_shape = ns;
            ic->name = name;
            ic->epoch = s->shape_epoch;
            ic->slot = slot;
        }
    }
#endif
    return s->gc.debt != debt ? 2 : 1;
}

#if RB_THREADED_DISPATCH
/* For an explicit positional super in a method, the lazy frame already
 * contains exactly the selector and occurrence that its env would expose.
 * Keep the normal super lookup (including aliases and prepends). Decline
 * before publishing a frame for blocks, argument adaptation or misses. */
static RB_NOINLINE rb_frame *vm_push_super(rb_state *s, rb_frame *r, uint32_t h, int *oom) {
    uint32_t dst=(h>>8)&255u, ordinal=h>>16;
    rb_site site;
    rb_request q={0};
    rb_method *entry,*body;
    rb_ancestor *origin;
    rb_class *klass;
    int has_kw;
    *oom=0;
    if (!(r->flags & RB_F_LAZY_ENV) || !r->method || !r->lookup_origin ||
        r->block!=RB_NIL || (s->flags & RB_STRESS) || h>>24 ||
        dst>=r->nslot || ordinal>=r->code->metadata_bytes/sizeof(rb_site)) return NULL;
    site=((const rb_site *)r->code->metadata)[ordinal];
    has_kw=(site.flags & RB_ARGS_KEYWORDS)!=0;
    if ((site.flags & ~RB_ARGS_KEYWORDS)!=RB_META_SUPER || site.args>r->nslot ||
        site.argc>r->nslot-site.args || site.argc<(uint32_t)has_kw || s->next_identity==UINT64_MAX) return NULL;
    klass=rb_fast_lookup_class(s,r->self);
    if (!klass || !klass->lookup_head) return NULL;
    q.selector=r->method->selector;
    q.lookup_origin=r->lookup_origin;
    q.call_flags=RB_CALL_SUPER|4u;
    body=rb_call_lookup(s,klass,&q,&entry,&origin);
    if (!body || !body->code) return NULL;
    if (body->code->simple_arity & RB_SIMPLE_KW_FLAG) {
        rb_fiber *f=s->current;
        uint32_t pos=site.argc-(uint32_t)has_kw;
        uint32_t base=r->base;
        rb_value kw_val=has_kw ? f->values[base+site.args+pos] : RB_UNDEF;
        int ok=rb_fast_push_kw(s,f,body->code,NULL,body->code->cref,body,origin,r->self,
                               q.call_flags,base+site.args,pos,kw_val,base+dst,0,0);
        if (ok<0) { *oom=1; return NULL; }
        return ok>0 ? &f->frames[f->frame_count-1] : NULL;
    }
    if (has_kw || !(body->code->h.flags & RB_CODE_SIMPLE_PARAMETERS) ||
        body->code->simple_arity!=site.argc) return NULL;
    rb_site_ic target={{{klass,body,origin,body->code}}};
    site.flags=q.call_flags;
    return rb_quick_push_ruby_plain(s,r,&target,&site,r->self,dst);
}

static RB_NOINLINE void vm_reg_barrier(rb_state *s, uint32_t slot, rb_value val) {
    rb_register_store(s, s->current, slot, val);
}

#if RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE && !defined(RB_MEASURE_LOOKUP)
#define RB_QUICKEN_FIXNUM 1
/* A different receiver can still have a warm entry in its own pair.
 * Restrict this second probe to public positional Ruby calls. The primary
 * IC stays in place, and visibility or argument adaptation uses SEND. */
static RB_NOINLINE rb_frame *vm_push_other_class(rb_state *s, rb_frame *r,
                                                rb_class *klass, rb_value recv) {
    const rb_code *code=r->code;
    uint32_t h=code->words[(r->pc>>2)-1];
    uint32_t ordinal=h>>24;
    const rb_site *site=&((const rb_site *)code->metadata)[ordinal];
    const rb_call_cache *cache;
    rb_method *body;
    if ((site->flags & ~1u) || s->gc.phase==RB_GC_SWEEP) return NULL;
    cache=rb_call_site_slot(s,r,ordinal*sizeof(rb_site),klass,site->flags,code->constants[site->selector]);
    if (!cache || !(body=cache->body) || cache->entry->visibility || !body->code ||
        !(body->code->h.flags & RB_CODE_SIMPLE_PARAMETERS) || body->code->simple_arity!=site->argc)
        return NULL;
    rb_site_ic target={{{klass,body,cache->origin,body->code}}};
    return rb_quick_push_ruby_plain(s,r,&target,site,recv,(h>>8)&255u);
}

static inline uint32_t vm_quick_bit(const rb_state *s, const rb_frame *r, const rb_code *code, uint32_t direct) {
    return (direct && code->quick_epoch == s->active_quick_epoch && r->cref == code->cref) ? 2u : 0u;
}
static int quicken_dead_at(const rb_code *code, uint32_t reg, uint32_t ip) {
    uint32_t w = code->orig_words[ip], op = w & 255u;
    if (op == OP_GET || op == OP_CONST || op == OP_SELF || op == RB_I_AD + OP_CONST)
        return ((w >> 8) & 255u) == reg;
    if (op == OP_FINISH)
        return ((w >> 8) & 255u) != reg;
    if (op == OP_YIELD) {
        const rb_site *sp = &((const rb_site *)code->metadata)[(w >> 16) & 255u];
        return ((w >> 8) & 255u) == reg && !(reg >= sp->args && reg < sp->args + sp->argc);
    }
    if (op == OP_SEND) {
        const rb_site *sp = &((const rb_site *)code->metadata)[w >> 24];
        return ((w >> 8) & 255u) == reg && ((w >> 16) & 255u) != reg &&
               !(reg >= sp->args && reg < sp->args + sp->argc);
    }
    return 0;
}
static int quicken_temp_dead(const rb_code *code, uint32_t reg, uint32_t next_ip, uint32_t target) {
    uint32_t n = code->word_count >> 2, j;
    if (reg < code->local_count || (code->flags & C_WIDE)) return 0;
    if (next_ip + 1 < n && quicken_dead_at(code, reg, next_ip + 1) && quicken_dead_at(code, reg, target))
        return 1;
    for (j = 0; j < code->handler_count; ++j)
        if (code->handlers[j].value_slot == reg) return 0;
    for (j = 0; j < n; ++j) {
        uint32_t w, op, ad, lop, ja, jb, jc;
        if (j == next_ip) continue;
        w = code->orig_words[j]; op = w & 255u;
        if (op >= RB_I_PAIR) return 0;
        ad = op >= RB_I_AD; lop = ad ? op - RB_I_AD : op;
        ja = (w >> 8) & 255u;
        jb = ad ? (w >> 16) : ((w >> 16) & 255u);
        jc = ad ? 0u : (w >> 24);
        switch (lop) {
        case OP_CONST: case OP_GET: case OP_SELF: case OP_HASH:
        case OP_CONSTANT: case OP_PROC: case OP_IVAR_GET: case OP_EXCEPTION:
        case OP_CELL_GET: case OP_LOOP_ENTER: case OP_LOOP_LEAVE:
        case OP_JUMP: case OP_DEF: case OP_CLASS:
            break;
        case OP_MOVE:
            if (jb == reg) return 0;
            break;
        case OP_SET: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE:
        case OP_FINISH: case OP_RETURN: case OP_BREAK: case OP_NEXT:
        case OP_IVAR_SET: case OP_CELL_SET:
            if (ja == reg) return 0;
            break;
        case OP_SEND: {
            const rb_site *sp = &((const rb_site *)code->metadata)[jc];
            if (jb == reg || (reg >= sp->args && reg < sp->args + sp->argc)) return 0;
            break;
        }
        case OP_YIELD: case OP_SUPER: {
            const rb_site *sp = &((const rb_site *)code->metadata)[jb];
            if (reg >= sp->args && reg < sp->args + sp->argc) return 0;
            break;
        }
        case OP_ARRAY: case OP_TEXT_JOIN:
            if (reg >= jb && reg < jb + jc) return 0;
            break;
        default:
            return 0;
        }
    }
    return 1;
}
static int quicken_const_fixnum(const rb_code *code, uint32_t reg, uint32_t cur_ip, int64_t *out) {
    uint32_t n = code->word_count >> 2, def_ip = UINT32_MAX, j;
    rb_value kv = RB_NIL;
    if (reg < code->local_count || (code->flags & C_WIDE)) return 0;
    for (j = 0; j < code->handler_count; ++j)
        if (code->handlers[j].value_slot == reg) return 0;
    for (j = 0; j < n; ++j) {
        uint32_t w = code->orig_words[j], op = w & 255u, ad, lop, ja, jb;
        if (op >= RB_I_PAIR) return 0;
        ad = op >= RB_I_AD; lop = ad ? op - RB_I_AD : op;
        ja = (w >> 8) & 255u; jb = ad ? (w >> 16) : ((w >> 16) & 255u);
        if (lop == OP_CONST && ja == reg) {
            if (def_ip != UINT32_MAX) return 0;
            def_ip = j; kv = code->constants[jb];
        } else if (lop == OP_SET) {
            if (!jb && (ad ? 0u : (w >> 24)) == reg) return 0;
        } else if (lop != OP_BRANCH_FALSE && lop != OP_BRANCH_TRUE && lop != OP_JUMP &&
                   lop != OP_FINISH && lop != OP_RETURN && lop != OP_BREAK && lop != OP_NEXT &&
                   lop != OP_IVAR_SET && lop != OP_CELL_SET && lop != OP_LOOP_ENTER &&
                   lop != OP_LOOP_LEAVE && lop != OP_LOOP_CONTROL && lop != OP_OUTER_REDO &&
                   lop != OP_PATTERN) {
            if (ja == reg) return 0;
            if (lop == OP_KEY_INIT && reg >= ja && reg < ja + jb) return 0;
        }
    }
    if (def_ip >= cur_ip || !rb_is_fixnum(kv)) return 0;
    /* Ensure the constant load runs unconditionally in the entry prologue. */
    for (j = 0; j < def_ip; ++j) {
        uint32_t op = code->orig_words[j] & 255u;
        uint32_t lop = op >= RB_I_AD ? op - RB_I_AD : op;
        if (lop != OP_CONST && lop != OP_SELF && lop != OP_SET && lop != OP_GET && lop != OP_MOVE && lop != OP_DEF)
            return 0;
    }
    *out = rb_fixnum_get(kv);
    return 1;
}
static RB_NOINLINE uint32_t vm_quicken_fixnum(rb_state *s, const rb_frame *r, rb_code *code,
                                              const uint32_t *insnp, unsigned fop, rb_value right) {
    uint32_t idx = (uint32_t)(insnp - code->words);
    uint32_t n = code->word_count >> 2;
    uint32_t cur, cur_op;
    if (s->flags & RB_STRESS) return 0u;
    if (!code->cref && r->cref && (code->flags & (C_PROC | C_BLOCK))) {
        rb_gc_link(s, &code->h, &r->cref->h);
        code->cref = r->cref;
        if (r->flags & RB_F_FAST_EXIT) ((rb_frame *)r)->flags |= RB_F_FAST_RETURN;
    }
    if (r->cref != code->cref || s->lookup_epoch == UINT64_MAX) return 0u;
    if (!code->orig_words) {
        rb_value saved;
        uint32_t *copy;
        if (!s->fast_alloc) return 0u;
        saved = s->pending_error;
        copy = rb_mem(s, NULL, 0, (size_t)n * sizeof(*copy));
        if (!copy) { s->pending_error = saved; return 0u; }
        memcpy(copy, code->words, (size_t)n * sizeof(*copy));
        code->orig_words = copy;
    }
    if (code->quick_epoch != s->lookup_epoch) {
        uint32_t i;
        uint32_t *tail = (code->flags & C_WIDE) ? code->words + n : NULL;
        uint32_t extent = tail ? *tail++ : 0;
        memcpy(code->words, code->orig_words, (size_t)n * sizeof(*code->words));
        if (tail) {
            for (i = 0; i < n; ++i) {
                uint32_t w = code->words[i];
                if ((w & 255u) == RB_I_WIDE16) {
                    uint32_t at = w >> 8;
                    if (at + 1 < extent) {
                        uint32_t wop = tail[at] & UINT16_MAX;
                        if (wop >= RB_Q_FIX_ADD && wop <= RB_Q_FIX_GE)
                            tail[at] = (tail[at] & ~UINT16_MAX) | OP_SEND;
                    }
                }
            }
        }
        if (code->ics) memset(code->ics, 0, (size_t)code->ic_count * sizeof(*code->ics));
        code->leaf_insns = 0;
        code->quick_epoch = s->lookup_epoch;
        code->ic_epoch = s->quick_epoch;
    }
    cur = code->orig_words[idx]; cur_op = cur & 255u;
    if (cur_op == RB_I_WIDE16) {
        uint32_t *tail = code->words + n + 1;
        uint32_t at = cur >> 8;
        tail[at] = (tail[at] & ~UINT16_MAX) | (RB_Q_FIX_ADD + fop - 1u);
    } else if (cur_op == OP_SEND) {
        uint32_t a = (cur >> 8) & 255u, b = (cur >> 16) & 255u, sc = cur >> 24;
        uint32_t arg = ((const rb_site *)code->metadata)[sc].args;
        if ((fop == RB_FOP_LT || fop == RB_FOP_GT) && idx + 1 < n && !(code->flags & C_WIDE)) {
            uint32_t nextw = code->orig_words[idx + 1];
            if ((nextw & 255u) == OP_BRANCH_FALSE && ((nextw >> 8) & 255u) == a) {
                uint32_t target = (nextw >> 16) & 255u;
                if (target > idx + 1 && target < n && quicken_temp_dead(code, a, idx + 1, target)) {
                    uint32_t qop = fop == RB_FOP_LT ? RB_Q_FIX_LT_BF : RB_Q_FIX_GT_BF;
                    code->words[idx] = qop | (b << 8) | (arg << 16) | (target << 24);
                    goto check_leaf;
                }
            }
        }
        if (fop == RB_FOP_MOD || fop == RB_FOP_DIV) {
            int64_t cval = 0;
            if (quicken_const_fixnum(code, arg, idx, &cval) && cval >= 2 && (cval & (cval - 1)) == 0) {
                if (fop == RB_FOP_MOD && cval <= 128) {
                    code->words[idx] = RB_Q_FIX_MOD_POW2 | (a << 8) | (b << 16) | (((uint32_t)(2 * cval - 1)) << 24);
                    goto check_leaf;
                }
                if (fop == RB_FOP_DIV) {
                    uint32_t sh = (uint32_t)__builtin_ctzll((uint64_t)cval);
                    code->words[idx] = RB_Q_FIX_DIV_POW2 | (a << 8) | (b << 16) | (sh << 24);
                    goto check_leaf;
                }
            }
            if (fop == RB_FOP_MOD && rb_is_fixnum(right)) {
                int64_t d = rb_fixnum_get(right);
                if (d >= 2 && (uint64_t)d <= UINT32_MAX) {
                    if (!code->ics) {
                        uint32_t count = code->metadata_bytes / (uint32_t)sizeof(rb_site);
                        rb_value saved = s->pending_error;
                        if (count > 256u) count = 256u;
                        if (sc < count) {
                            code->ics = rb_mem(s, NULL, 0, (size_t)count * sizeof(*code->ics));
                            if (code->ics) {
                                memset(code->ics, 0, (size_t)count * sizeof(*code->ics));
                                code->ic_count = (uint16_t)count;
                                code->ic_epoch = s->quick_epoch;
                            } else s->pending_error = saved;
                        }
                    } else if (code->ic_epoch != s->quick_epoch) {
                        memset(code->ics, 0, (size_t)code->ic_count * sizeof(*code->ics));
                        code->ic_epoch = s->quick_epoch;
                    }
                    if (code->ics && sc < code->ic_count) {
                        uint32_t du = (uint32_t)d;
                        code->ics[sc].mod_magic = UINT64_C(0xFFFFFFFFFFFFFFFF) / du + 1u;
                        code->ics[sc].mod_rhs = right;
                        code->ics[sc].mod_div = du;
                        code->ics[sc].mod_arg = arg;
                        code->words[idx] = RB_Q_FIX_MOD_K | (a << 8) | (b << 16) | (sc << 24);
                        goto check_leaf;
                    }
                }
            }
        }
        code->words[idx] = (RB_Q_FIX_ADD + fop - 1u) | (a << 8) | (b << 16) | (arg << 24);
    }
check_leaf:
    if ((code->h.flags & RB_CODE_SIMPLE_PARAMETERS) && (code->flags & C_METHOD) &&
        !(code->flags & C_ARGMAP) && code->init_regs && code->register_count <= 16 &&
        code->simple_arity <= 4 && !code->seed_self && !code->handler_count) {
        uint32_t start = code->seed_pc >> 2, count = n - start;
        if (count >= 1 && count <= 6 && (code->words[n - 1] & 255u) == OP_FINISH) {
            uint32_t k;
            for (k = start; k + 1 < n; ++k) {
                uint32_t w = code->words[k], wop = w & 255u;
                if (wop == RB_Q_FIX_ADD || wop == RB_Q_FIX_SUB || wop == RB_Q_FIX_MUL ||
                    wop == RB_Q_FIX_AND || wop == RB_Q_FIX_OR || wop == RB_Q_FIX_XOR ||
                    wop == RB_Q_FIX_EQ || wop == RB_Q_FIX_LT || wop == RB_Q_FIX_LE ||
                    wop == RB_Q_FIX_GT || wop == RB_Q_FIX_GE ||
                    wop == RB_Q_FIX_MOD_POW2 || wop == RB_Q_FIX_DIV_POW2 ||
                    wop == OP_MOVE || (wop == OP_GET && ((w >> 16) & 255u) == 0))
                    continue;
                break;
            }
            if (k + 1 == n) code->leaf_insns = (uint8_t)count;
        }
    }
    return vm_quick_bit(s, r, code, 1u);
}

#ifndef RB_PROFILE_VM
/* Divide the tagged integer by 2**shift, rounding toward negative
 * infinity as Ruby requires, and restore its tag. The quickener verifies
 * a positive power of two and a shift in 1..61. Complementing a negative
 * value before and after a logical shift fills the high bits with ones. */
static RB_ALWAYS_INLINE rb_value vm_fix_div_pow2(rb_value x, uint32_t shift) {
    rb_value sign = UINT64_C(0) - (x >> 63);
    return (((x ^ sign) >> shift) ^ sign) | UINT64_C(1);
}

static RB_NOINLINE rb_value vm_exec_fix_leaf_other(const uint32_t *ip, rb_value *lr, uint32_t w) {
    for (;;) {
        uint32_t wop = w & 255u, a = (w >> 8) & 255u;
        if (wop == OP_FINISH) return lr[a];
        if (wop == RB_Q_FIX_ADD) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            int64_t z;
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)) ||
                __builtin_add_overflow((int64_t)l, (int64_t)(rt ^ UINT64_C(1)), &z)))
                return RB_UNDEF;
            lr[a] = (rb_value)z;
        } else if (wop == RB_Q_FIX_MUL) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            int64_t z;
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)) ||
                __builtin_mul_overflow((int64_t)(l ^ UINT64_C(1)), rb_fixnum_get(rt), &z)))
                return RB_UNDEF;
            lr[a] = (rb_value)z | UINT64_C(1);
        } else if (wop == RB_Q_FIX_SUB) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            int64_t z;
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)) ||
                __builtin_sub_overflow((int64_t)l, (int64_t)(rt ^ UINT64_C(1)), &z)))
                return RB_UNDEF;
            lr[a] = (rb_value)z;
        } else if (wop == OP_GET) {
            lr[a] = lr[w >> 24];
        } else if (wop == OP_MOVE) {
            lr[a] = lr[(w >> 16) & 255u];
        } else if (wop == RB_Q_FIX_MOD_POW2) {
            rb_value l = lr[(w >> 16) & 255u];
            if (RB_UNLIKELY(!(l & UINT64_C(1)))) return RB_UNDEF;
            /* The tagged mask gives a nonnegative remainder for either sign. */
            lr[a] = l & (uint64_t)(w >> 24);
        } else if (wop == RB_Q_FIX_DIV_POW2) {
            rb_value l = lr[(w >> 16) & 255u];
            if (RB_UNLIKELY(!(l & UINT64_C(1)))) return RB_UNDEF;
            lr[a] = vm_fix_div_pow2(l, w >> 24);
        } else if (wop == RB_Q_FIX_AND) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)))) return RB_UNDEF;
            lr[a] = l & rt;
        } else if (wop == RB_Q_FIX_OR) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)))) return RB_UNDEF;
            lr[a] = l | rt;
        } else if (wop == RB_Q_FIX_XOR) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)))) return RB_UNDEF;
            lr[a] = (l ^ rt) | UINT64_C(1);
        } else if (wop >= RB_Q_FIX_EQ && wop <= RB_Q_FIX_GE) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            int yes;
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)))) return RB_UNDEF;
            if (wop == RB_Q_FIX_LT) yes = (int64_t)l < (int64_t)rt;
            else if (wop == RB_Q_FIX_EQ) yes = l == rt;
            else if (wop == RB_Q_FIX_LE) yes = (int64_t)l <= (int64_t)rt;
            else if (wop == RB_Q_FIX_GT) yes = (int64_t)l > (int64_t)rt;
            else yes = (int64_t)l >= (int64_t)rt;
            lr[a] = yes ? RB_TRUE : RB_FALSE;
        } else {
            return RB_UNDEF;
        }
        w = *ip++;
    }
}

static RB_NOINLINE rb_value vm_exec_fix_leaf(const rb_code * restrict code,
                                             const rb_value * restrict argv, uint32_t argc) {
    rb_value lr[20];
    const rb_value * restrict tpl = code->init_regs;
    uint32_t nslot = code->register_count;
    const uint32_t *ip = code->words + (code->seed_pc >> 2);
    if (RB_LIKELY(argc)) {
        lr[0] = argv[0];
        if (argc > 1) {
            lr[1] = argv[1];
            if (argc > 2) {
                lr[2] = argv[2];
                if (argc > 3) lr[3] = argv[3];
            }
        }
    }
    if (RB_LIKELY(nslot <= argc + 4u)) {
        if (RB_LIKELY(argc < nslot)) memcpy(lr + argc, tpl + argc, 32);
    } else {
        rb_value * restrict p = lr + argc;
        const rb_value * restrict q = tpl + argc;
        const rb_value *end = lr + nslot;
        while (p < end) {
            memcpy(p, q, 32);
            p += 4; q += 4;
        }
    }
    for (;;) {
        uint32_t w = *ip++, wop = w & 255u, a = (w >> 8) & 255u;
        if (wop == RB_Q_FIX_ADD) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            int64_t z;
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)) ||
                __builtin_add_overflow((int64_t)l, (int64_t)(rt ^ UINT64_C(1)), &z)))
                return RB_UNDEF;
            if (*ip == (OP_FINISH | (a << 8))) return (rb_value)z;
            lr[a] = (rb_value)z;
        } else if (wop == RB_Q_FIX_MUL) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            int64_t z;
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)) ||
                __builtin_mul_overflow((int64_t)(l ^ UINT64_C(1)), rb_fixnum_get(rt), &z)))
                return RB_UNDEF;
            lr[a] = (rb_value)z | UINT64_C(1);
        } else if (wop == OP_FINISH) {
            return lr[a];
        } else if (wop == RB_Q_FIX_SUB) {
            rb_value l = lr[(w >> 16) & 255u], rt = lr[w >> 24];
            int64_t z;
            if (RB_UNLIKELY(!((l & rt) & UINT64_C(1)) ||
                __builtin_sub_overflow((int64_t)l, (int64_t)(rt ^ UINT64_C(1)), &z)))
                return RB_UNDEF;
            if (*ip == (OP_FINISH | (a << 8))) return (rb_value)z;
            lr[a] = (rb_value)z;
        } else {
            return vm_exec_fix_leaf_other(ip, lr, w);
        }
    }
}
#endif
#else
#define RB_QUICKEN_FIXNUM 0
static inline uint32_t vm_quick_bit(const rb_state *s, const rb_frame *r, const rb_code *code, uint32_t direct) {
    (void)s; (void)r; (void)code; (void)direct;
    return 0u;
}
#endif

#if RB_QUICKEN_FIXNUM
static RB_NOINLINE int vm_hash_delete_quick(rb_state *s, rb_value recv, const rb_value *argv,
                                            uint32_t flags, rb_value *out) {
    uint32_t eff = 0;
    return rb_hash_leaf(s, B_HASH_DELETE, recv, argv, (rb_leaf_args){1u, flags}, out, &eff);
}
#endif

static RB_NOINLINE rb_value vm_get_outer_slow(rb_state *s, rb_frame *r, uint32_t b, uint32_t c) {
    if (r->flags & RB_F_LIVE_OUTER) {
        rb_fiber *f = s->current;
        uint32_t idx = r->outer_frame;
        const rb_frame *owner = &f->frames[idx];
        uint32_t d = b - 1u;
        while (d && (owner->flags & RB_F_LIVE_OUTER)) {
            idx = owner->outer_frame;
            owner = &f->frames[idx];
            --d;
        }
        if (!d)
            return rb_direct_local(owner) ? f->values[owner->base + c] : rb_local_get(s, idx, c);
        {
            rb_env *e = owner->env;
            rb_upvalue *u;
            if (owner->flags & RB_F_LAZY_ENV) --d;
            while (d--) e = e->outer;
            u = e->cells[c];
            assert(u);
            return u->state == RB_UV_CLOSED ? u->closed : u->owner->values[u->slot];
        }
    }
    if (b == 1 && (r->flags & RB_F_LAZY_ENV)) {
        rb_upvalue *u = r->env->cells[c];
        assert(u);
        return u->state == RB_UV_CLOSED ? u->closed : u->owner->values[u->slot];
    }
    return env_get(s, r, b, c);
}

static RB_NOINLINE void vm_set_outer_slow(rb_state *s, rb_frame *r, uint32_t b, uint32_t c, rb_value value) {
    if (r->flags & RB_F_LIVE_OUTER) {
        rb_fiber *f = s->current;
        uint32_t idx = r->outer_frame;
        const rb_frame *owner = &f->frames[idx];
        uint32_t d = b - 1u;
        while (d && (owner->flags & RB_F_LIVE_OUTER)) {
            idx = owner->outer_frame;
            owner = &f->frames[idx];
            --d;
        }
        if (d) { env_set(s, r, b, c, value); return; }
        if (rb_direct_local(owner)) {
            uint32_t slot = owner->base + c;
            f->values[slot] = value;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value))))
                vm_reg_barrier(s, slot, value);
        } else rb_local_set(s, idx, c, value);
        return;
    }
    if (b == 1 && (r->flags & RB_F_LAZY_ENV)) {
        rb_upvalue *u = r->env->cells[c];
        assert(u);
        if (u->state == RB_UV_CLOSED) {
            rb_gc_store_fast(s, &u->h, &u->closed, value);
        } else {
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value))))
                rb_gc_shade_value(s, value);
            u->owner->values[u->slot] = value;
        }
        return;
    }
    env_set(s, r, b, c, value);
}

/* Keep the borrowed block's homes and physical slots across normal returns.
 * Decline before committing a cursor or map result. vm_iter_next handles
 * exhaustion, tombstones and stores that need a marking barrier. */
static RB_NOINLINE int vm_iter_advance(rb_state *s, rb_fiber *f, rb_frame *r,
                                         rb_value *regs, rb_value value) {
    rb_frame *caller = r - 1;
    uint32_t argc = r->argc;
    uint32_t base = caller->base, id;
    rb_cont *cont;
    rb_value item;
    uint64_t next;
    if (RB_UNLIKELY(!caller->method)) return 0;
    id = caller->method->builtin_id;
    cont = &f->continuations[caller->continuation];
    next = cont->cursor + 1u;
    if (id == B_EACH || id == B_ARRAY_MAP) {
        const rb_array *arr = (const rb_array *)rb_header_of(caller->self);
        if (RB_UNLIKELY(next >= arr->length)) return 0;
        item = arr->items[next];
        if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(item) || rb_is_symbol(item)))) return 0;
        if (id == B_ARRAY_MAP) {
            rb_array *res = (rb_array *)rb_header_of(f->values[base + 2]);
            if (RB_UNLIKELY(res->length >= res->capacity || res->mutation == UINT64_MAX ||
                ((rb_gc_marking(s) || ((res->h.color & (RB_GEN_OLD | RB_GEN_REMEMBERED)) == RB_GEN_OLD)) &&
                 (rb_is_heap(value) || rb_is_symbol(value))))) return 0;
            res->items[res->length++] = value;
            ++res->mutation;
        }
    } else if (id == B_ENUM_FIND) {
        const rb_array *arr = (const rb_array *)rb_header_of(caller->self);
        if (RB_UNLIKELY(cont->flags != 1 || rb_truthy(value) || next >= arr->length)) return 0;
        item = arr->items[next];
        if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(item) || rb_is_symbol(item)))) return 0;
        base += caller->argc + 1u;
    } else if (id == B_TIMES) {
        if (RB_UNLIKELY(cont->flags != 1 || next >= cont->limit || !s->fast_epoch ||
            s->fast_epoch != s->lookup_epoch || !(s->fast_flags & RB_FAST_INT_LT))) return 0;
        item = rb_fixnum((int64_t)next);
    } else if (id == B_RANGE_EACH) {
        int64_t end = (int64_t)cont->limit;
        if (RB_UNLIKELY((cont->flags & 6u) ||
            ((cont->flags & 1u) ? (int64_t)next >= end : (int64_t)next > end))) return 0;
        item = rb_fixnum((int64_t)next);
    } else if (id >= B_HASH_EACH && id <= B_HASH_EACH_VALUE &&
               caller->flags == (RB_F_BUILTIN | RB_F_HASH_ITERATION)) {
        const rb_hash *hash = (const rb_hash *)rb_header_of(caller->self);
        rb_table *t = hash->table;
        const rb_entry *e;
        /* Hash cursors already point to the next candidate. */
        if (RB_UNLIKELY(!t || f->values[base + 3] != rb_heap_value(t) || cont->cursor >= t->used)) return 0;
        e = &t->entries[cont->cursor];
        if (RB_UNLIKELY(!e->state)) return 0;
        ++base;
        if (id == B_HASH_EACH) {
            if (!argc) goto restart;
            if (RB_UNLIKELY(argc != 2 || (rb_gc_marking(s) &&
                (rb_is_heap(e->value) || rb_is_symbol(e->value) ||
                 rb_is_heap(e->key) || rb_is_symbol(e->key))))) return 0;
            f->values[base + 1] = regs[1] = e->value;
            item = e->key;
        } else {
            item = id == B_HASH_EACH_KEY ? e->key : e->value;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(item) || rb_is_symbol(item)))) return 0;
        }
    } else return 0;
    f->values[base] = item;
    if (RB_LIKELY(argc)) regs[0] = item;
restart:
    cont->cursor = next;
    return 1;
}

static RB_ALWAYS_INLINE int vm_iter_step(rb_state *s, rb_fiber *f, rb_frame *r,
                                         rb_value *regs, rb_value value) {
    const rb_code *code = r->code;
    uint32_t argc = r->argc, nslot = r->nslot;
    if (RB_UNLIKELY((!(r->flags & RB_F_LIVE_OUTER) &&
        (!(r->flags & RB_F_LAZY_ENV) || (code->flags & C_DECOMPOSE) ||
         !(code->h.flags & RB_CODE_SIMPLE_PARAMETERS) || code->simple_arity != argc)) ||
        rb_gc_observed || !code->init_regs || nslot + 3u > f->value_capacity - r->base ||
        s->next_identity == UINT64_MAX)) return 0;
    if (RB_UNLIKELY(!vm_iter_advance(s, f, r, regs, value))) return 0;
    r->invocation = ++s->next_identity;
    if (RB_UNLIKELY(r->flags & RB_F_LAMBDA))
        r->return_home.invocation = r->break_home.invocation = r->invocation;
    /* Both buffers include three spare slots for the final four-value copy. */
    if (RB_LIKELY(argc < nslot)) {
        const rb_value *tpl = code->init_regs;
        memcpy(regs + argc, tpl + argc, 32);
        if (argc + 4u < nslot) {
            memcpy(regs + argc + 4u, tpl + argc + 4u, 32);
            if (argc + 8u < nslot)
                memcpy(regs + argc + 8u, tpl + argc + 8u, (nslot - argc - 8u) * sizeof(*regs));
        }
    }
    if (code->seed_self) regs[code->seed_self - 1] = r->self;
    RB_PROFILE(RB_PROF_FRAME, C_PROC);
    RB_PROFILE(RB_PROF_FAST_FRAME, 1);
    return 1;
}

static RB_NOINLINE rb_frame *vm_iter_next(rb_state *s, rb_fiber *f, rb_frame *caller, uint32_t limit) {
    rb_method *m = caller->method;
    rb_cont *cont;
    uint32_t cbase, id;
    rb_value eres;
    rb_hash *done_hash = NULL;
    if (RB_UNLIKELY(!m)) return NULL;
    id = m->builtin_id;
    cont = &f->continuations[caller->continuation];
    cbase = caller->base;
    if (id == B_EACH) {
        rb_array *arr = (rb_array *)rb_header_of(caller->self);
        uint64_t next_cur = cont->cursor + 1u;
        if (RB_LIKELY(next_cur < arr->length)) {
            rb_value item = arr->items[next_cur];
            rb_frame *nr;
            f->values[cbase] = item;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(item) || rb_is_symbol(item))))
                rb_gc_shade_value(s, item);
            nr = rb_fast_push_sblock(s, f, caller, cbase, 1, cbase + 1);
            if (RB_LIKELY(nr != NULL)) { cont->cursor = next_cur; return nr; }
            return NULL;
        }
        eres = caller->self;
    } else if (id == B_ARRAY_MAP) {
        rb_array *arr = (rb_array *)rb_header_of(caller->self);
        rb_array *res = (rb_array *)rb_header_of(f->values[cbase + 2]);
        rb_value val = f->values[cbase + 1];
        uint64_t next_cur = cont->cursor + 1u;
        if (RB_UNLIKELY(res->length >= res->capacity || res->mutation == UINT64_MAX)) return NULL;
        if (RB_LIKELY(next_cur < arr->length)) {
            rb_value item = arr->items[next_cur];
            rb_frame *nr;
            f->values[cbase] = item;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(item) || rb_is_symbol(item))))
                rb_gc_shade_value(s, item);
            nr = rb_fast_push_sblock(s, f, caller, cbase, 1, cbase + 1);
            if (RB_LIKELY(nr != NULL)) {
                rb_gc_store_fast(s, &res->h, &res->items[res->length++], val);
                ++res->mutation;
                cont->cursor = next_cur;
                return nr;
            }
            return NULL;
        }
        if (RB_UNLIKELY(f->frame_count - 1 <= limit || caller->handler != RB_NO_INDEX ||
            caller->destination >= cbase)) return NULL;
        rb_gc_store_fast(s, &res->h, &res->items[res->length++], val);
        ++res->mutation;
        eres = f->values[cbase + 2];
    } else if (id == B_TIMES) {
        uint64_t next_cur;
        if (RB_UNLIKELY(cont->flags != 1 || !(rb_fast_flags(s) & RB_FAST_INT_LT))) return NULL;
        next_cur = cont->cursor + 1u;
        if (RB_LIKELY(next_cur < cont->limit)) {
            rb_frame *nr;
            f->values[cbase] = rb_fixnum((int64_t)next_cur);
            nr = rb_fast_push_sblock(s, f, caller, cbase, 1, cbase + 1);
            if (RB_LIKELY(nr != NULL)) { cont->cursor = next_cur; return nr; }
            return NULL;
        }
        eres = caller->self;
    } else if (id == B_RANGE_EACH) {
        int64_t cur;
        if (RB_UNLIKELY(cont->flags & 4u)) return NULL;
        cur = (int64_t)cont->cursor;
        if (RB_UNLIKELY(cont->flags & 2u)) {
            if (RB_UNLIKELY(cur >= RB_FIX_MAX)) return NULL;
        } else {
            int64_t end_v = (int64_t)cont->limit;
            if ((cont->flags & 1u) ? (cur + 1 >= end_v) : (cur >= end_v)) {
                eres = caller->self;
                goto iter_finish;
            }
        }
        {
            int64_t next_v = cur + 1;
            rb_frame *nr;
            f->values[cbase] = rb_fixnum(next_v);
            nr = rb_fast_push_sblock(s, f, caller, cbase, 1, cbase + 1);
            if (RB_LIKELY(nr != NULL)) { cont->cursor = (uint64_t)next_v; return nr; }
            return NULL;
        }
    } else if (id >= B_HASH_EACH && id <= B_HASH_EACH_VALUE) {
        rb_hash *h; rb_table *t;
        uint32_t cur, limit_scan;
        if (RB_UNLIKELY(caller->flags != (RB_F_BUILTIN | RB_F_HASH_ITERATION))) return NULL;
        h = (rb_hash *)rb_header_of(caller->self);
        t = h->table;
        if (RB_UNLIKELY(!t || f->values[cbase + 3] != rb_heap_value(t))) {
            done_hash = h; eres = caller->self;
            goto iter_finish;
        }
        cur = (uint32_t)cont->cursor;
        limit_scan = t->used - cur < 128u ? t->used : cur + 128u;
        while (cur < limit_scan && !t->entries[cur].state) ++cur;
        if (cur < limit_scan) {
            const rb_entry *e = &t->entries[cur];
            uint32_t yargc = 1;
            rb_frame *nr;
            if (id == B_HASH_EACH) {
                yargc = rb_sblock_arity(f, caller->block);
                if (RB_UNLIKELY(yargc != 2 && yargc != 0)) return NULL;
                if (yargc == 2) {
                    f->values[cbase + 1] = e->key;
                    f->values[cbase + 2] = e->value;
                    if (RB_UNLIKELY(rb_gc_marking(s))) {
                        if (rb_is_heap(e->key) || rb_is_symbol(e->key)) rb_gc_shade_value(s, e->key);
                        if (rb_is_heap(e->value) || rb_is_symbol(e->value)) rb_gc_shade_value(s, e->value);
                    }
                }
            } else {
                rb_value item = id == B_HASH_EACH_KEY ? e->key : e->value;
                f->values[cbase + 1] = item;
                if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(item) || rb_is_symbol(item))))
                    rb_gc_shade_value(s, item);
            }
            nr = rb_fast_push_sblock(s, f, caller, cbase + 1, yargc, cbase);
            if (RB_LIKELY(nr != NULL)) { cont->cursor = cur + 1u; return nr; }
            return NULL;
        }
        if (cur < t->used) return NULL;
        done_hash = h; eres = caller->self;
    } else {
        return NULL;
    }
iter_finish:
    if (RB_LIKELY(f->frame_count - 1 > limit && caller->handler == RB_NO_INDEX &&
        caller->destination < cbase)) {
        uint32_t edst = caller->destination;
        rb_frame *outer;
        if (done_hash) --done_hash->iterators;
        --f->frame_count;
        f->value_count = cbase; f->cont_count = caller->unwind_base;
        outer = &f->frames[f->frame_count - 1];
        if (RB_LIKELY(rb_direct_local(outer))) {
            f->values[edst] = eres;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(eres) || rb_is_symbol(eres))))
                rb_gc_shade_value(s, eres);
            if (RB_LIKELY((outer->flags & RB_F_BYTECODE) && (outer->code->h.flags & RB_CODE_SEALED) &&
                (outer->code->flags & C_WORD_MASK) && !(outer->pc & 3u)))
                return outer;
        } else {
            rb_call_store(s, f, edst, eres);
        }
    }
    return NULL;
}

/* Execute consecutive builtin frames, fiber switches (at top-level limit 0),
 * and simple builtin returns out-of-line so vm_run_loop keeps its hot register budget. */
static RB_NOINLINE int vm_run_builtin(rb_state *s, uint32_t limit, rb_step *out) {
    for (;;) {
        rb_fiber *f = s->current;
        rb_frame *r = &f->frames[f->frame_count - 1];
        rb_step bstep;
        if (!(r->flags & RB_F_BUILTIN)) return 1;
        ++s->instructions;
        if (RB_UNLIKELY(vm_poll_slow(s) != RB_OK)) { *out = raised(s); return 0; }
        /* A completed send has no work besides forwarding the result. Keep
         * its normal poll and return boundary without constructing a transfer. */
        r=&f->frames[f->frame_count-1];
        if (f->frame_count>limit+1 && r->flags==RB_F_BUILTIN &&
            (r->method->builtin_id==B_SEND || r->method->builtin_id==B_PUBLIC_SEND) &&
            f->continuations[r->continuation].stage==3) {
            rb_value rv=f->values[r->base+r->argc];
            f->value_count=r->base;
            f->cont_count=r->unwind_base;
            --f->frame_count;
            if (r->destination!=RB_NO_INDEX) rb_call_store(s,f,r->destination,rv);
            continue;
        }
        bstep = rb_builtin_step(s, f->frame_count - 1);
        if (bstep == RB_STEP_DISPATCH && s->current == f && f->frame_count > limit)
            continue;
        if (bstep == RB_STEP_SWITCH && limit == 0 && !s->api_depth &&
            s->current->transfer.kind == RB_X_NONE && s->current->frame_count > 0)
            continue;
        if (bstep == RB_STEP_TRANSFER && s->current == f && f->frame_count > limit + 1) {
            rb_frame br = f->frames[f->frame_count - 1];
            if (f->transfer.kind == RB_X_RETURN &&
                f->transfer.target.fiber == f->identity &&
                f->transfer.target.invocation == br.invocation &&
                (br.flags & (RB_F_BUILTIN | RB_F_CONSTRUCT | RB_F_HASH_ITERATION)) == RB_F_BUILTIN &&
                br.handler == RB_NO_INDEX) {
                rb_value rv = f->transfer.value;
                f->value_count = br.base;
                f->cont_count = br.unwind_base;
                --f->frame_count;
                if (br.destination != RB_NO_INDEX) rb_call_store(s, f, br.destination, rv);
                clear_transfer(f);
                continue;
            }
        }
        *out = bstep;
        return 0;
    }
}

/* Direct-threaded sealed bytecode loop (GCC/Clang). Keeps exactly six hot
 * values live across dispatch (s, pc, regs, code, r, cd=(countdown<<2)|quick|direct)
 * so x86-64/ARM64 keep the entire VM hot state in callee-saved registers. */
static rb_step vm_run_loop(rb_state *s, uint32_t limit) {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winitializer-overrides"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
#endif
    static const void *const dispatch_tab[256] = {
        [0 ... OP_COUNT - 1] = &&L_abc_cold,
        [RB_I_AD ... RB_I_PAIR - 1] = &&L_ad_cold,
        [RB_I_PAIR ... 3 * OP_COUNT - 1] = &&L_wide,
        [3 * OP_COUNT ... 253] = &&L_bad_pc,
        [RB_I_WIDE16] = &&L_wide16,
        [RB_I_WIDE32] = &&L_wide,
        [OP_SEND] = &&L_abc_send,
        [OP_GET] = &&L_abc_get,
        [OP_SET] = &&L_abc_set,
        [OP_BRANCH_FALSE] = &&L_abc_bfalse,
        [OP_BRANCH_TRUE] = &&L_abc_btrue,
        [OP_JUMP] = &&L_abc_jump,
        [OP_CONST] = &&L_abc_const,
        [OP_MOVE] = &&L_abc_move,
        [OP_SELF] = &&L_abc_self,
        [OP_FINISH] = &&L_abc_finish,
        [OP_YIELD] = &&L_abc_yield,
        [OP_SUPER] = &&L_abc_super,
        [OP_IVAR_GET] = &&L_abc_ivar_get,
        [OP_IVAR_SET] = &&L_abc_ivar_set,
        [OP_HASH] = &&L_abc_hash,
        [OP_CONSTANT] = &&L_abc_constant,
        [OP_ARG_CONVERT] = &&L_abc_arg_convert,
        [OP_PROC] = &&L_abc_proc,
        [OP_LOOP_ENTER] = &&L_abc_loop_enter,
        [OP_LOOP_LEAVE] = &&L_abc_loop_leave,
        [OP_DEFAULT] = &&L_abc_default,
        [OP_KEY_DEFAULT] = &&L_abc_key_default,
        [RB_I_AD + OP_BRANCH_FALSE] = &&L_ad_bfalse,
        [RB_I_AD + OP_BRANCH_TRUE] = &&L_ad_btrue,
        [RB_I_AD + OP_JUMP] = &&L_ad_jump,
        [RB_I_AD + OP_CONST] = &&L_ad_const,
        [RB_I_AD + OP_MOVE] = &&L_ad_move,
        [RB_I_AD + OP_YIELD] = &&L_ad_yield,
        [RB_I_AD + OP_IVAR_GET] = &&L_ad_ivar_get,
        [RB_I_AD + OP_IVAR_SET] = &&L_ad_ivar_set,
        [RB_I_AD + OP_CONSTANT] = &&L_ad_constant,
        [RB_I_AD + OP_PROC] = &&L_ad_proc,
        [RB_I_PAIR + OP_JUMP] = &&L_pair_jump,
#if RB_QUICKEN_FIXNUM
        [RB_Q_FIX_ADD] = &&L_q_fix_add,
        [RB_Q_FIX_SUB] = &&L_q_fix_sub,
        [RB_Q_FIX_MUL] = &&L_q_fix_mul,
        [RB_Q_FIX_DIV] = &&L_q_fix_div,
        [RB_Q_FIX_MOD] = &&L_q_fix_mod,
        [RB_Q_FIX_AND] = &&L_q_fix_and,
        [RB_Q_FIX_OR]  = &&L_q_fix_or,
        [RB_Q_FIX_XOR] = &&L_q_fix_xor,
        [RB_Q_FIX_EQ]  = &&L_q_fix_eq,
        [RB_Q_FIX_LT]  = &&L_q_fix_lt,
        [RB_Q_FIX_LE]  = &&L_q_fix_le,
        [RB_Q_FIX_GT]  = &&L_q_fix_gt,
        [RB_Q_FIX_GE]  = &&L_q_fix_ge,
        [RB_Q_SEND_RUBY] = &&L_q_send_ruby,
        [RB_Q_SEND_PROC] = &&L_q_send_proc,
        [RB_Q_ARR_AT] = &&L_q_arr_at,
        [RB_Q_ARR_SET] = &&L_q_arr_set,
        [RB_Q_ARR_LEN] = &&L_q_arr_len,
        [RB_Q_ARR_EMPTY] = &&L_q_arr_empty,
        [RB_Q_ARR_POP] = &&L_q_arr_pop,
        [RB_Q_ARR_PUSH] = &&L_q_arr_push,
        [RB_Q_STR_BYTESIZE] = &&L_q_str_bytesize,
        [RB_Q_STR_EQ] = &&L_q_str_eq,
        [RB_Q_STR_ADD] = &&L_q_str_add,
        [RB_Q_RNG_BEGIN] = &&L_q_rng_begin,
        [RB_Q_RNG_END] = &&L_q_rng_end,
        [RB_Q_RNG_EXCL] = &&L_q_rng_excl,
        [RB_Q_HASH_LEN] = &&L_q_hash_len,
        [RB_Q_HASH_KEY] = &&L_q_hash_key,
        [RB_Q_HASH_GET] = &&L_q_hash_get,
        [RB_Q_HASH_SET] = &&L_q_hash_set,
        [RB_Q_HASH_DELETE] = &&L_q_hash_delete,
        [RB_Q_INT_TOF] = &&L_q_int_tof,
        [RB_Q_FLT_ADD] = &&L_q_flt_add,
        [RB_Q_FLT_SUB] = &&L_q_flt_sub,
        [RB_Q_FLT_MUL] = &&L_q_flt_mul,
        [RB_Q_FLT_ABS] = &&L_q_flt_abs,
        [RB_Q_FLT_TOI] = &&L_q_flt_toi,
        [RB_Q_OBJ_EQ] = &&L_q_obj_eq,
        [RB_Q_OBJ_NEQ] = &&L_q_obj_neq,
        [RB_Q_CLASS_NEW] = &&L_q_class_new,
        [RB_Q_FIX_LT_BF] = &&L_q_fix_lt_bf,
        [RB_Q_FIX_GT_BF] = &&L_q_fix_gt_bf,
        [RB_Q_FIX_MOD_POW2] = &&L_q_fix_mod_pow2,
        [RB_Q_FIX_DIV_POW2] = &&L_q_fix_div_pow2,
        [RB_Q_FIX_MOD_K] = &&L_q_fix_mod_k,
#endif
    };
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
    rb_frame *r;
    rb_code *code;
    rb_value *regs;
    const uint32_t *pc;
    int32_t cd, cd_base;
    uint32_t h, op, a, b, c;

/* Keep an empty compiler barrier on GCC so cross-jumping cannot merge
 * per-opcode indirect jumps back into one shared BTB entry. */
#if defined(__GNUC__) && !defined(__clang__)
#define VM_DISPATCH_JUMP() do { \
    const void *_tgt = dispatch_tab[h & 255u]; \
    __asm__ volatile("" : "+r"(_tgt) : "i"(__LINE__)); \
    goto *_tgt; \
} while (0)
#else
#define VM_DISPATCH_JUMP() goto *dispatch_tab[h & 255u]
#endif

#define VM_DIRECT() (cd & 1)
#define VM_QUICK_OK() (cd & 2)
#define VM_FLUSH_STEPS() do { \
    int32_t _rem = (cd & ~3) / 4; \
    s->instructions += (uint64_t)(cd_base - _rem); \
    cd_base = _rem; \
} while (0)
#define VM_POLL_SOON() do { \
    VM_FLUSH_STEPS(); \
    cd_base = 1; \
    cd = 4 | (cd & 3); \
} while (0)
#define VM_POLL_ALLOC() do { \
    if (RB_UNLIKELY(rb_gc_observed || s->gc.phase != RB_GC_IDLE || \
        (s->flags & RB_STRESS) || s->gc.debt >= s->gc.threshold)) \
        VM_POLL_SOON(); \
} while (0)
#define VM_TAKEN_BRANCH(t) do { \
    if ((t) < pc) { \
        RB_JIT_LOOP(s, code, (uint32_t)((t) - code->words) << 2); \
        VM_POLL_SOON(); \
    } \
} while (0)
#if RB_ENABLE_JIT && RB_JIT_X64
/* An inlined call counts the entering SEND or YIELD in the interpreter.
 * Its native body crosses only idle polls. Preserve the remaining budget. */
#define VM_NATIVE_STEPS(n) do { \
    VM_FLUSH_STEPS(); \
    if ((n) >= (uint32_t)cd_base) s->gc.metrics.last_step = 0; \
    s->instructions += (n); \
    cd_base = 1 + (int32_t)(((uint32_t)cd_base - 1u - (n)) & 63u); \
    cd = (cd_base << 2) | (cd & 3); \
} while (0)
#define VM_NATIVE_CALL() do { \
    uint32_t _steps = rb_jit_call(s, r, VM_PC_LOGICAL() - 4, h); \
    if (_steps) { \
        VM_NATIVE_STEPS(_steps); \
        VM_NEXT(); \
    } \
} while (0)
/* Sample the comparison even when a poll splits it from its branch. */
#define VM_JIT_BRANCH(yes) do { \
    if (RB_UNLIKELY(s->jit_trace)) \
        rb_jit_branch(s, code, (uint32_t)(pc - code->words - 1), (yes)); \
} while (0)
/* Native slices may cross only idle polls. A helper that reaches the debt
 * threshold returns to the VM after the allocating instruction. Preserve
 * the remaining poll budget and count the entering bytecode exactly once. */
#define VM_NATIVE_LOOP(t,back) do { \
    uint64_t _result = rb_jit_run(s, r, (uint32_t)((t) - code->words) << 2, (back)); \
    uint32_t _steps = (uint32_t)(_result >> 32); \
    if (_steps) { \
        VM_NATIVE_STEPS(_steps); \
        if (RB_UNLIKELY((uint32_t)_result & RB_JIT_RET_UNWOUND)) { \
            if (RB_UNLIKELY((uint32_t)_result & RB_JIT_RET_OOM)) goto resume_oom; \
            goto resume_unwound; \
        } \
        (t) = code->words + ((uint32_t)_result & RB_JIT_RET_MASK); \
        if (RB_UNLIKELY((uint32_t)_result & RB_JIT_RET_OOM)) { \
            VM_FLUSH_STEPS(); \
            r->pc = (uint32_t)((t) - code->words) << 2; \
            return failed(s, RB_OOM); \
        } \
        if (RB_UNLIKELY((uint32_t)_result & RB_JIT_RET_POLL)) VM_POLL_SOON(); \
    } \
} while (0)
#define VM_NATIVE_BODY() do { \
    if (RB_UNLIKELY(s->jit_mode == RB_JIT_DIRECT) && code->jit_slot < RB_JIT_REJECTED_CALLEE && VM_DIRECT() && \
        pc == code->words + (code->seed_pc >> 2) && \
        ((code->word_count - code->seed_pc) >= 4u * (RB_JIT_SF_MIN_WORK + 1u) || \
         code->jit_slot == RB_JIT_WANT_CALLEE) && \
        (code->jit_hits >= RB_JIT_HOT ? rb_jit_body_ready(s, code) : ++code->jit_hits >= RB_JIT_HOT)) { \
        uint64_t _bres = rb_jit_body(s, r); \
        uint32_t _bsteps = (uint32_t)(_bres >> 32); \
        if (_bsteps) { \
            int _crossed = _bsteps >= (uint32_t)((cd & ~3) / 4); \
            VM_NATIVE_STEPS(_bsteps); \
            if (RB_UNLIKELY((uint32_t)_bres & RB_JIT_RET_UNWOUND)) { \
                if (RB_UNLIKELY((uint32_t)_bres & RB_JIT_RET_OOM)) goto resume_oom; \
                goto resume_unwound; \
            } \
            pc = code->words + ((uint32_t)_bres & RB_JIT_RET_MASK); \
            if (RB_UNLIKELY((uint32_t)_bres & RB_JIT_RET_OOM)) { \
                VM_FLUSH_STEPS(); \
                r->pc = VM_PC_LOGICAL(); \
                return failed(s, RB_OOM); \
            } \
            if (RB_UNLIKELY(((uint32_t)_bres & RB_JIT_RET_POLL) || rb_thread_has_interrupt(s) || \
                (_crossed && (s->gc.phase != RB_GC_IDLE || s->gc.debt >= s->gc.threshold)))) \
                VM_POLL_SOON(); \
        } \
    } \
} while (0)
#else
#define VM_NATIVE_LOOP(t,back) ((void)0)
#define VM_NATIVE_BODY() ((void)0)
#define VM_JIT_BRANCH(yes) ((void)0)
#endif
#if RB_ENABLE_JIT
#define VM_BACKEDGE(t) do { \
    if ((t) < pc) { \
        if (RB_JIT_X64 && s->jit_mode) VM_NATIVE_LOOP(t,1); \
        else RB_JIT_LOOP(s, code, (uint32_t)((t) - code->words) << 2); \
        if (RB_UNLIKELY(s->gc.phase != RB_GC_IDLE || rb_gc_observed || s->gc.debt >= s->gc.threshold || rb_thread_has_interrupt(s))) \
            VM_POLL_SOON(); \
    } \
} while (0)
#else
#define VM_BACKEDGE(t) do { \
    if (RB_UNLIKELY(s->gc.phase != RB_GC_IDLE || rb_gc_observed || rb_thread_has_interrupt(s))) { \
        if ((t) < pc) VM_POLL_SOON(); \
    } \
} while (0)
#endif
#define VM_PC_LOGICAL() ((uint32_t)(pc - code->words) << 2)

#define VM_NEXT() do { \
    cd -= 4; \
    if (RB_UNLIKELY(cd < 4)) goto do_poll; \
    h = *pc++; \
    VM_DISPATCH_JUMP(); \
} while (0)

#define VM_STORE_NEXT(slot, val) do { \
    uint32_t _dst = (slot); \
    rb_value _val = (val); \
    regs[_dst] = _val; \
    if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(_val) || rb_is_symbol(_val)))) \
        vm_reg_barrier(s, r->base + _dst, _val); \
    VM_NEXT(); \
} while (0)

reload_frame: {
    rb_fiber *f = s->current;
    uint32_t end_ip, ip, direct;
    assert(f->request.receiver == RB_NIL && f->request.selector == RB_NIL &&
        f->request.block == RB_NIL && f->request.keywords == RB_UNDEF &&
        !f->request.argc && !f->request.lookup_origin);
    r = &f->frames[f->frame_count - 1];
    if (RB_UNLIKELY(r->flags & RB_F_BUILTIN)) {
        rb_step bstep;
        if (vm_run_builtin(s, limit, &bstep)) goto reload_frame;
        return bstep;
    }
    code = r->code;
    if (RB_UNLIKELY(!(code->h.flags & RB_CODE_SEALED) || !(code->flags & C_WORD_MASK)))
        return vm_exec_general(s, 0, limit);
    if (RB_LIKELY(!rb_gc_observed && s->gc.phase == RB_GC_IDLE &&
        !(s->flags & (RB_STRESS | RB_BOOT)) &&
        s->gc.debt < s->gc.threshold && !rb_thread_has_interrupt(s))) {
        s->gc.metrics.last_step = 0;
    } else if (RB_UNLIKELY(vm_poll_slow(s) != RB_OK)) {
        return raised(s);
    }
    rb_sync_quick_epoch(s);
    regs = f->values + r->base;
    end_ip = rb_code_limit(code) >> 2;
    ip = r->pc;
    if (RB_UNLIKELY(ip & 3u)) end_ip = 0;
    ip >>= 2;
    direct = (uint32_t)rb_direct_local(r);
    cd_base = RB_UNLIKELY(s->flags & RB_STRESS) ? 2 : 65;
    cd = (cd_base << 2) | (int32_t)(vm_quick_bit(s, r, code, direct) | direct);
    if (RB_UNLIKELY(ip >= end_ip)) {
        ++s->instructions;
        r->pc = ip << 2;
        return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
    }
    pc = code->words + ip;
    if (ip == (code->seed_pc >> 2)) VM_NATIVE_BODY();
    VM_NEXT();
}

enter_simple: {
    rb_fiber *f = s->current;
    r = &f->frames[f->frame_count - 1];
    code = r->code;
    if (RB_LIKELY(!rb_gc_observed && s->gc.phase == RB_GC_IDLE &&
        !(s->flags & (RB_STRESS | RB_BOOT)) &&
        s->gc.debt < s->gc.threshold && !rb_thread_has_interrupt(s))) {
        s->gc.metrics.last_step = 0;
    } else if (RB_UNLIKELY(vm_poll_slow(s) != RB_OK)) {
        return raised(s);
    }
    rb_sync_quick_epoch(s);
    regs = f->values + r->base;
    cd_base = RB_UNLIKELY(s->flags & RB_STRESS) ? 2 : 65;
    cd = (cd_base << 2) | (int32_t)(vm_quick_bit(s, r, code, 1u) | 1u);
    pc = code->words + (r->pc >> 2);
    if (RB_UNLIKELY((r->pc >> 2) >= (rb_code_limit(code) >> 2))) {
        ++s->instructions;
        return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
    }
    if ((r->pc >> 2) == (code->seed_pc >> 2)) VM_NATIVE_BODY();
    VM_NEXT();
}
#if RB_ENABLE_JIT && RB_JIT_X64
resume_oom:
    VM_FLUSH_STEPS();
    return failed(s, RB_OOM);
resume_unwound: {
    rb_fiber *f = s->current;
    r = &f->frames[f->frame_count - 1];
    code = r->code;
    regs = f->values + r->base;
    cd_base = RB_UNLIKELY(s->flags & RB_STRESS) ? 2 : 65;
    cd = (cd_base << 2) | (int32_t)(vm_quick_bit(s, r, code, 1u) | 1u);
    pc = code->words + (r->pc >> 2);
    if (RB_UNLIKELY(s->gc.phase != RB_GC_IDLE || s->gc.debt >= s->gc.threshold ||
                    rb_gc_observed || rb_thread_has_interrupt(s)))
        VM_POLL_SOON();
    VM_NEXT();
}
#endif

#if RB_QUICKEN_FIXNUM
#define VM_ENTER_FRAME(fib, nf) do { \
    if (RB_UNLIKELY(rb_gc_observed)) { VM_FLUSH_STEPS(); goto enter_simple; } \
    r = (nf); \
    code = r->code; \
    regs = (fib)->values + r->base; \
    pc = code->words + (r->pc >> 2); \
    cd = (cd & ~3) | ((code->quick_epoch == s->active_quick_epoch && r->cref == code->cref) ? 3 : 1); \
    VM_NEXT(); \
} while (0)
#define VM_ENTER_METHOD(fib, nf) do { \
    if (RB_UNLIKELY(rb_gc_observed)) { VM_FLUSH_STEPS(); goto enter_simple; } \
    r = (nf); \
    code = r->code; \
    regs = (fib)->values + r->base; \
    pc = code->words + (r->pc >> 2); \
    cd = (cd & ~3) | ((code->quick_epoch == s->active_quick_epoch) ? 3 : 1); \
    VM_NATIVE_BODY(); \
    VM_NEXT(); \
} while (0)
#define VM_ENTER_FRAME_FAST(fib, nf) do { \
    if (RB_UNLIKELY(rb_gc_observed)) { VM_FLUSH_STEPS(); goto enter_simple; } \
    r = (nf); \
    code = r->code; \
    regs = (fib)->values + r->base; \
    pc = code->words + (r->pc >> 2); \
    cd = (cd & ~3) | ((code->quick_epoch == s->active_quick_epoch && (r->flags & RB_F_FAST_RETURN)) ? 3 : 1); \
    VM_NATIVE_BODY(); \
    VM_NEXT(); \
} while (0)
#else
#define VM_ENTER_FRAME(fib, nf) do { \
    if (RB_UNLIKELY(rb_gc_observed)) { VM_FLUSH_STEPS(); goto enter_simple; } \
    r = (nf); \
    code = r->code; \
    regs = (fib)->values + r->base; \
    pc = code->words + (r->pc >> 2); \
    cd = (cd & ~3) | 1; \
    VM_NEXT(); \
} while (0)
#define VM_ENTER_METHOD(fib, nf) VM_ENTER_FRAME(fib, nf)
#define VM_ENTER_FRAME_FAST(fib, nf) VM_ENTER_FRAME(fib, nf)
#endif

do_poll:
    s->instructions += (uint64_t)(cd_base - ((cd & ~3) / 4) - 1);
    if (RB_LIKELY(!rb_gc_observed && s->gc.phase == RB_GC_IDLE &&
        !(s->flags & (RB_STRESS | RB_BOOT)) &&
        s->gc.debt < s->gc.threshold && !rb_thread_has_interrupt(s))) {
        s->gc.metrics.last_step = 0;
    } else {
        r->pc = VM_PC_LOGICAL();
        if (RB_UNLIKELY(vm_poll_slow(s) != RB_OK)) return raised(s);
    }
    rb_sync_quick_epoch(s);
    {
        uint32_t direct = (uint32_t)(cd & 1);
        cd_base = RB_UNLIKELY(s->flags & RB_STRESS) ? 2 : 65;
        cd = ((cd_base - 1) << 2) | (int32_t)(vm_quick_bit(s, r, code, direct) | direct);
    }
    if (RB_UNLIKELY((uint32_t)(pc - code->words) >= (rb_code_limit(code) >> 2))) {
        VM_FLUSH_STEPS();
        r->pc = VM_PC_LOGICAL();
        return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
    }
    h = *pc++;
    VM_DISPATCH_JUMP();

L_bad_pc:
    VM_FLUSH_STEPS();
    r->pc = (uint32_t)((pc - 1) - code->words) << 2;
    return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");

#if RB_QUICKEN_FIXNUM
L_q_fix_add:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t z;
            if (RB_LIKELY(!__builtin_add_overflow((int64_t)left, (int64_t)(right ^ UINT64_C(1)), &z))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[(h >> 8) & 255u] = (rb_value)z;
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_fix_sub:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t z;
            if (RB_LIKELY(!__builtin_sub_overflow((int64_t)left, (int64_t)(right ^ UINT64_C(1)), &z))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[(h >> 8) & 255u] = (rb_value)z;
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_fix_mul:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t z;
            if (RB_LIKELY(!__builtin_mul_overflow((int64_t)(left ^ UINT64_C(1)), rb_fixnum_get(right), &z))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[(h >> 8) & 255u] = (rb_value)z | UINT64_C(1);
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_fix_mod:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right);
            if (RB_LIKELY(y != 0)) {
                rb_value val;
                if (RB_LIKELY(((uint64_t)x | (uint64_t)y) <= UINT32_MAX))
                    val = rb_fixnum((uint32_t)x % (uint32_t)y);
                else {
                    int64_t z = x % y;
                    if (z && ((x < 0) != (y < 0))) z += y;
                    val = rb_fixnum(z);
                }
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[(h >> 8) & 255u] = val;
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_fix_div:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right);
            if (RB_LIKELY(y != 0)) {
                rb_value val;
                if (RB_LIKELY(((uint64_t)x | (uint64_t)y) <= UINT32_MAX))
                    val = rb_fixnum((uint32_t)x / (uint32_t)y);
                else {
                    int64_t z = x / y;
                    if ((x < 0) != (y < 0) && x % y) --z;
                    if (RB_UNLIKELY(!rb_fix_fits(z))) goto L_q_fallback;
                    val = rb_fixnum(z);
                }
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[(h >> 8) & 255u] = val;
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_fix_mod_pow2:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u];
        if (RB_LIKELY((left & UINT64_C(1)) && (int64_t)left >= 1)) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[(h >> 8) & 255u] = left & (uint64_t)(h >> 24);
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_fix_div_pow2:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u];
        if (RB_LIKELY((left & UINT64_C(1)) && (int64_t)left >= 1)) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[(h >> 8) & 255u] = (left >> (h >> 24)) | UINT64_C(1);
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_fix_mod_k:
    if (RB_LIKELY(VM_QUICK_OK())) {
        const rb_site_ic *ic = &code->ics[h >> 24];
        rb_value left = regs[(h >> 16) & 255u], right = regs[ic->mod_arg];
        if (RB_LIKELY(right == ic->mod_rhs && ((left & right) & UINT64_C(1)) &&
            (left >> 1) <= UINT32_MAX)) {
            uint32_t x = (uint32_t)(left >> 1);
            uint32_t rem = (uint32_t)(((__uint128_t)(ic->mod_magic * x) * ic->mod_div) >> 64);
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[(h >> 8) & 255u] = rb_fixnum(rem);
            VM_NEXT();
        }
        /* A different divisor invalidates the reciprocal, not Integer#%.
         * Keep this a quickened integer operation, including its invocation
         * count. A sibling cache refresh can have cleared ic->mod_arg. */
        uint32_t arg = ((const rb_site *)code->metadata)[h >> 24].args;
        if ((left & regs[arg]) & UINT64_C(1)) {
            h = RB_Q_FIX_MOD | (h & 0x00ffff00u) | (arg << 24);
            if (regs[arg] != ic->mod_rhs) code->words[pc - code->words - 1] = h;
            goto L_q_fix_mod;
        }
    }
    goto L_q_fallback;

L_q_fix_and:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[(h >> 8) & 255u] = left & right;
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_fix_or:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[(h >> 8) & 255u] = left | right;
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_fix_xor:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[(h >> 8) & 255u] = (left ^ right) | UINT64_C(1);
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_fix_lt_bf:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 8) & 255u], right = regs[(h >> 16) & 255u];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_FALSE);
            cd -= 4;
            VM_JIT_BRANCH((int64_t)left < (int64_t)right);
            if ((int64_t)left >= (int64_t)right) pc = code->words + (h >> 24);
            else ++pc;
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_fix_gt_bf:
    if (RB_LIKELY(VM_QUICK_OK())) {
        rb_value left = regs[(h >> 8) & 255u], right = regs[(h >> 16) & 255u];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_FALSE);
            cd -= 4;
            VM_JIT_BRANCH((int64_t)left > (int64_t)right);
            if ((int64_t)left <= (int64_t)right) pc = code->words + (h >> 24);
            else ++pc;
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_fix_lt:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u;
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int yes = (int64_t)left < (int64_t)right;
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[qa] = yes ? RB_TRUE : RB_FALSE;
            VM_JIT_BRANCH(yes);
            if (RB_LIKELY(cd >= 8)) {
                uint32_t nh = *pc, nop = nh & 255u;
                if (((nh >> 8) & 255u) == qa && (nop == OP_BRANCH_FALSE || nop == OP_BRANCH_TRUE)) {
                    cd -= 4;
                    RB_PROFILE(RB_PROF_OPCODE, nop);
                    ++pc;
                    if ((nop == OP_BRANCH_TRUE) == yes) {
                        const uint32_t *t = code->words + ((nh >> 16) & 255u);
                        VM_TAKEN_BRANCH(t);
                        pc = t;
                    }
                    VM_NEXT();
                }
                if (((nh >> 8) & 255u) == qa &&
                    (nop == OP_BRANCH_FALSE + RB_I_AD || nop == OP_BRANCH_TRUE + RB_I_AD)) {
                    nop -= RB_I_AD;
                    cd -= 4;
                    RB_PROFILE(RB_PROF_OPCODE, nop);
                    ++pc;
                    if ((nop == OP_BRANCH_TRUE) == yes) {
                        const uint32_t *t = code->words + (nh >> 16);
                        VM_TAKEN_BRANCH(t);
                        pc = t;
                    }
                    VM_NEXT();
                }
            }
            VM_NEXT();
        }
    }
    goto L_q_fallback;

#define VM_Q_CMP(label, cmp_expr) \
label: \
    if (RB_LIKELY(VM_QUICK_OK())) { \
        rb_value left = regs[(h >> 16) & 255u], right = regs[h >> 24]; \
        if (RB_LIKELY((left & right) & UINT64_C(1))) { \
            b = (uint32_t)(cmp_expr); \
            goto L_q_cmp_done; \
        } \
    } \
    goto L_q_fallback

VM_Q_CMP(L_q_fix_eq, left == right);
VM_Q_CMP(L_q_fix_le, (int64_t)left <= (int64_t)right);
VM_Q_CMP(L_q_fix_gt, (int64_t)left > (int64_t)right);
VM_Q_CMP(L_q_fix_ge, (int64_t)left >= (int64_t)right);
#undef VM_Q_CMP

L_q_cmp_done: {
    uint32_t qa = (h >> 8) & 255u;
    int yes = (int)b;
    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
    regs[qa] = yes ? RB_TRUE : RB_FALSE;
    VM_JIT_BRANCH(yes);
    if (RB_LIKELY(cd >= 8)) {
        uint32_t nh = *pc, nop = nh & 255u;
        if (((nh >> 8) & 255u) == qa && (nop == OP_BRANCH_FALSE || nop == OP_BRANCH_TRUE)) {
            cd -= 4;
            RB_PROFILE(RB_PROF_OPCODE, nop);
            ++pc;
            if ((nop == OP_BRANCH_TRUE) == yes) {
                const uint32_t *t = code->words + ((nh >> 16) & 255u);
                VM_TAKEN_BRANCH(t);
                pc = t;
            }
            VM_NEXT();
        }
        if (((nh >> 8) & 255u) == qa &&
            (nop == OP_BRANCH_FALSE + RB_I_AD || nop == OP_BRANCH_TRUE + RB_I_AD)) {
            nop -= RB_I_AD;
            cd -= 4;
            RB_PROFILE(RB_PROF_OPCODE, nop);
            ++pc;
            if ((nop == OP_BRANCH_TRUE) == yes) {
                const uint32_t *t = code->words + (nh >> 16);
                VM_TAKEN_BRANCH(t);
                pc = t;
            }
            VM_NEXT();
        }
    }
    VM_NEXT();
}

L_q_send_ruby:
    if (RB_LIKELY(VM_QUICK_OK() && code->ic_epoch == s->quick_epoch)) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        const rb_site_ic *ic = &code->ics[qc];
        rb_value recv = regs[qb];
        rb_class *k;
        if (RB_LIKELY(!(recv & 7u) && recv)) {
            const rb_header *rh = (const rb_header *)rb_heap_get(recv);
            k = RB_LIKELY(rh->type != RB_T_CLASS) ? rh->klass : rb_lookup_class(s, recv);
        } else {
            k = rb_fast_lookup_class(s, recv);
        }
        if (RB_LIKELY(k == ic->klass)) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            rb_frame *nr;
            if (sp->flags & 2u) {
#if RB_ENABLE_JIT && RB_JIT_X64
                if ((sp->flags & RB_CALL_LITERAL) && s->jit_mode == RB_JIT_DIRECT &&
                    rb_jit_call_ready(code, qc))
                    VM_NATIVE_CALL();
#endif
                r->pc = VM_PC_LOGICAL();
                nr = rb_quick_push_ruby_blk(s, r, ic, sp, recv, qa);
                if (RB_LIKELY(nr != NULL)) {
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    VM_ENTER_METHOD(s->current, nr);
                }
            } else {
#ifndef RB_PROFILE_VM
                rb_code *target = ic->target;
                uint32_t li = target->leaf_insns;
                if (li && target->quick_epoch == s->active_quick_epoch &&
                    s->next_identity != UINT64_MAX && !rb_gc_observed && cd >= (int32_t)((li + 2u) << 2)) {
                    rb_value lres = vm_exec_fix_leaf(target, regs + sp->args, sp->argc);
                    if (RB_LIKELY(lres != RB_UNDEF)) {
                        RB_JIT_METHOD(s,target);
                        ++s->next_identity;
                        cd -= (int32_t)(li << 2);
                        VM_STORE_NEXT(qa, lres);
                    }
                    /* The leaf probe is side-effect free. Recover the original
                     * send without carrying its receiver and site over the call. */
                    goto L_q_fallback;
                }
#if RB_ENABLE_JIT && RB_JIT_X64
                if (!li && s->jit_mode == RB_JIT_DIRECT && target->word_count - target->seed_pc >= 20u &&
                    rb_jit_call_ready(code, qc))
                    VM_NATIVE_CALL();
#endif
#endif
                r->pc = VM_PC_LOGICAL();
                nr = rb_quick_push_ruby_plain(s, r, ic, sp, recv, qa);
                if (RB_LIKELY(nr != NULL)) {
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    VM_ENTER_METHOD(s->current, nr);
                }
            }
        } else if (ic->klass) {
            /* After sweep a sibling site can refresh ic_epoch while this
             * slot is still empty. Let normal SEND repopulate it first. */
            rb_frame *nr;
            r->pc = VM_PC_LOGICAL();
            nr = vm_push_other_class(s, r, k, recv);
            if (RB_LIKELY(nr != NULL)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                VM_ENTER_METHOD(s->current, nr);
            }
        }
    }
    goto L_q_fallback;

L_q_send_proc:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(!(recv & 7u) && recv)) {
            rb_header *rh = rb_header_of(recv);
            if (RB_LIKELY(rh->klass == (rb_class *)rb_header_of(s->core[RB_CORE_PROC]))) {
                const rb_site *sp = &((const rb_site *)code->metadata)[qc];
                rb_frame *nr;
                r->pc = VM_PC_LOGICAL();
                nr = rb_fast_push_proc_call(s, r, (rb_proc *)rh, sp, qa);
                if (RB_LIKELY(nr != NULL)) {
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    VM_ENTER_FRAME_FAST(s->current, nr);
                }
            }
        }
    }
    goto L_q_fallback;

L_q_class_new:
    if (RB_LIKELY(VM_QUICK_OK() && code->ic_epoch == s->quick_epoch)) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        const rb_site_ic *ic = &code->ics[qc];
        rb_value recv = regs[qb];
        if (RB_LIKELY(ic->klass && recv == rb_heap_value(ic->klass))) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            int ok;
            r->pc = VM_PC_LOGICAL();
            ok = rb_quick_push_new(s, s->current, ic, r->base + sp->args, sp->argc, r->base + qa);
            if (RB_LIKELY(ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                VM_FLUSH_STEPS();
                goto enter_simple;
            }
            if (RB_UNLIKELY(ok < 0)) { VM_FLUSH_STEPS(); return failed(s, RB_OOM); }
        }
    }
    goto L_q_fallback;

L_q_arr_at:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(!(recv & 7u) && recv)) {
            rb_array *arr = (rb_array *)rb_header_of(recv);
            if (RB_LIKELY(arr->h.klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
                rb_value idx = regs[qc];
                if (RB_LIKELY(rb_is_fixnum(idx))) {
                    int64_t n = rb_fixnum_get(idx);
                    if (RB_LIKELY((uint64_t)n < arr->length)) {
                        RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                        VM_STORE_NEXT(qa, arr->items[n]);
                    }
                    if (RB_LIKELY(n >= -INT64_C(0x3fffffff) && n <= INT64_C(0x3fffffff))) {
                        if (n < 0) n += arr->length;
                        RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                        VM_STORE_NEXT(qa, (uint64_t)n < arr->length ? arr->items[n] : RB_NIL);
                    }
                }
            }
        }
    }
    goto L_q_fallback;

L_q_arr_set:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(!(recv & 7u) && recv)) {
            rb_array *arr = (rb_array *)rb_header_of(recv);
            if (RB_LIKELY(arr->h.klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
                rb_value idx = regs[qc];
                if (RB_LIKELY(rb_is_fixnum(idx) && !(arr->h.flags & RB_OBJ_FROZEN) && arr->mutation != UINT64_MAX)) {
                    int64_t n = rb_fixnum_get(idx);
                    if (RB_UNLIKELY((uint64_t)n >= arr->length)) {
                        if (n >= 0 || n < -INT64_C(0x3fffffff)) goto L_q_fallback;
                        n += arr->length;
                        if ((uint64_t)n >= arr->length) goto L_q_fallback;
                    }
                    {
                        rb_value val = regs[qc + 1];
                        if (RB_LIKELY(!rb_gc_marking(s) &&
                            ((arr->h.color & (RB_GEN_OLD | RB_GEN_REMEMBERED)) != RB_GEN_OLD))) {
                            arr->items[n] = val;
                            ++arr->mutation;
                            regs[qa] = val;
                            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                            VM_NEXT();
                        }
                        rb_gc_store_fast(s, &arr->h, &arr->items[n], val);
                        ++arr->mutation;
                        RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                        VM_STORE_NEXT(qa, val);
                    }
                }
            }
        }
    }
    goto L_q_fallback;

L_q_arr_len:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(!(recv & 7u) && recv)) {
            rb_array *arr = (rb_array *)rb_header_of(recv);
            if (RB_LIKELY(arr->h.klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[qa] = rb_fixnum(arr->length);
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_arr_empty:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(!(recv & 7u) && recv)) {
            rb_array *arr = (rb_array *)rb_header_of(recv);
            if (RB_LIKELY(arr->h.klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[qa] = arr->length ? RB_FALSE : RB_TRUE;
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_arr_pop:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(!(recv & 7u) && recv)) {
            rb_array *arr = (rb_array *)rb_header_of(recv);
            if (RB_LIKELY(arr->h.klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]) &&
                !(arr->h.flags & RB_OBJ_FROZEN) && arr->mutation != UINT64_MAX)) {
                rb_value val = RB_NIL;
                if (RB_LIKELY(arr->length != 0)) {
                    val = arr->items[--arr->length];
                    arr->items[arr->length] = RB_NIL;
                    ++arr->mutation;
                }
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                VM_STORE_NEXT(qa, val);
            }
        }
    }
    goto L_q_fallback;

L_q_arr_push:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(!(recv & 7u) && recv)) {
            rb_array *arr = (rb_array *)rb_header_of(recv);
            if (RB_LIKELY(arr->h.klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]) &&
                !(arr->h.flags & RB_OBJ_FROZEN) && arr->mutation != UINT64_MAX)) {
                const rb_site *sp = &((const rb_site *)code->metadata)[qc];
                uint32_t argc = sp->argc;
                if (RB_LIKELY(argc == 1 && arr->length < arr->capacity && !rb_gc_marking(s) &&
                    ((arr->h.color & (RB_GEN_OLD | RB_GEN_REMEMBERED)) != RB_GEN_OLD))) {
                    arr->items[arr->length++] = regs[sp->args];
                    ++arr->mutation;
                    regs[qa] = recv;
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    VM_NEXT();
                }
                if (RB_LIKELY(argc <= arr->capacity - arr->length)) {
                    uint32_t i;
                    const rb_value *av = regs + sp->args;
                    for (i = 0; i < argc; ++i)
                        rb_gc_store_fast(s, &arr->h, &arr->items[arr->length + i], av[i]);
                    arr->length += argc;
                    ++arr->mutation;
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    VM_STORE_NEXT(qa, recv);
                }
            }
        }
    }
    goto L_q_fallback;

L_q_str_bytesize:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_STRING]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[qa] = rb_fixnum(((rb_string *)rb_header_of(recv))->length);
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_str_eq:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb], other = regs[qc];
        if (RB_UNLIKELY(other == RB_NIL) && (rb_fast_flags(s) & RB_FAST_NIL_CMP)) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[qa] = (recv == RB_NIL) ? RB_TRUE : RB_FALSE;
            VM_NEXT();
        }
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_STRING]) &&
            rb_type(other, RB_T_STRING))) {
            const rb_string *ls = (const rb_string *)rb_header_of(recv);
            const rb_string *rs = (const rb_string *)rb_header_of(other);
            if (RB_LIKELY(ls->length <= 256u && rs->length <= 256u)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[qa] = rb_eql_string_fast(ls, rs) ? RB_TRUE : RB_FALSE;
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_str_add:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_STRING]))) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            rb_value val;
            int ok = rb_string_add_quick(s, recv, regs[sp->args], sp->flags, &val);
            if (RB_LIKELY(ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                if (ok == 2) VM_POLL_ALLOC();
                VM_STORE_NEXT(qa, val);
            }
            if (RB_UNLIKELY(ok < 0)) { VM_FLUSH_STEPS(); r->pc = VM_PC_LOGICAL(); return failed(s, RB_OOM); }
        } else if (rb_is_fixnum(recv) && (rb_fast_flags(s) & RB_FAST_INT_ADD)) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            rb_value right = regs[sp->args];
            if (RB_LIKELY(rb_is_fixnum(right))) {
                int64_t sum;
                if (RB_LIKELY(!__builtin_add_overflow((int64_t)recv, (int64_t)right - 1, &sum))) {
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    VM_STORE_NEXT(qa, (rb_value)sum);
                }
            }
        }
    }
    goto L_q_fallback;

L_q_rng_begin:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_RANGE]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            VM_STORE_NEXT(qa, ((rb_range *)rb_header_of(recv))->first);
        }
    }
    goto L_q_fallback;

L_q_rng_end:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_RANGE]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            VM_STORE_NEXT(qa, ((rb_range *)rb_header_of(recv))->last);
        }
    }
    goto L_q_fallback;

L_q_rng_excl:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_RANGE]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[qa] = ((rb_range *)rb_header_of(recv))->exclusive ? RB_TRUE : RB_FALSE;
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_hash_len:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_HASH]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[qa] = rb_fixnum(rb_hash_live((const rb_hash *)rb_header_of(recv)));
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_hash_key:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_HASH]))) {
            int ok = rb_hash_key_quick(s, (rb_hash *)rb_header_of(recv), regs[qc]);
            if (RB_LIKELY(ok >= 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[qa] = ok ? RB_TRUE : RB_FALSE;
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_hash_get:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_HASH]))) {
            rb_value val;
            int ok = rb_hash_get_quick(s, (rb_hash *)rb_header_of(recv), regs[qc], &val);
            if (RB_LIKELY(ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                VM_STORE_NEXT(qa, val);
            }
        }
    }
    goto L_q_fallback;

L_q_hash_set:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_HASH]))) {
            rb_value val = regs[qc + 1];
            int ok = rb_hash_set_quick(s, (rb_hash *)rb_header_of(recv), regs[qc], val);
            if (RB_LIKELY(ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                if (ok == 2) VM_POLL_ALLOC();
                VM_STORE_NEXT(qa, val);
            }
            if (RB_UNLIKELY(ok < 0)) { VM_FLUSH_STEPS(); r->pc = VM_PC_LOGICAL(); return failed(s, RB_OOM); }
        }
    }
    goto L_q_fallback;

L_q_hash_delete:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_HASH]))) {
            rb_value val;
            int ok = vm_hash_delete_quick(s, recv, &regs[qc], 0u, &val);
            if (RB_LIKELY(ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                VM_STORE_NEXT(qa, val);
            }
            if (RB_UNLIKELY(ok < 0)) { VM_FLUSH_STEPS(); r->pc = VM_PC_LOGICAL(); return failed(s, RB_OOM); }
        }
    }
    goto L_q_fallback;

L_q_int_tof:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_fixnum(recv))) {
            int64_t n = rb_fixnum_get(recv);
            if (RB_LIKELY(n >= -INT64_C(9007199254740992) && n <= INT64_C(9007199254740992))) {
                double d = (double)n;
                uint64_t bits; rb_value val;
                memcpy(&bits, &d, 8);
                if (RB_LIKELY(rb_try_flonum_bits(bits, &val))) {
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    regs[qa] = val;
                    VM_NEXT();
                }
            }
        }
    }
    goto L_q_fallback;

#define VM_Q_FLT_BIN(label, fop_expr) \
label: \
    if (RB_LIKELY(VM_QUICK_OK())) { \
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24; \
        rb_value left = regs[qb], right = regs[qc]; \
        if (RB_LIKELY(rb_is_flonum(left) && rb_is_flonum(right))) { \
            uint64_t xb = rb_flonum_bits(left), yb = rb_flonum_bits(right), zb; \
            double x, y, z; rb_value val; \
            memcpy(&x, &xb, 8); memcpy(&y, &yb, 8); \
            z = (fop_expr); \
            memcpy(&zb, &z, 8); \
            if (RB_LIKELY(rb_try_flonum_bits(zb, &val))) { \
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND); \
                regs[qa] = val; \
                VM_NEXT(); \
            } \
        } \
    } \
    goto L_q_fallback

VM_Q_FLT_BIN(L_q_flt_add, x + y);
VM_Q_FLT_BIN(L_q_flt_sub, x - y);
VM_Q_FLT_BIN(L_q_flt_mul, x * y);
#undef VM_Q_FLT_BIN

L_q_flt_abs:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_flonum(recv))) {
            uint64_t bits = rb_flonum_bits(recv) & ~RB_SIGN;
            rb_value val;
            if (RB_LIKELY(rb_try_flonum_bits(bits, &val))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[qa] = val;
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_flt_toi:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_flonum(recv))) {
            uint64_t bits = rb_flonum_bits(recv);
            if (RB_LIKELY(((bits >> 52) & 0x7ffu) < 1023u + 62u)) {
                double d;
                memcpy(&d, &bits, 8);
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                regs[qa] = rb_fixnum((int64_t)d);
                VM_NEXT();
            }
        }
    }
    goto L_q_fallback;

L_q_obj_eq:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb], other = regs[qc];
        if (RB_LIKELY((other == RB_NIL && (rb_fast_flags(s) & RB_FAST_NIL_CMP)) ||
            recv == RB_NIL || recv == RB_TRUE || recv == RB_FALSE ||
            rb_is_symbol(recv) ||
            (rb_is_fixnum(recv) && (rb_is_fixnum(other) || other == RB_NIL)))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[qa] = (recv == other) ? RB_TRUE : RB_FALSE;
            VM_NEXT();
        }
    }
    goto L_q_fallback;

L_q_obj_neq:
    if (RB_LIKELY(VM_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb], other = regs[qc];
        if (RB_LIKELY((other == RB_NIL && (rb_fast_flags(s) & RB_FAST_NIL_CMP)) ||
            recv == RB_NIL || (rb_is_fixnum(recv) && (rb_is_fixnum(other) || other == RB_NIL)))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            regs[qa] = (recv != other) ? RB_TRUE : RB_FALSE;
            VM_NEXT();
        }
    }
    goto L_q_fallback;
#endif

#if RB_QUICKEN_FIXNUM
L_q_fallback:
    r = &s->current->frames[s->current->frame_count - 1];
    regs = s->current->values + r->base;
    h = code->orig_words ? code->orig_words[(pc - 1) - code->words] : pc[-1];
#endif
L_abc_send:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u; c = h >> 24;
L_op_send: {
    rb_site site = ((const rb_site *)code->metadata)[c];
    rb_value receiver = regs[b];
    const rb_call_cache *resolved = NULL;
    uint32_t arg_off = site.args;
    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
    if (RB_UNLIKELY(!VM_DIRECT())) {
        rb_fiber *f = s->current;
        if (b < code->local_count) receiver = rb_local_get(s, f->frame_count - 1, b);
        if (site.argc && site.args < code->local_count) {
            uint32_t tmp = a < code->local_count ? code->local_count : a;
            if (site.argc != 1 || (site.flags & ~(1u | RB_TEXT_CHAIN)) || tmp >= r->nslot ||
                (a < code->local_count && tmp == b)) {
                VM_FLUSH_STEPS();
                r->pc = VM_PC_LOGICAL();
                return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid local argument");
            }
            arg_off = tmp;
            rb_register_store(s, f, r->base + tmp, rb_local_get(s, f->frame_count - 1, site.args));
        }
    }
#if RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE
    if (site.argc == 1 && !(site.flags & ~1u)) {
        rb_value right = regs[arg_off];
        if (((receiver & right) & UINT64_C(1)) && RB_LIKELY(s->gc.phase != RB_GC_SWEEP) &&
            RB_LIKELY(s->next_identity != UINT64_MAX)) {
            uint32_t index = (code->site_base + c) & (RB_CALL_CACHE_SIZE - 1);
            const rb_call_cache *cache = &s->call_cache[index];
            if (RB_LIKELY(cache->epoch == s->lookup_epoch &&
                cache->call_flags == (site.flags | RB_CACHE_SITE) &&
                cache->code == code && cache->pc == ((uint32_t)((pc - 1) - code->words) << 2) &&
                cache->cref == r->cref)) {
                unsigned fop = s->fixnum_op[index];
                if (RB_LIKELY(fop != 0)) {
                    RB_CACHE_EVENT(s, RB_CACHE_HIT);
#if RB_QUICKEN_FIXNUM
                    {
                        uint32_t cur_w = pc[-1], cur_op = cur_w & 255u;
                        if (RB_UNLIKELY(cur_op == OP_SEND || (cur_op >= RB_Q_FIX_ADD && cur_op <= RB_Q_LAST))) {
                            if (site.args <= 255u && VM_DIRECT()) {
                                if (!VM_QUICK_OK() || cur_op == OP_SEND || cur_op == RB_Q_FIX_MOD_K)
                                    cd = (cd & ~2) | (int32_t)vm_quicken_fixnum(s, r, code, pc - 1, fop, right);
                            }
                        } else if (RB_UNLIKELY(cur_op == RB_I_WIDE16) && VM_DIRECT()) {
                            if (!VM_QUICK_OK())
                                cd = (cd & ~2) | (int32_t)vm_quicken_fixnum(s, r, code, pc - 1, fop, right);
                            else {
                                uint32_t *tail = code->words + (code->word_count >> 2) + 1;
                                uint32_t at = cur_w >> 8;
                                if ((tail[at] & UINT16_MAX) == OP_SEND)
                                    tail[at] = (tail[at] & ~UINT16_MAX) | (RB_Q_FIX_ADD + fop - 1u);
                            }
                        }
                    }
#endif
                    if (fop >= RB_FOP_EQ) {
                        int yes = fixnum_compare(fop, receiver, right);
                        rb_value value = yes ? RB_TRUE : RB_FALSE;
                        ++s->next_identity;
                        RB_CACHE_EVENT(s, RB_FAST_HIT);
                        if (RB_LIKELY(VM_DIRECT() || a >= code->local_count)) regs[a] = value;
                        else rb_local_set(s, s->current->frame_count - 1, a, value);
                        if (RB_LIKELY(cd >= 8)) {
                            uint32_t nh = *pc, nop = nh & 255u, target;
                            if (((nh >> 8) & 255u) == a && (nop == OP_BRANCH_FALSE || nop == OP_BRANCH_TRUE)) {
                                target = (nh >> 16) & 255u;
                            fuse_branch:
#ifdef RB_PROFILE_VM
                                if ((pc[-1] & 255u) < RB_I_PAIR)
                                    RB_PROFILE(RB_PROF_SEND_SUCCESSOR, nop);
#endif
                                cd -= 4;
                                RB_PROFILE(RB_PROF_OPCODE, nop);
                                ++pc;
                                if ((nop == OP_BRANCH_TRUE) == yes) {
                                    const uint32_t *t = code->words + target;
                                    VM_TAKEN_BRANCH(t);
                                    pc = t;
                                }
                                VM_NEXT();
                            }
                            if (((nh >> 8) & 255u) == a &&
                                (nop == OP_BRANCH_FALSE + RB_I_AD || nop == OP_BRANCH_TRUE + RB_I_AD)) {
                                nop -= RB_I_AD; target = nh >> 16;
                                goto fuse_branch;
                            }
                            if ((nop == OP_BRANCH_FALSE + RB_I_PAIR || nop == OP_BRANCH_TRUE + RB_I_PAIR) &&
                                (code->flags & C_WIDE)) {
                                const uint32_t *tail = code->words + (code->word_count >> 2);
                                uint32_t at = nh >> 8;
                                if (at < *tail) {
                                    uint32_t p = tail[1 + at];
                                    if ((p & UINT16_MAX) == a) {
                                        nop -= RB_I_PAIR; target = p >> 16;
                                        goto fuse_branch;
                                    }
                                }
                            }
                        }
                        VM_NEXT();
                    }
                    {
                        rb_value value = fixnum_arith(fop, receiver, right);
                        if (RB_LIKELY(value != RB_UNDEF)) {
                            ++s->next_identity;
                            RB_CACHE_EVENT(s, RB_FAST_HIT);
                            if (RB_LIKELY(VM_DIRECT() || a >= code->local_count)) regs[a] = value;
                            else rb_local_set(s, s->current->frame_count - 1, a, value);
                            VM_NEXT();
                        }
                    }
                    resolved = cache;
                    RB_CACHE_EVENT(s, RB_FAST_MISS);
                }
            }
        }
    }
#endif
    r->pc = VM_PC_LOGICAL();
    {
        uint32_t base = r->base;
#if RB_CALL_CACHE_SIZE
        if (RB_LIKELY(!resolved)) {
            int fast = rb_fast_send_site(s, r, c, receiver, base + arg_off, base + a);
            if (RB_LIKELY(fast != 0)) {
                if (fast == 1) { VM_FLUSH_STEPS(); goto reload_frame; }
                if (RB_UNLIKELY(fast < 0)) { VM_FLUSH_STEPS(); return failed(s, RB_OOM); }
                if (fast == 3) VM_POLL_ALLOC();
#if RB_QUICKEN_FIXNUM
                if (RB_UNLIKELY(!VM_QUICK_OK()))
                    cd = (cd & ~2) | (int32_t)vm_quick_bit(s, r, code, (uint32_t)(cd & 1));
#endif
                VM_NEXT();
            }
        }
#endif
        VM_FLUSH_STEPS();
        /* A declined fast call may have grown the frame stack. */
        r = &s->current->frames[s->current->frame_count - 1];
        return vm_send_slow(s, s->current, r, code, a, site, receiver, base + arg_off, resolved, 0);
    }
}

L_abc_get: {
    uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_GET);
    if (RB_LIKELY(!qb)) {
        if (RB_LIKELY(VM_DIRECT())) {
            value = regs[qc];
            regs[qa] = value;
            if (RB_UNLIKELY(rb_gc_marking(s))) {
                if (rb_is_heap(value) || rb_is_symbol(value)) vm_reg_barrier(s, r->base + qa, value);
                VM_NEXT();
            }
            if (cd >= 8 && (*pc & 0x00ff00ffu) == OP_GET) {
                uint32_t nh = *pc++;
                cd -= 4;
                RB_PROFILE(RB_PROF_OPCODE, OP_GET);
                regs[(nh >> 8) & 255u] = regs[nh >> 24];
            }
            VM_NEXT();
        }
        value = rb_local_get(s, s->current->frame_count - 1, qc);
        VM_STORE_NEXT(qa, value);
    }
    if (RB_LIKELY(r->flags & RB_F_LIVE_OUTER)) {
        rb_fiber *f = s->current;
        uint32_t idx = r->outer_frame;
        const rb_frame *owner = &f->frames[idx];
        if (RB_LIKELY(qb == 1)) {
            if (RB_LIKELY(owner->flags & RB_F_LAZY_ENV)) {
                const rb_value *ovals = f->values + owner->base;
                value = ovals[qc];
                regs[qa] = value;
                if (RB_UNLIKELY(rb_gc_marking(s))) {
                    if (rb_is_heap(value) || rb_is_symbol(value)) vm_reg_barrier(s, r->base + qa, value);
                    VM_NEXT();
                }
                if (cd >= 8 && (*pc & 0x00ff00ffu) == (OP_GET | (1u << 16))) {
                    uint32_t nh = *pc++;
                    cd -= 4;
                    RB_PROFILE(RB_PROF_OPCODE, OP_GET);
                    regs[(nh >> 8) & 255u] = ovals[nh >> 24];
                }
                VM_NEXT();
            }
            value = rb_local_get(s, idx, qc);
            VM_STORE_NEXT(qa, value);
        }
        if (qb == 2) {
            if (owner->flags & RB_F_LIVE_OUTER) {
                idx = owner->outer_frame;
                owner = &f->frames[idx];
                value = RB_LIKELY(owner->flags & RB_F_LAZY_ENV) ? f->values[owner->base + qc] : rb_local_get(s, idx, qc);
                VM_STORE_NEXT(qa, value);
            }
            if (owner->env) {
                rb_env *e = (owner->flags & RB_F_LAZY_ENV) ? owner->env : owner->env->outer;
                if (RB_LIKELY(e && e->cells && e->cells[qc])) {
                    rb_upvalue *u = e->cells[qc];
                    value = u->state == RB_UV_CLOSED ? u->closed : u->owner->values[u->slot];
                    VM_STORE_NEXT(qa, value);
                }
            }
        } else if (qb == 3 && (owner->flags & RB_F_LIVE_OUTER)) {
            owner = &f->frames[owner->outer_frame];
            if (!(owner->flags & RB_F_LIVE_OUTER) && owner->env) {
                rb_env *e = (owner->flags & RB_F_LAZY_ENV) ? owner->env : owner->env->outer;
                if (RB_LIKELY(e && e->cells && e->cells[qc])) {
                    rb_upvalue *u = e->cells[qc];
                    value = u->state == RB_UV_CLOSED ? u->closed : u->owner->values[u->slot];
                    VM_STORE_NEXT(qa, value);
                }
            }
        }
    }
    value = vm_get_outer_slow(s, r, qb, qc);
    VM_STORE_NEXT(qa, value);
}
L_op_get: {
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_GET);
    if (!b) {
        value = RB_LIKELY(VM_DIRECT()) ? regs[c] : rb_local_get(s, s->current->frame_count - 1, c);
        VM_STORE_NEXT(a, value);
    }
    value = vm_get_outer_slow(s, r, b, c);
    VM_STORE_NEXT(a, value);
}

L_abc_set: {
    uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
    rb_value value = regs[qa];
    RB_PROFILE(RB_PROF_OPCODE, OP_SET);
    if (RB_LIKELY(!qb)) {
        if (RB_LIKELY(VM_DIRECT())) { VM_STORE_NEXT(qc, value); }
        rb_local_set(s, s->current->frame_count - 1, qc, value);
        VM_NEXT();
    }
    if (RB_LIKELY(qb == 1 && (r->flags & RB_F_LIVE_OUTER))) {
        rb_fiber *f = s->current;
        uint32_t idx = r->outer_frame;
        const rb_frame *owner = &f->frames[idx];
        if (RB_LIKELY(owner->flags & RB_F_LAZY_ENV)) {
            uint32_t slot = owner->base + qc;
            f->values[slot] = value;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value))))
                vm_reg_barrier(s, slot, value);
        } else rb_local_set(s, idx, qc, value);
        /* Consume a terminal assignment only when the next dispatch cannot poll. */
        if (cd >= 8 && *pc == (OP_FINISH | (qa << 8))) {
            cd -= 4;
            h = *pc++;
            goto L_abc_finish;
        }
        VM_NEXT();
    }
    vm_set_outer_slow(s, r, qb, qc, value);
    VM_NEXT();
}
L_op_set: {
    rb_value value = regs[a];
    RB_PROFILE(RB_PROF_OPCODE, OP_SET);
    if (!b) {
        if (RB_LIKELY(VM_DIRECT())) { VM_STORE_NEXT(c, value); }
        rb_local_set(s, s->current->frame_count - 1, c, value);
        VM_NEXT();
    }
    vm_set_outer_slow(s, r, b, c, value);
    VM_NEXT();
}

L_ad_bfalse:
    a = (h >> 8) & 255u; b = h >> 16;
    goto L_op_bfalse;
L_abc_bfalse:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u;
L_op_bfalse: {
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_FALSE);
    value = RB_LIKELY(VM_DIRECT() || a >= code->local_count) ? regs[a] : rb_local_get(s, s->current->frame_count - 1, a);
    if (!rb_truthy(value)) {
        const uint32_t *t = code->words + b;
        VM_TAKEN_BRANCH(t);
        pc = t;
    }
    VM_NEXT();
}

L_ad_btrue:
    a = (h >> 8) & 255u; b = h >> 16;
    goto L_op_btrue;
L_abc_btrue:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u;
L_op_btrue: {
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_TRUE);
    value = RB_LIKELY(VM_DIRECT() || a >= code->local_count) ? regs[a] : rb_local_get(s, s->current->frame_count - 1, a);
    if (rb_truthy(value)) {
        const uint32_t *t = code->words + b;
        VM_TAKEN_BRANCH(t);
        pc = t;
    }
    VM_NEXT();
}

L_ad_jump:
    b = h >> 16;
    goto L_op_jump;
L_abc_jump:
    b = (h >> 16) & 255u;
L_op_jump: {
    const uint32_t *t = code->words + b;
    RB_PROFILE(RB_PROF_OPCODE, OP_JUMP);
    VM_BACKEDGE(t);
    pc = t;
    VM_NEXT();
}

L_ad_const:
    a = (h >> 8) & 255u; b = h >> 16;
    goto L_op_const;
L_abc_const:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u;
L_op_const: {
    rb_value value = code->constants[b];
    RB_PROFILE(RB_PROF_OPCODE, OP_CONST);
    if (RB_UNLIKELY(rb_type(value, RB_T_STRING) && !(rb_header_of(value)->flags & RB_OBJ_FROZEN))) {
        value = rb_string_copy(s, (const rb_string *)rb_header_of(value));
        if (RB_UNLIKELY(value == RB_UNDEF)) { VM_FLUSH_STEPS(); r->pc = VM_PC_LOGICAL(); return failed(s, RB_OOM); }
        VM_POLL_ALLOC();
    }
    VM_STORE_NEXT(a, value);
}

L_ad_move:
    a = (h >> 8) & 255u; b = h >> 16;
    goto L_op_move;
L_abc_move:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u;
L_op_move:
    RB_PROFILE(RB_PROF_OPCODE, OP_MOVE);
    VM_STORE_NEXT(a, regs[b]);

L_abc_self:
    a = (h >> 8) & 255u;
L_op_self:
    RB_PROFILE(RB_PROF_OPCODE, OP_SELF);
    VM_STORE_NEXT(a, r->self);

L_abc_finish: {
    rb_fiber *f = s->current;
    rb_value value = regs[(h >> 8) & 255u];
    uint32_t rflags = r->flags;
    RB_PROFILE(RB_PROF_OPCODE, OP_FINISH);
    if (RB_LIKELY(f->frame_count - 1 > limit && (rflags & RB_F_FAST_EXIT))) {
        rb_frame *caller = r - 1;
        uint32_t base = r->base;
        if (RB_UNLIKELY(rflags & RB_F_CONSTRUCT)) value = r->self;
        if (RB_LIKELY(caller->flags & RB_F_FAST_RETURN)) {
            uint32_t dst = r->destination;
            rb_value *vals = f->values;
            --f->frame_count;
            assert(f->cont_count == r->unwind_base);
            if (RB_UNLIKELY(rb_gc_observed)) {
                vals[dst] = value;
                if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value))))
                    rb_gc_shade_value(s, value);
                f->value_count = base;
                VM_FLUSH_STEPS();
                goto enter_simple;
            }
            while (f->frame_count - 1 > limit && cd >= 8 &&
                   (caller->flags & (RB_F_FAST_EXIT | RB_F_CONSTRUCT)) == RB_F_FAST_EXIT &&
                   ((caller - 1)->flags & RB_F_FAST_RETURN) &&
                   caller->code->words[caller->pc >> 2] == (OP_FINISH | ((dst - caller->base) << 8))) {
                cd -= 4;
                RB_PROFILE(RB_PROF_OPCODE, OP_FINISH);
                --f->frame_count;
                base = caller->base;
                dst = caller->destination;
                --caller;
            }
            vals[dst] = value;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value))))
                rb_gc_shade_value(s, value);
            f->value_count = base;
            r = caller;
            code = caller->code;
            regs = vals + caller->base;
            pc = code->words + (caller->pc >> 2);
            cd = (cd & ~3) | (RB_LIKELY(code->quick_epoch == s->active_quick_epoch) ? 3 : 1);
            VM_NEXT();
        }
        if (RB_UNLIKELY(caller->code==(rb_code *)rb_header_of(s->core[RB_CORE_ENUM_SINK])) &&
            f->frame_count>limit+2 && rb_enum_map_advance(s,f,r,value)) {
            VM_FLUSH_STEPS();
            goto enter_simple;
        }
        if (RB_UNLIKELY((caller->flags & RB_F_BUILTIN) &&
            (rb_is_sblock(caller->block) || rb_type(caller->block, RB_T_PROC)) &&
            !(s->flags & RB_STRESS))) {
            if (RB_LIKELY(vm_iter_step(s, f, r, regs, value))) {
#if RB_ENABLE_JIT && RB_JIT_X64
                if (s->jit_mode == RB_JIT_DIRECT && VM_DIRECT()) {
                    rb_cont *cont = &f->continuations[caller->continuation];
                    if ((cont->cursor & (RB_JIT_BATCH - 1u)) == 1u) {
                        uint32_t steps = rb_jit_iter(s, r, cont);
                        if (steps) VM_NATIVE_STEPS(steps);
                    }
                }
#endif
                pc = code->words + (code->seed_pc >> 2);
                VM_NATIVE_BODY();
                VM_NEXT();
            }
        }
        --f->frame_count;
        if (RB_LIKELY(rb_direct_local(caller))) {
            f->values[r->destination] = value;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value))))
                rb_gc_shade_value(s, value);
            f->value_count = base; f->cont_count = r->unwind_base;
            if (RB_LIKELY((caller->flags & RB_F_BYTECODE) && (caller->code->h.flags & RB_CODE_SEALED) &&
                (caller->code->flags & C_WORD_MASK) && !(caller->pc & 3u))) {
                VM_ENTER_FRAME(f, caller);
            }
            if (RB_LIKELY((caller->flags & RB_F_BUILTIN) && rb_is_sblock(caller->block) &&
                !(s->flags & RB_STRESS))) {
                rb_frame *next = vm_iter_next(s, f, caller, limit);
                if (RB_LIKELY(next != NULL)) {
                    VM_ENTER_FRAME_FAST(f, next);
                }
            }
            VM_FLUSH_STEPS();
            goto reload_frame;
        }
        rb_call_store(s, f, r->destination, value);
        f->value_count = base; f->cont_count = r->unwind_base;
        VM_FLUSH_STEPS();
        goto reload_frame;
    }
    VM_FLUSH_STEPS();
    r->pc = VM_PC_LOGICAL();
    return returned(s, value);
}
L_op_finish: {
    rb_fiber *f = s->current;
    rb_value value = regs[a];
    uint32_t base = r->base;
    RB_PROFILE(RB_PROF_OPCODE, OP_FINISH);
    if (RB_UNLIKELY(f->frame_count - 1 <= limit || r->handler != RB_NO_INDEX || r->destination >= base ||
        (r->flags & ~(unsigned)(RB_F_LAMBDA | RB_F_CONSTRUCT | RB_F_CONVERT_PROC | RB_F_LIVE_OUTER |
            RB_F_FAST_EXIT | RB_F_FAST_RETURN)) != (RB_F_BYTECODE | RB_F_LAZY_ENV) ||
        f->transfer.kind != RB_X_NONE)) {
        VM_FLUSH_STEPS();
        r->pc = VM_PC_LOGICAL();
        return returned(s, value);
    }
    --f->frame_count;
    {
        rb_value res = RB_UNLIKELY(r->flags & RB_F_CONSTRUCT) ? r->self : value;
        uint32_t dst = r->destination;
        rb_frame *caller = r - 1;
        if (RB_LIKELY(rb_direct_local(caller))) {
            f->values[dst] = res;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(res) || rb_is_symbol(res))))
                rb_gc_shade_value(s, res);
            f->value_count = base; f->cont_count = r->unwind_base;
            if (RB_LIKELY((caller->flags & RB_F_BYTECODE) && (caller->code->h.flags & RB_CODE_SEALED) &&
                (caller->code->flags & C_WORD_MASK) && !(caller->pc & 3u))) {
                VM_ENTER_FRAME(f, caller);
            }
            if (RB_LIKELY((caller->flags & RB_F_BUILTIN) && rb_is_sblock(caller->block) &&
                !(s->flags & RB_STRESS))) {
                rb_frame *next = vm_iter_next(s, f, caller, limit);
                if (RB_LIKELY(next != NULL)) {
                    VM_ENTER_FRAME_FAST(f, next);
                }
            }
            VM_FLUSH_STEPS();
            goto reload_frame;
        }
        rb_call_store(s, f, dst, res);
    }
    f->value_count = base; f->cont_count = r->unwind_base;
    VM_FLUSH_STEPS();
    goto reload_frame;
}

L_abc_super: {
    int oom;
    rb_frame *nr;
    r->pc = VM_PC_LOGICAL();
    nr = vm_push_super(s, r, h, &oom);
    if (RB_LIKELY(nr != NULL)) {
        RB_PROFILE(RB_PROF_OPCODE, OP_SUPER);
        if (RB_UNLIKELY(s->gc.debt >= s->gc.threshold || s->gc.phase != RB_GC_IDLE)) {
            VM_FLUSH_STEPS();
            goto enter_simple;
        }
        VM_ENTER_METHOD(s->current, nr);
    }
    if (RB_UNLIKELY(oom)) { VM_FLUSH_STEPS(); return failed(s, RB_OOM); }
    /* A declined reserve may have relocated the stack. */
    r = &s->current->frames[s->current->frame_count - 1];
    goto L_abc_cold;
}
L_abc_yield: {
    uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
    rb_fiber *f = s->current;
    rb_site site = ((const rb_site *)code->metadata)[qb];
    uint32_t base = r->base, args;
    RB_PROFILE(RB_PROF_OPCODE, OP_YIELD);
    if (RB_LIKELY(rb_is_sblock(r->block))) {
        args = base + site.args;
        if (RB_UNLIKELY(!VM_DIRECT() && site.argc && site.args < code->local_count)) {
            args = base + qa;
            rb_register_store(s, f, args, rb_local_get(s, f->frame_count - 1, site.args));
        }
        r->pc = VM_PC_LOGICAL();
        if (RB_LIKELY(site.flags == RB_META_YIELD)) {
#if RB_ENABLE_JIT && RB_JIT_X64
            if (s->jit_mode == RB_JIT_DIRECT && s->jit && ((rb_jit_cache *)s->jit)->block_hints &&
                site.argc == 1 && VM_DIRECT()) {
                uint32_t steps = rb_jit_yield(s, r, args, base + qa);
                if (steps) {
                    VM_NATIVE_STEPS(steps);
                    VM_NEXT();
                }
            }
#endif
            rb_frame *nr = rb_fast_push_sblock(s, f, r, args, site.argc, base + qa);
            if (RB_LIKELY(nr != NULL)) VM_ENTER_FRAME_FAST(f, nr);
        }
        VM_FLUSH_STEPS();
        return vm_yield_slow(s, f, r, site, qa, args);
    }
    a = qa; b = qb;
    goto L_op_yield_proc;
}
L_ad_yield:
    a = (h >> 8) & 255u; b = h >> 16;
L_op_yield: {
    rb_fiber *f = s->current;
    rb_site site = ((const rb_site *)code->metadata)[b];
    uint32_t base = r->base, args;
    RB_PROFILE(RB_PROF_OPCODE, OP_YIELD);
    if (RB_LIKELY(rb_is_sblock(r->block))) {
        args = base + site.args;
        if (RB_UNLIKELY(!VM_DIRECT() && site.argc && site.args < code->local_count)) {
            args = base + a;
            rb_register_store(s, f, args, rb_local_get(s, f->frame_count - 1, site.args));
        }
        r->pc = VM_PC_LOGICAL();
        if (RB_LIKELY(site.flags == RB_META_YIELD)) {
            rb_frame *nr = rb_fast_push_sblock(s, f, r, args, site.argc, base + a);
            if (RB_LIKELY(nr != NULL)) VM_ENTER_FRAME_FAST(f, nr);
        }
        VM_FLUSH_STEPS();
        return vm_yield_slow(s, f, r, site, a, args);
    }
L_op_yield_proc: {
    rb_fiber *pf = s->current;
    rb_site psite = ((const rb_site *)code->metadata)[b];
    uint32_t pbase = r->base, pargs;
    if (RB_UNLIKELY(!rb_type(r->block, RB_T_PROC))) {
        VM_FLUSH_STEPS();
        r->pc = VM_PC_LOGICAL();
        return vm_error(s, RB_CORE_LOCAL_JUMP_ERROR, "no block given");
    }
    pargs = pbase + psite.args;
    if (RB_UNLIKELY(!VM_DIRECT() && psite.argc && psite.args < code->local_count)) {
        pargs = pbase + a;
        rb_register_store(s, pf, pargs, rb_local_get(s, pf->frame_count - 1, psite.args));
    }
    r->pc = VM_PC_LOGICAL();
    if (RB_LIKELY(psite.flags == RB_META_YIELD &&
        rb_fast_push_proc(s, pf, (rb_proc *)rb_header_of(r->block), pargs, psite.argc, pbase + a))) {
        VM_FLUSH_STEPS();
        goto reload_frame;
    }
    VM_FLUSH_STEPS();
    return vm_yield_slow(s, pf, r, psite, a, pargs);
}
}

L_ad_ivar_get:
    a = (h >> 8) & 255u; b = h >> 16; c = 0;
    goto L_op_ivar_get;
L_abc_ivar_get:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u; c = h >> 24;
L_op_ivar_get: {
    rb_value self = r->self, name = code->constants[b], value;
    rb_table *table = rb_is_heap(self) ? rb_header_of(self)->ivars : NULL;
    RB_PROFILE(RB_PROF_OPCODE, OP_IVAR_GET);
    if (RB_LIKELY(table && (table->h.flags & RB_TABLE_SHAPED))) {
        const rb_shape *shape = table->shape;
        if (RB_LIKELY(shape != NULL)) {
            rb_ivar_cache *ic = &s->ivar_cache[(code->site_base + b) & (RB_IVAR_CACHE_SIZE - 1)];
            if (RB_LIKELY(ic->shape == shape && ic->name == name && ic->epoch == s->shape_epoch)) {
                value = *rb_shape_slot(table, ic->slot);
            } else {
                const rb_shape *cur = shape;
                while (cur && cur->name != name) cur = cur->parent;
                if (cur) {
                    ic->shape = shape; ic->name = name; ic->slot = cur->slot; ic->epoch = s->shape_epoch;
                    value = *rb_shape_slot(table, cur->slot);
                } else value = RB_UNDEF;
            }
        } else value = RB_UNDEF;
    } else value = rb_ivar_pair_get(s, table, name);
    value = c ? (value == RB_UNDEF ? RB_FALSE : RB_TRUE) : (value == RB_UNDEF ? RB_NIL : value);
    VM_STORE_NEXT(a, value);
}

L_ad_ivar_set:
    a = (h >> 8) & 255u; b = h >> 16;
    goto L_op_ivar_set;
L_abc_ivar_set:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u;
L_op_ivar_set: {
    int res;
    RB_PROFILE(RB_PROF_OPCODE, OP_IVAR_SET);
    if (RB_LIKELY(rb_is_heap(r->self))) {
        rb_header *owner = rb_header_of(r->self);
        rb_table *table = owner->ivars;
        rb_value name = code->constants[b], *slot;
        if (RB_UNLIKELY(!table || (owner->flags & RB_OBJ_FROZEN) ||
                        owner->type == RB_T_BIGINT || owner->type == RB_T_FLOAT))
            goto L_ivar_set_slow;
#if RB_IVAR_SHAPES
        if (RB_LIKELY(table->h.flags & RB_TABLE_SHAPED)) {
            rb_shape *cur = table->shape;
            rb_ivar_set_cache *ic = &s->ivar_set_cache[(code->site_base + b) & (RB_IVAR_CACHE_SIZE - 1)];
            if (RB_UNLIKELY(ic->epoch != s->shape_epoch || ic->old_shape != cur || ic->name != name))
                goto L_ivar_set_slow;
            rb_shape *ns = ic->new_shape;
            assert(ns);
            if (RB_UNLIKELY(ns != cur)) {
                /* The same transition may target a smaller receiver. */
                if (RB_UNLIKELY(!rb_shape_fits(table, ic->slot))) goto L_ivar_set_slow;
                ++ns->references;
                if (cur) --cur->references;
                table->shape = ns;
                rb_gc_barrier_value_fast(s, &table->h, name);
            }
            slot = rb_shape_slot(table, ic->slot);
        } else
#endif
        {
            slot = rb_ivar_pair_hit(s, table, name);
            if (!slot) goto L_ivar_set_slow;
            ++table->mutation;
        }
        rb_value val = RB_LIKELY(VM_DIRECT() || a >= code->local_count) ?
            regs[a] : rb_local_get(s, s->current->frame_count - 1, a);
        rb_gc_store_fast(s, &table->h, slot, val);
        VM_NEXT();
    }
L_ivar_set_slow:
    r->pc = VM_PC_LOGICAL();
    res = vm_ivar_set_step(s, s->current, r, code, a, b);
    if (RB_UNLIKELY(res <= 0)) { VM_FLUSH_STEPS(); return failed(s, (rb_status)(-res)); }
    if (res == 2) VM_POLL_ALLOC();
    VM_NEXT();
}

L_abc_hash:
    a = (h >> 8) & 255u;
L_op_hash: {
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_HASH);
    value = rb_hash_new(s);
    if (RB_UNLIKELY(value == RB_UNDEF)) { VM_FLUSH_STEPS(); r->pc = VM_PC_LOGICAL(); return failed(s, RB_OOM); }
    VM_POLL_ALLOC();
    VM_STORE_NEXT(a, value);
}

L_ad_constant:
    a = (h >> 8) & 255u; b = h >> 16;
    goto L_op_constant;
L_abc_constant:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u;
L_op_constant:
    RB_PROFILE(RB_PROF_OPCODE, OP_CONSTANT);
#if RB_CALL_CACHE_SIZE
    {
        rb_value name = code->constants[b];
        if (RB_LIKELY(s->gc.phase != RB_GC_SWEEP)) {
            uint32_t idx = (rb_symbol_index(name) ^ (uint32_t)((uintptr_t)r->cref >> 5)) & (RB_CONST_CACHE_SIZE - 1);
            const rb_const_cache *cc = &s->const_cache[idx];
            if (RB_LIKELY(cc->epoch == s->lookup_epoch && cc->cref == r->cref && cc->name == name)) {
                VM_STORE_NEXT(a, cc->value);
            }
        }
    }
#endif
    op = OP_CONSTANT; c = 0;
    goto cold_logical;

L_abc_arg_convert: {
    uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
    RB_PROFILE(RB_PROF_OPCODE, OP_ARG_CONVERT);
    if (!qc && cd>=8 && *pc==h+(OP_ARG_CHECK-OP_ARG_CONVERT) &&
        rb_type(regs[qb],RB_T_ARRAY) && !rb_gc_observed && s->gc.phase==RB_GC_IDLE &&
        s->gc.debt<s->gc.threshold && !(s->flags&RB_STRESS)) {
        ++pc;
        cd-=4;
        RB_PROFILE(RB_PROF_OPCODE, OP_ARG_CHECK);
        regs[qa]=regs[qb];
        VM_NEXT();
    }
    if (RB_LIKELY(qc == 1 && !(s->flags & RB_STRESS) &&
        *pc == h + (OP_ARG_CHECK - OP_ARG_CONVERT) &&
        (VM_DIRECT() || qb >= code->local_count))) {
        rb_value value = regs[qb];
        if (RB_LIKELY(rb_is_sblock(value))) {
            ++pc;
            regs[qa] = value;
            VM_NEXT();
        }
        if (RB_LIKELY(value == RB_NIL || rb_type(value, RB_T_PROC))) {
            ++pc;
            VM_STORE_NEXT(qa, value);
        }
    }
    a = qa; b = qb; c = qc;
    op = OP_ARG_CONVERT;
    goto cold_logical;
}
L_op_arg_convert:
    RB_PROFILE(RB_PROF_OPCODE, OP_ARG_CONVERT);
    op = OP_ARG_CONVERT;
    goto cold_logical;

L_ad_proc:
    a = (h >> 8) & 255u; b = h >> 16; c = 0;
    goto L_op_proc;
L_abc_proc:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u; c = h >> 24;
L_op_proc:
    RB_PROFILE(RB_PROF_OPCODE, OP_PROC);
    if (RB_LIKELY(!c && !(s->flags & RB_STRESS) && a >= code->local_count && b <= 0xffffffu)) {
        uint32_t nh = *pc, nop = nh & 255u;
        if (RB_LIKELY(nop == OP_SEND || nop == RB_Q_SEND_RUBY)) {
            const rb_site *ns = &((const rb_site *)code->metadata)[nh >> 24];
            rb_value kv = code->constants[b];
            rb_fiber *f = s->current;
            if (RB_LIKELY(rb_type(kv, RB_T_CODE) &&
                (ns->flags & (2u | RB_CALL_LITERAL)) == (2u | RB_CALL_LITERAL) &&
                !(ns->flags & (RB_ARGS_PACKED | RB_ARGS_KEYWORDS)) &&
                ns->argc >= 1 && ns->args + ns->argc - 1 == a &&
                ((nh >> 16) & 255u) != a && f->frame_count <= 0xffffffu)) {
                rb_code *bcode = (rb_code *)rb_header_of(kv);
                if (RB_LIKELY((bcode->h.flags & RB_CODE_SIMPLE_PARAMETERS) && (bcode->flags & C_BLOCK))) {
                    regs[a] = rb_sblock(f->frame_count - 1, b);
                    VM_NEXT();
                }
            }
        }
    }
    op = OP_PROC;
    goto cold_logical;

L_abc_loop_enter:
    a = (h >> 8) & 255u; b = (h >> 16) & 255u;
    if (RB_LIKELY(a < code->handler_count && r->handler == code->handlers[a].next)) {
        const rb_handler *lh = &code->handlers[a];
        RB_PROFILE(RB_PROF_OPCODE, OP_LOOP_ENTER);
        regs[lh->value_slot] = RB_NIL;
        r->handler = a;
        if (RB_UNLIKELY(b)) pc = code->words + (lh->end_pc >> 2);
#if RB_ENABLE_JIT && RB_JIT_X64
        else if (s->jit_mode && s->jit) VM_NATIVE_LOOP(pc,0);
#endif
        VM_NEXT();
    }
    op = OP_LOOP_ENTER; c = h >> 24;
    goto cold_logical;

L_abc_loop_leave:
    a = (h >> 8) & 255u;
    if (RB_LIKELY(a < code->handler_count && r->handler == a)) {
        RB_PROFILE(RB_PROF_OPCODE, OP_LOOP_LEAVE);
        r->handler = code->handlers[a].next;
        VM_NEXT();
    }
    op = OP_LOOP_LEAVE; b = (h >> 16) & 255u; c = h >> 24;
    goto cold_logical;

L_pair_jump: {
    uint32_t at = h >> 8;
    const uint32_t *tail;
    uint32_t extent;
    if (RB_UNLIKELY(!(code->flags & C_WIDE))) goto L_bad_pc;
    tail = code->words + (code->word_count >> 2);
    extent = *tail++;
    if (RB_UNLIKELY(at >= extent)) goto L_bad_pc;
    RB_PROFILE(RB_PROF_OPCODE, OP_JUMP);
    {
        const uint32_t *t = code->words + (tail[at] >> 16);
        VM_BACKEDGE(t);
        pc = t;
    }
    VM_NEXT();
}

L_wide16: {
    uint32_t at = h >> 8, extent;
    const uint32_t *tail;
    if (RB_UNLIKELY(!(code->flags & C_WIDE))) goto L_bad_pc;
    tail = code->words + (code->word_count >> 2);
    extent = *tail++;
    if (RB_UNLIKELY(at >= extent || extent - at < 2)) goto L_bad_pc;
    {
        uint32_t p = tail[at], q = tail[at + 1];
        op = p & UINT16_MAX;
        a = p >> 16; b = q & UINT16_MAX; c = q >> 16;
    }
#if RB_QUICKEN_FIXNUM
    if (RB_LIKELY(op >= RB_Q_FIX_ADD && op <= RB_Q_FIX_GE)) {
        if (RB_LIKELY(VM_QUICK_OK())) {
            rb_value left = regs[b], right = regs[((const rb_site *)code->metadata)[c].args];
            if (RB_LIKELY((left & right) & UINT64_C(1))) {
                if (op == RB_Q_FIX_ADD) {
                    int64_t z;
                    if (RB_LIKELY(!__builtin_add_overflow((int64_t)left, (int64_t)(right ^ UINT64_C(1)), &z))) {
                        RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                        ++s->next_identity;
                        regs[a] = (rb_value)z;
                        VM_NEXT();
                    }
                    goto L_op_send;
                }
                if (op == RB_Q_FIX_MOD) {
                    int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right);
                    if (RB_LIKELY(y != 0)) {
                        rb_value val;
                        if (RB_LIKELY(((uint64_t)x | (uint64_t)y) <= UINT32_MAX))
                            val = rb_fixnum((uint32_t)x % (uint32_t)y);
                        else {
                            int64_t z = x % y;
                            if (z && ((x < 0) != (y < 0))) z += y;
                            val = rb_fixnum(z);
                        }
                        RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                        ++s->next_identity;
                        regs[a] = val;
                        VM_NEXT();
                    }
                    goto L_op_send;
                }
                {
                    unsigned fop = op - RB_Q_FIX_ADD + 1u;
                    if (fop >= RB_FOP_EQ) {
                        int yes = (op == RB_Q_FIX_LT) ? ((int64_t)left < (int64_t)right) : fixnum_compare(fop, left, right);
                        RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                        ++s->next_identity;
                        regs[a] = yes ? RB_TRUE : RB_FALSE;
                        if (RB_LIKELY(cd >= 8)) {
                            uint32_t nh = *pc, nop = nh & 255u;
                            if (nop == OP_BRANCH_FALSE + RB_I_PAIR || nop == OP_BRANCH_TRUE + RB_I_PAIR) {
                                uint32_t bat = nh >> 8;
                                if (RB_LIKELY(bat < extent)) {
                                    uint32_t bp = tail[bat];
                                    if ((bp & UINT16_MAX) == a) {
                                        cd -= 4;
                                        RB_PROFILE(RB_PROF_OPCODE, nop - RB_I_PAIR);
                                        ++pc;
                                        if ((nop == OP_BRANCH_TRUE + RB_I_PAIR) == yes) {
                                            const uint32_t *t = code->words + (bp >> 16);
                                            VM_TAKEN_BRANCH(t);
                                            pc = t;
                                        }
                                        VM_NEXT();
                                    }
                                }
                            }
                        }
                        VM_NEXT();
                    }
                    {
                        rb_value val = fixnum_arith(fop, left, right);
                        if (RB_LIKELY(val != RB_UNDEF)) {
                            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                            ++s->next_identity;
                            regs[a] = val;
                            VM_NEXT();
                        }
                    }
                }
            }
        }
        goto L_op_send;
    }
#endif
    if (RB_UNLIKELY(op >= OP_COUNT)) goto L_bad_pc;
    goto L_wide_dispatch;
}

L_wide: {
    uint32_t at = h >> 8, extent;
    const uint32_t *tail;
    op = h & 255u;
    if (RB_UNLIKELY(!(code->flags & C_WIDE))) goto L_bad_pc;
    tail = code->words + (code->word_count >> 2);
    extent = *tail++;
    if (RB_UNLIKELY(at >= extent)) goto L_bad_pc;
    if (op < 3 * OP_COUNT) {
        uint32_t p = tail[at];
        op -= RB_I_PAIR;
        a = p & UINT16_MAX;
        if (rb_pair_third(op)) { b = 0; c = p >> 16; }
        else { b = p >> 16; c = 0; }
    } else if (op == RB_I_WIDE32 && extent - at >= 4) {
        op = tail[at]; a = tail[at + 1]; b = tail[at + 2]; c = tail[at + 3];
        if (RB_UNLIKELY(op >= OP_COUNT)) goto L_bad_pc;
        if (op == OP_SEND) c >>= 4;
        else if (op == OP_YIELD) b >>= 4;
        else if (op >= OP_CLASS_EXT) {
            if (op == OP_JUMP || op == OP_BRANCH_FALSE || op == OP_BRANCH_TRUE) b >>= 2;
            else if (rb_b_shift(op, c)) {
                RB_PROFILE(RB_PROF_OPCODE, op);
                goto cold_logical;
            }
        }
    } else goto L_bad_pc;
L_wide_dispatch:
    switch (op) {
    case OP_SEND: goto L_op_send;
    case OP_GET: goto L_op_get;
    case OP_SET: goto L_op_set;
    case OP_BRANCH_FALSE: goto L_op_bfalse;
    case OP_BRANCH_TRUE: goto L_op_btrue;
    case OP_JUMP: goto L_op_jump;
    case OP_CONST: goto L_op_const;
    case OP_MOVE: goto L_op_move;
    case OP_SELF: goto L_op_self;
    case OP_FINISH: goto L_op_finish;
    case OP_YIELD: goto L_op_yield;
    case OP_IVAR_GET: goto L_op_ivar_get;
    case OP_IVAR_SET: goto L_op_ivar_set;
    case OP_HASH: goto L_op_hash;
    case OP_CONSTANT: goto L_op_constant;
    case OP_ARG_CONVERT: goto L_op_arg_convert;
    case OP_PROC: goto L_op_proc;
    default: goto L_op_cold;
    }
}

L_abc_key_default: {
    rb_value kw = r->keywords;
    uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
    RB_PROFILE(RB_PROF_OPCODE, OP_KEY_DEFAULT);
    if (rb_type(kw, RB_T_HASH) &&
        rb_hash_symbol_get((const rb_hash *)rb_header_of(kw), code->local_names[qa]) != RB_UNDEF)
        pc = code->words + qb;
    VM_NEXT();
}

L_abc_default:
    if (RB_LIKELY(!(code->flags & C_DECOMPOSE) && (code->h.flags & RB_CODE_SIMPLE_PARAMETERS) &&
                  r->argc == code->simple_arity)) {
        RB_PROFILE(RB_PROF_OPCODE, OP_DEFAULT);
        pc = code->words + ((h >> 16) & 255u);
        VM_NEXT();
    }
    goto L_abc_cold;

L_abc_cold:
    op = h & 255u; a = (h >> 8) & 255u; b = (h >> 16) & 255u; c = h >> 24;
    goto L_op_cold;
L_ad_cold:
    op = (h & 255u) - RB_I_AD; a = (h >> 8) & 255u; b = h >> 16; c = 0;
L_op_cold:
    RB_PROFILE(RB_PROF_OPCODE, op);
    if (op >= OP_CLASS_EXT) b <<= rb_b_shift(op, c);
cold_logical:
    VM_FLUSH_STEPS();
    r->pc = VM_PC_LOGICAL();
    {
        rb_fiber *f = s->current;
        int stay = 0;
        rb_step step = vm_cold_op(s, f, r, code, op, a, b, c, &stay);
        if (!stay) return step;
        if (stay == 2) VM_POLL_ALLOC();
        r = &f->frames[f->frame_count - 1];
        regs = f->values + r->base;
        {
            uint32_t direct = (uint32_t)rb_direct_local(r);
            cd = (cd & ~3) | (int32_t)(vm_quick_bit(s, r, code, direct) | direct);
        }
        pc = code->words + (r->pc >> 2);
        if (RB_UNLIKELY((r->pc >> 2) >= (rb_code_limit(code) >> 2))) {
            cd -= 4;
            if (cd < 4) goto do_poll;
            VM_FLUSH_STEPS();
            return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
        }
        VM_NEXT();
    }
#undef VM_ENTER_FRAME_FAST
#undef VM_ENTER_METHOD
#undef VM_ENTER_FRAME
#undef VM_STORE_NEXT
#undef VM_NEXT
#undef VM_PC_LOGICAL
#undef VM_JIT_BRANCH
#undef VM_NATIVE_BODY
#undef VM_NATIVE_LOOP
#undef VM_NATIVE_CALL
#undef VM_NATIVE_STEPS
#undef VM_TAKEN_BRANCH
#undef VM_BACKEDGE
#undef VM_POLL_ALLOC
#undef VM_POLL_SOON
#undef VM_FLUSH_STEPS
#undef VM_QUICK_OK
#undef VM_DIRECT
#undef VM_DISPATCH_JUMP
}
#else
/* Portable C11 switch fallback for compilers without computed goto (e.g. MSVC). */
static rb_step vm_run_loop(rb_state *s, uint32_t limit) {
    rb_fiber *f = s->current;
    rb_frame *r;
    rb_code *code;
    rb_value *regs;
    const uint32_t *words;
    const rb_value *constants;
    const rb_site *sites;
    uint32_t base, ip, end_ip;
    unsigned countdown;
    int direct;
reload_frame:
    assert(f->request.receiver == RB_NIL && f->request.selector == RB_NIL &&
        f->request.block == RB_NIL && f->request.keywords == RB_UNDEF &&
        !f->request.argc && !f->request.lookup_origin);
    r = &f->frames[f->frame_count - 1];
    if (r->flags & RB_F_BUILTIN) {
        ++s->instructions;
        if (RB_UNLIKELY(vm_poll_slow(s) != RB_OK)) return raised(s);
        return rb_builtin_step(s, f->frame_count - 1);
    }
    code = r->code;
    if (!(code->h.flags & RB_CODE_SEALED) || !(code->flags & C_WORD_MASK))
        return vm_exec_general(s, 0, limit);
    if (!rb_gc_observed && s->gc.phase == RB_GC_IDLE &&
        !(s->flags & (RB_STRESS | RB_BOOT)) &&
        s->gc.debt < s->gc.threshold && !rb_thread_has_interrupt(s)) {
        s->gc.metrics.last_step = 0;
    } else if (RB_UNLIKELY(vm_poll_slow(s) != RB_OK)) {
        return raised(s);
    }
    base = r->base;
    regs = f->values + base;
    words = code->words;
    constants = code->constants;
    sites = (const rb_site *)code->metadata;
    end_ip = rb_code_limit(code) >> 2;
    direct = rb_direct_local(r);
    ip = r->pc;
    if (ip & 3u) end_ip = 0;
    ip >>= 2;
    countdown = s->flags & RB_STRESS ? 2u : 65u;
dispatch:
    if (!--countdown) {
        if (!rb_gc_observed && s->gc.phase == RB_GC_IDLE &&
            !(s->flags & (RB_STRESS | RB_BOOT)) &&
            s->gc.debt < s->gc.threshold && !rb_thread_has_interrupt(s)) {
            s->gc.metrics.last_step = 0;
        } else {
            r->pc = ip << 2;
            if (RB_UNLIKELY(vm_poll_slow(s) != RB_OK)) return raised(s);
        }
        countdown = s->flags & RB_STRESS ? 1u : 64u;
    }
    ++s->instructions;
    if (ip >= end_ip) {
    bad_pc:
        r->pc = ip << 2;
        return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
    }
    {
        uint32_t h = words[ip], op = h & 255u, a, b, c;
        rb_value value;
        if (op < RB_I_AD) {
            a = (h >> 8) & 255u;
            b = (h >> 16) & 255u;
            c = h >> 24;
        } else if (op < RB_I_PAIR) {
            op -= RB_I_AD;
            a = (h >> 8) & 255u;
            b = h >> 16;
            c = 0;
        } else {
            uint32_t at = h >> 8, extent;
            const uint32_t *tail;
            if (!(code->flags & C_WIDE)) goto bad_pc;
            tail = words + end_ip;
            extent = *tail++;
            if (at >= extent) goto bad_pc;
            if (op == RB_I_WIDE16 && extent - at >= 2) {
                uint32_t p = tail[at], q = tail[at + 1];
                op = p & UINT16_MAX;
                if (op >= OP_COUNT) goto bad_pc;
                a = p >> 16; b = q & UINT16_MAX; c = q >> 16;
            } else if (op < 3 * OP_COUNT) {
                uint32_t p = tail[at];
                op -= RB_I_PAIR;
                a = p & UINT16_MAX;
                if (rb_pair_third(op)) { b = 0; c = p >> 16; }
                else { b = p >> 16; c = 0; }
            } else if (op == RB_I_WIDE32 && extent - at >= 4) {
                op = tail[at]; a = tail[at + 1]; b = tail[at + 2]; c = tail[at + 3];
                if (op >= OP_COUNT) goto bad_pc;
                if (op == OP_SEND) c >>= 4;
                else if (op == OP_YIELD) b >>= 4;
                else if (op >= OP_CLASS_EXT) {
                    if (op == OP_JUMP || op == OP_BRANCH_FALSE || op == OP_BRANCH_TRUE) b >>= 2;
                    else if (rb_b_shift(op, c)) {
                        ++ip; RB_PROFILE(RB_PROF_OPCODE, op);
                        goto cold_logical;
                    }
                }
            } else goto bad_pc;
        }
        ++ip;
        RB_PROFILE(RB_PROF_OPCODE, op);
        switch (op) {
        case OP_SEND: {
            rb_site site = sites[c];
            uint32_t args = base + site.args;
            rb_value receiver = regs[b];
            const rb_call_cache *resolved = NULL;
            if (!direct) {
                if (b < code->local_count) receiver = rb_local_get(s, f->frame_count - 1, b);
                if (site.argc && site.args < code->local_count) {
                    uint32_t tmp = a < code->local_count ? code->local_count : a;
                    if (site.argc != 1 || (site.flags & ~(1u | RB_TEXT_CHAIN)) || tmp >= r->nslot ||
                        (a < code->local_count && tmp == b)) {
                        r->pc = ip << 2;
                        return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid local argument");
                    }
                    args = base + tmp;
                    rb_register_store(s, f, args, rb_local_get(s, f->frame_count - 1, site.args));
                }
            }
#if RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE
            if (site.argc == 1 && !(site.flags & ~1u)) {
                rb_value right = f->values[args];
                if (((receiver & right) & UINT64_C(1)) && s->gc.phase != RB_GC_SWEEP &&
                    s->next_identity != UINT64_MAX) {
                    uint32_t index = (code->site_base + c) & (RB_CALL_CACHE_SIZE - 1);
                    const rb_call_cache *cache = &s->call_cache[index];
                    if (cache->epoch == s->lookup_epoch &&
                        cache->call_flags == (site.flags | RB_CACHE_SITE) &&
                        cache->code == code && cache->pc == (ip - 1) * 4 &&
                        cache->cref == r->cref) {
                        unsigned fop = s->fixnum_op[index];
                        if (fop) {
                            RB_CACHE_EVENT(s, RB_CACHE_HIT);
                            if (fop >= RB_FOP_EQ) {
                                int yes = fixnum_compare(fop, receiver, right);
                                value = yes ? RB_TRUE : RB_FALSE;
                                ++s->next_identity;
                                RB_CACHE_EVENT(s, RB_FAST_HIT);
                                if (!direct && a < code->local_count) rb_local_set(s, f->frame_count - 1, a, value);
                                else regs[a] = value;
                                if (countdown > 1 && ip < end_ip) {
                                    uint32_t nh = words[ip], nop = nh & 255u, target;
                                    if (((nh >> 8) & 255u) == a && (nop == OP_BRANCH_FALSE || nop == OP_BRANCH_TRUE)) {
                                        target = (nh >> 16) & 255u;
                                    fuse_branch:
#ifdef RB_PROFILE_VM
                                        if ((words[ip - 1] & 255u) < RB_I_PAIR)
                                            RB_PROFILE(RB_PROF_SEND_SUCCESSOR, nop);
#endif
                                        --countdown; ++s->instructions;
                                        RB_PROFILE(RB_PROF_OPCODE, nop);
                                        ++ip;
                                        if ((nop == OP_BRANCH_TRUE) == yes) {
                                            if (target < ip) { RB_JIT_LOOP(s, code, target << 2); countdown = 1; }
                                            ip = target;
                                        }
                                        goto dispatch;
                                    }
                                    if (((nh >> 8) & 255u) == a &&
                                        (nop == OP_BRANCH_FALSE + RB_I_AD || nop == OP_BRANCH_TRUE + RB_I_AD)) {
                                        nop -= RB_I_AD; target = nh >> 16;
                                        goto fuse_branch;
                                    }
                                    if ((nop == OP_BRANCH_FALSE + RB_I_PAIR || nop == OP_BRANCH_TRUE + RB_I_PAIR) &&
                                        (code->flags & C_WIDE)) {
                                        const uint32_t *tail = words + end_ip;
                                        uint32_t at = nh >> 8;
                                        if (at < *tail) {
                                            uint32_t p = tail[1 + at];
                                            if ((p & UINT16_MAX) == a) {
                                                nop -= RB_I_PAIR; target = p >> 16;
                                                goto fuse_branch;
                                            }
                                        }
                                    }
                                }
                                goto dispatch;
                            }
                            value = fixnum_arith(fop, receiver, right);
                            if (value != RB_UNDEF) {
                                ++s->next_identity;
                                RB_CACHE_EVENT(s, RB_FAST_HIT);
                                if (!direct && a < code->local_count) rb_local_set(s, f->frame_count - 1, a, value);
                                else regs[a] = value;
                                goto dispatch;
                            }
                            resolved = cache;
                            RB_CACHE_EVENT(s, RB_FAST_MISS);
                        }
                    }
                }
            }
#endif
            r->pc = ip << 2;
#if RB_CALL_CACHE_SIZE
            if (!resolved) {
                int fast = rb_fast_send_site(s, r, c, receiver, args, base + a);
                if (fast) {
                    if (fast == 1) goto reload_frame;
                    if (fast < 0) return failed(s, RB_OOM);
                    if (fast == 3) countdown = 1;
                    goto dispatch;
                }
            }
#endif
            r = &f->frames[f->frame_count - 1];
            return vm_send_slow(s, f, r, code, a, site, receiver, args, resolved, 0);
        }
        case OP_GET:
            if (!b) value = direct ? regs[c] : rb_local_get(s, f->frame_count - 1, c);
            else if (b == 1 && (r->flags & RB_F_LIVE_OUTER)) {
                rb_frame *owner = &f->frames[r->outer_frame];
                value = rb_direct_local(owner) ? f->values[owner->base + c] : rb_local_get(s, r->outer_frame, c);
            } else if (b == 1 && (r->flags & RB_F_LAZY_ENV)) {
                rb_upvalue *u = r->env->cells[c];
                assert(u);
                value = u->state == RB_UV_CLOSED ? u->closed : u->owner->values[u->slot];
            } else value = env_get(s, r, b, c);
            goto store;
        case OP_SET:
            value = regs[a];
            if (!b) {
                if (direct) { a = c; goto store; }
                rb_local_set(s, f->frame_count - 1, c, value);
            } else if (b == 1 && (r->flags & RB_F_LIVE_OUTER)) {
                rb_frame *owner = &f->frames[r->outer_frame];
                if (rb_direct_local(owner)) rb_register_store(s, f, owner->base + c, value);
                else rb_local_set(s, r->outer_frame, c, value);
            } else if (b == 1 && (r->flags & RB_F_LAZY_ENV)) {
                rb_upvalue *u = r->env->cells[c];
                assert(u);
                if (u->state == RB_UV_CLOSED) {
                    rb_gc_store_fast(s, &u->h, &u->closed, value);
                } else {
                    if (rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value)))
                        rb_gc_shade_value(s, value);
                    u->owner->values[u->slot] = value;
                }
            } else env_set(s, r, b, c, value);
            goto dispatch;
        case OP_BRANCH_FALSE:
            value = !direct && a < code->local_count ? rb_local_get(s, f->frame_count - 1, a) : regs[a];
            if (!rb_truthy(value)) {
                if (b < ip) { RB_JIT_LOOP(s, code, b << 2); countdown = 1; }
                ip = b;
            }
            goto dispatch;
        case OP_BRANCH_TRUE:
            value = !direct && a < code->local_count ? rb_local_get(s, f->frame_count - 1, a) : regs[a];
            if (rb_truthy(value)) {
                if (b < ip) { RB_JIT_LOOP(s, code, b << 2); countdown = 1; }
                ip = b;
            }
            goto dispatch;
        case OP_JUMP:
            if (b < ip) { RB_JIT_LOOP(s, code, b << 2); countdown = 1; }
            ip = b;
            goto dispatch;
        case OP_CONST:
            value = constants[b];
            if (rb_type(value, RB_T_STRING) && !(rb_header_of(value)->flags & RB_OBJ_FROZEN)) {
                r->pc = ip << 2;
                value = rb_string_copy(s, (const rb_string *)rb_header_of(value));
                if (value == RB_UNDEF) return failed(s, RB_OOM);
                countdown = 1;
            }
            goto store;
        case OP_MOVE:
            value = regs[b];
            goto store;
        case OP_SELF:
            value = r->self;
            goto store;
        case OP_FINISH:
            value = regs[a];
            if (f->frame_count - 1 <= limit || r->handler != RB_NO_INDEX || r->destination >= base ||
                (r->flags & ~(unsigned)(RB_F_LAMBDA | RB_F_CONSTRUCT | RB_F_CONVERT_PROC | RB_F_LIVE_OUTER |
                    RB_F_FAST_EXIT | RB_F_FAST_RETURN)) != (RB_F_BYTECODE | RB_F_LAZY_ENV) ||
                f->transfer.kind != RB_X_NONE) {
                r->pc = ip << 2;
                return returned(s, value);
            }
            --f->frame_count;
            {
                rb_value res = (r->flags & RB_F_CONSTRUCT) ? r->self : value;
                uint32_t dst = r->destination;
                rb_frame *caller = &f->frames[f->frame_count - 1];
                if (rb_direct_local(caller)) {
                    f->values[dst] = res;
                    if (rb_gc_marking(s) && (rb_is_heap(res) || rb_is_symbol(res)))
                        rb_gc_shade_value(s, res);
                } else rb_call_store(s, f, dst, res);
            }
            f->value_count = base; f->cont_count = r->unwind_base;
            goto reload_frame;
        case OP_YIELD: {
            rb_site site = sites[b];
            uint32_t args;
            if (rb_is_sblock(r->block)) {
                args = base + site.args;
                if (!direct && site.argc && site.args < code->local_count) {
                    args = base + a;
                    rb_register_store(s, f, args, rb_local_get(s, f->frame_count - 1, site.args));
                }
                r->pc = ip << 2;
                if (site.flags == RB_META_YIELD &&
                    rb_fast_push_sblock(s, f, r, args, site.argc, base + a))
                    goto reload_frame;
                return vm_yield_slow(s, f, r, site, a, args);
            }
            if (!rb_type(r->block, RB_T_PROC)) {
                r->pc = ip << 2;
                return vm_error(s, RB_CORE_LOCAL_JUMP_ERROR, "no block given");
            }
            args = base + site.args;
            if (!direct && site.argc && site.args < code->local_count) {
                args = base + a;
                rb_register_store(s, f, args, rb_local_get(s, f->frame_count - 1, site.args));
            }
            r->pc = ip << 2;
            if (site.flags == RB_META_YIELD &&
                rb_fast_push_proc(s, f, (rb_proc *)rb_header_of(r->block), args, site.argc, base + a))
                goto reload_frame;
            return vm_yield_slow(s, f, r, site, a, args);
        }
        case OP_IVAR_GET: {
            rb_value self = r->self, name = constants[b];
            rb_table *table = rb_is_heap(self) ? rb_header_of(self)->ivars : NULL;
            if (table && (table->h.flags & RB_TABLE_SHAPED)) {
                const rb_shape *shape = table->shape;
                if (shape) {
                    rb_ivar_cache *ic = &s->ivar_cache[(code->site_base + b) & (RB_IVAR_CACHE_SIZE - 1)];
                    if (ic->shape == shape && ic->name == name && ic->epoch == s->shape_epoch) {
                        value = *rb_shape_slot(table, ic->slot);
                    } else {
                        const rb_shape *cur = shape;
                        while (cur && cur->name != name) cur = cur->parent;
                        if (cur) {
                            ic->shape = shape; ic->name = name; ic->slot = cur->slot; ic->epoch = s->shape_epoch;
                            value = *rb_shape_slot(table, cur->slot);
                        } else value = RB_UNDEF;
                    }
                } else value = RB_UNDEF;
            } else value = rb_ivar_pair_get(s, table, name);
            value = c ? (value == RB_UNDEF ? RB_FALSE : RB_TRUE) : (value == RB_UNDEF ? RB_NIL : value);
            goto store;
        }
        case OP_IVAR_SET: {
            int res;
            r->pc = ip << 2;
            res = vm_ivar_set_step(s, f, r, code, a, b);
            if (res <= 0) return failed(s, (rb_status)(-res));
            if (res == 2) countdown = 1;
            goto dispatch;
        }
        case OP_HASH:
            r->pc = ip << 2;
            value = rb_hash_new(s);
            if (value == RB_UNDEF) return failed(s, RB_OOM);
            countdown = 1;
            goto store;
        case OP_CONSTANT: {
#if RB_CALL_CACHE_SIZE
            rb_value name = constants[b];
            if (s->gc.phase != RB_GC_SWEEP) {
                uint32_t idx = (rb_symbol_index(name) ^ (uint32_t)((uintptr_t)r->cref >> 5)) & (RB_CONST_CACHE_SIZE - 1);
                const rb_const_cache *cc = &s->const_cache[idx];
                if (cc->epoch == s->lookup_epoch && cc->cref == r->cref && cc->name == name) {
                    value = cc->value;
                    goto store;
                }
            }
#endif
            goto cold_logical;
        }
        case OP_ARG_CONVERT:
            if (c == 1 && (words[ip - 1] & 255u) < RB_I_PAIR && !(s->flags & RB_STRESS) &&
                ip < end_ip && words[ip] == (OP_ARG_CHECK | a << 8 | b << 16 | 1u << 24) &&
                (direct || b >= code->local_count)) {
                value = regs[b];
                if (value == RB_NIL || rb_type(value, RB_T_PROC) || rb_is_sblock(value)) { ++ip; goto store; }
            }
            goto cold_logical;
        case OP_PROC:
            if (!c && !(s->flags & RB_STRESS) && a >= code->local_count && b <= 0xffffffu &&
                ip < end_ip && (words[ip] & 255u) == OP_SEND) {
                uint32_t nh = words[ip];
                const rb_site *ns = &sites[nh >> 24];
                rb_value kv = constants[b];
                if (rb_type(kv, RB_T_CODE) &&
                    (ns->flags & (2u | RB_CALL_LITERAL)) == (2u | RB_CALL_LITERAL) &&
                    !(ns->flags & (RB_ARGS_PACKED | RB_ARGS_KEYWORDS)) &&
                    ns->argc >= 1 && ns->args + ns->argc - 1 == a &&
                    ((nh >> 16) & 255u) != a && f->frame_count <= 0xffffffu) {
                    rb_code *bcode = (rb_code *)rb_header_of(kv);
                    if ((bcode->h.flags & RB_CODE_SIMPLE_PARAMETERS) && (bcode->flags & C_BLOCK)) {
                        regs[a] = rb_sblock(f->frame_count - 1, b);
                        goto dispatch;
                    }
                }
            }
            goto cold_logical;
        default:
            if (op >= OP_CLASS_EXT) b <<= rb_b_shift(op, c);
        cold_logical:
            r->pc = ip << 2;
            {
                int stay = 0;
                rb_step step = vm_cold_op(s, f, r, code, op, a, b, c, &stay);
                if (!stay) return step;
                if (stay == 2) countdown = 1;
                r = &f->frames[f->frame_count - 1];
                regs = f->values + base;
                direct = rb_direct_local(r);
                ip = r->pc >> 2;
                goto dispatch;
            }
        }
    store:
        regs[a] = value;
        if (rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value)))
            rb_register_store(s, f, base + a, value);
        goto dispatch;
    }
}
#endif

static rb_step vm_exec(rb_state *s, int single, uint32_t limit) {
    return single ? vm_exec_general(s, 1, limit) : vm_run_loop(s, limit);
}

rb_step rb_vm_step(rb_state *s) {
    return vm_exec_general(s, 1, 0);
}

#include "rb_trace.inc"
rb_status rb_run(rb_state *s, uint32_t boundary, rb_value *out) {
    rb_fiber *entry_fiber = s->current;
    rb_step step = RB_STEP_DISPATCH;
    /* Entry owns a frame. Discard roots left by interrupted setup before
     * the first poll. Only a CALL or SEND can publish another request, and
     * start_call consumes it before execution resumes. Cached hits never
     * populate the packet. */
    rb_request_clear(s);
    for (;;) {
        rb_fiber *f = s->current;
        uint32_t limit = f == entry_fiber ? boundary : 0;
        if (f->frame_count <= limit) {
            rb_transfer t = f->transfer;
            rb_status status;
            if (t.kind == RB_X_RETURN || t.kind == RB_X_BREAK || t.kind == RB_X_NEXT || t.kind==RB_X_REDO) {
                if (f == entry_fiber && live_target(f, t.target)) return RB_TRANSFER;
                rb_fail(s, RB_CORE_LOCAL_JUMP_ERROR, "unexpected transfer from expired invocation");
                step = raised(s); continue;
            }
            status = t.kind == RB_X_NONE ? RB_OK :
                (t.value == s->core[RB_CORE_OOM] ? RB_OOM : RB_EXCEPTION);
            if (f != entry_fiber) {
                step = rb_fiber_complete(s, t.kind == RB_X_NONE ? RB_NIL : t.value, status);
                continue;
            }
            if (status != RB_OK) rb_root_store(s, &s->pending_error, t.value);
            clear_transfer(f);
            return status;
        }
        if (step == RB_STEP_CALL || step == RB_STEP_SEND) {
            rb_status status = start_call(s,step==RB_STEP_SEND,NULL);
            step = status == RB_OK ? RB_STEP_DISPATCH : failed(s, status);
        }
        if (step == RB_STEP_TRANSFER) {
            rb_transfer t = f->transfer;
            rb_frame r = f->frames[f->frame_count-1];
            int targeted = t.kind == RB_X_RETURN || t.kind == RB_X_METHOD_RETURN || t.kind == RB_X_BREAK || t.kind == RB_X_NEXT || t.kind==RB_X_REDO;
            int restarting=t.kind==RB_X_REDO && r.invocation==t.target.invocation;
            int looped=t.kind>=RB_X_LOOP_BREAK && t.kind<=RB_X_LOOP_RESCUE_NEXT;
            if (t.kind==RB_X_RAISE && t.value!=s->core[RB_CORE_OOM] && rb_type(t.value,RB_T_EXCEPTION)) {
                rb_exception *e=(rb_exception *)rb_header_of(t.value);
                if (e->backtrace==RB_NIL && !(e->h.flags & RB_EXC_THREAD_KILL) && !capture_trace(s,e)) {step=failed(s,RB_OOM);continue;}
            }
            if (looped && (t.target.fiber!=f->identity || t.target.invocation!=r.invocation || r.handler==RB_NO_INDEX)) {
                step=failed(s,rb_fail(s,RB_CORE_RUNTIME_ERROR,"inactive loop target")); continue;
            }
            if (targeted && !live_target(f, t.target)) {
                rb_fail(s, RB_CORE_LOCAL_JUMP_ERROR, t.kind == RB_X_BREAK ?
                        "break from expired or foreign invocation" : "unexpected return from expired invocation");
                step = raised(s); continue;
            }
            if (r.handler != RB_NO_INDEX) {
                rb_cont *u = &f->continuations[r.unwind_base+r.handler];
                rb_handler h = r.code->handlers[r.handler];
                if (h.kind==RB_H_LOOP) {
                    if (restarting && t.origin_pc==h.end_pc) {
                        f->frames[f->frame_count-1].pc=h.end_pc; clear_transfer(f); step=RB_STEP_DISPATCH;
                    } else if (looped && t.origin_pc==r.handler) {
                        if (t.kind==RB_X_LOOP_BREAK) {
                            rb_root_store(s,&f->values[r.base+h.value_slot],t.value);
                            f->frames[f->frame_count-1].handler=h.next;
                        }
                        f->frames[f->frame_count-1].pc=t.kind==RB_X_LOOP_BREAK ? h.resume_pc :
                            t.kind==RB_X_LOOP_REDO ? h.end_pc : h.start_pc;
                        clear_transfer(f); step=RB_STEP_DISPATCH;
                    } else f->frames[f->frame_count-1].handler=h.next;
                    continue;
                }
                if (u->stage == RB_REGION_BODY && t.kind == RB_X_RAISE && (h.kind & RB_H_RESCUE) &&
                    !(rb_type(t.value, RB_T_EXCEPTION) && (rb_header_of(t.value)->flags & RB_EXC_THREAD_KILL))) {
                    u->stage = RB_REGION_MATCH; u->pending = t;
                    rb_root_store(s, &u->pending.value, t.value);
                    rb_gc_store(s, &f->h, &f->handled_exception, t.value);
                    rb_root_store(s, &s->pending_error, t.value);
                    f->frames[f->frame_count-1].pc = h.entry_pc;
                    clear_transfer(f); step = RB_STEP_DISPATCH; continue;
                }
                if (t.kind == RB_X_RETRY && t.target.fiber == f->identity &&
                    t.target.invocation == r.invocation && t.origin_pc == r.handler &&
                    u->stage == RB_REGION_RESCUE) {
                    region_restore(s, &r, &h);
                    u->pending.kind = RB_X_NONE; u->pending.value = RB_NIL;
                    f->frames[f->frame_count-1].handler = h.next;
                    f->frames[f->frame_count-1].pc = h.start_pc;
                    clear_transfer(f); step = RB_STEP_DISPATCH; continue;
                }
                /* Resolve at the crossed region, in unwind order. In particular
                 * a preserved exception must not be raised inside an intervening
                 * protected body. An inner loop consumes its exit before here. */
                if (u->stage==RB_REGION_RESCUE && t.kind==RB_X_LOOP_NEXT)
                    f->transfer.kind=t.kind=RB_X_LOOP_RESCUE_NEXT;
                if (u->stage==RB_REGION_ENSURE) {
                    unsigned old=u->pending.kind;
                    if ((t.kind==RB_X_LOOP_NEXT && (old==RB_X_RAISE || old==RB_X_BREAK || old==RB_X_RETURN)) ||
                        (t.kind==RB_X_LOOP_BREAK && (old==RB_X_LOOP_NEXT || old==RB_X_METHOD_RETURN))) {
                        rb_value value=old==RB_X_METHOD_RETURN ? t.value : u->pending.value;
                        t=f->transfer=u->pending; t.value=value; rb_root_store(s,&f->transfer.value,value);
                    }
                }
                if (!(h.kind & RB_H_ENSURE) || u->stage == RB_REGION_ENSURE) {
                    region_restore(s, &r, &h);
                    if (t.kind == RB_X_RAISE) rb_root_store(s, &s->pending_error, t.value);
                    u->pending.kind = RB_X_NONE; u->pending.value = RB_NIL;
                    f->frames[f->frame_count-1].handler = h.next;
                    continue;
                }
                if (t.kind!=RB_X_RAISE && u->stage==RB_REGION_RESCUE) region_restore(s,&r,&h);
                u->kind = RB_C_ENSURE;
                u->stage = RB_REGION_ENSURE;
                u->pending = t; rb_root_store(s, &u->pending.value, t.value);
                if (t.kind == RB_X_RAISE) {
                    rb_gc_store(s, &f->h, &f->handled_exception, t.value);
                    rb_root_store(s, &s->pending_error, t.value);
                }
                f->frames[f->frame_count-1].pc = h.end_pc;
                clear_transfer(f);
                step = RB_STEP_DISPATCH; continue;
            }
            if (restarting) {
                /* Keep this activation's cells, arguments and invocation serial.
                 * Its checked body PC survives suspended or reentrant cleanup. */
                f->frames[f->frame_count-1].pc=t.origin_pc; clear_transfer(f); step=RB_STEP_DISPATCH; continue;
            }
            if (t.kind == RB_X_RETRY && t.target.invocation == r.invocation) {
                rb_fail(s, RB_CORE_LOCAL_JUMP_ERROR, "retry target is no longer active");
                step = raised(s); continue;
            }
            /* Only an unclaimed, speculative method_missing call can translate
             * NoMethodError to absence. Real methods and claimed sends unwind. */
            if (t.kind==RB_X_RAISE && (r.flags & RB_F_BUILTIN) &&
                (r.method->builtin_id==B_ARRAY_STORE || r.method->builtin_id==B_ARRAY_AT ||
                 r.method->builtin_id==B_CHECK_SPLAT || r.method->builtin_id==B_ENUM_SIZE) &&
                f->continuations[r.continuation].stage==RB_INDEX_SPECULATIVE &&
                rb_class_has(rb_class_of(s,t.value),(rb_class *)rb_header_of(s->core[RB_CORE_NO_METHOD_ERROR]))) {
                rb_root_store(s,&s->pending_error,f->values[r.base+r.argc+3]);
                f->values[r.base+r.argc] = RB_UNDEF; clear_transfer(f);
                f->continuations[r.continuation].stage=RB_INDEX_RESULT; step=RB_STEP_DISPATCH; continue;
            }
            if (RB_UNLIKELY(f->open_upvalues && !(r.flags & (RB_F_BUILTIN | RB_F_LAZY_ENV))))
                rb_close_upvalues(s, f->frame_count-1);
            /* A return crossing a code invocation is arriving control in every
             * caller, even if its destination is that caller's own serial. */
            if (t.kind==RB_X_METHOD_RETURN) f->transfer.kind=RB_X_RETURN;
            if (r.flags & RB_F_HASH_ITERATION) {
                rb_hash *h=(rb_hash *)rb_header_of(r.self);
                assert(h->iterators); --h->iterators;
            }
            f->value_count = r.base; f->cont_count = r.unwind_base; --f->frame_count;
            if (targeted && r.invocation == t.target.invocation) {
                if (r.flags & RB_F_CONSTRUCT) t.value=r.self;
                if (r.destination != RB_NO_INDEX) rb_call_store(s,f,r.destination,t.value);
                if (f->frame_count == limit) {
                    /* Keep the value in the transfer root until the child
                     * completion helper has published it in the resumer. */
                    if (f != entry_fiber) {
                        step = rb_fiber_complete(s, t.value, RB_OK); continue;
                    }
                    *out = t.value; clear_transfer(f); return RB_OK;
                }
                clear_transfer(f);
                step = RB_STEP_DISPATCH;
            } else if (f->frame_count == limit) {
                rb_status status;
                if (targeted) return RB_TRANSFER;
                status = t.value == s->core[RB_CORE_OOM] ? RB_OOM : RB_EXCEPTION;
                if (f != entry_fiber) {
                    step = rb_fiber_complete(s, t.value, status); continue;
                }
                rb_root_store(s, &s->pending_error, t.value);
                clear_transfer(f);
                return status;
            }
            continue;
        }
        step = vm_exec(s, 0, limit);
        if (step == RB_STEP_SWITCH) {
            f = s->current;
            step = f->transfer.kind == RB_X_NONE ? RB_STEP_DISPATCH : RB_STEP_TRANSFER;
        }
    }
}
