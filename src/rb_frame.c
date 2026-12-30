#include "rb_internal.h"

static rb_status reserve(rb_state *s, void **buffer, uint32_t *capacity, uint32_t need, size_t stride) {
    uint32_t cap = *capacity ? *capacity : 8;
    void *p;
    if (need <= *capacity) return RB_OK;
    while (cap < need) {
        if (cap > UINT32_MAX / 2) return RB_LIMIT;
        cap *= 2;
    }
    if ((size_t)cap > SIZE_MAX / stride) return RB_LIMIT;
    p = rb_mem(s, *buffer, (size_t)*capacity * stride, (size_t)cap * stride);
    if (!p) return RB_OOM;
    *buffer = p; *capacity = cap; ++s->stack_growths;
    return RB_OK;
}
rb_status rb_stack_reserve(rb_state *s, uint32_t values, uint32_t frames, uint32_t conts) {
    rb_fiber *f = s->current;
    rb_status status;
    void *p = f->values;
    status = reserve(s, &p, &f->value_capacity, values, sizeof(rb_value)); f->values = p;
    if (status != RB_OK) return status;
    p = f->frames;
    status = reserve(s, &p, &f->frame_capacity, frames, sizeof(rb_frame)); f->frames = p;
    if (status != RB_OK) return status;
    p = f->continuations;
    status = reserve(s, &p, &f->cont_capacity, conts, sizeof(rb_cont)); f->continuations = p;
    return status;
}
void rb_stack_trim(rb_state *s, rb_fiber *f) {
    if (f->frame_count || f->value_count || f->cont_count || f->open_upvalues) return;
    /* Dead producers never resume. Idle main stacks retain small working
     * buffers, but deep one-off calls do not determine lifetime retention. */
    if (f->value_capacity && (f->status==RB_FIBER_DEAD || f->value_capacity>256)) {
        rb_mem(s,f->values,(size_t)f->value_capacity*sizeof(*f->values),0); f->values=NULL; f->value_capacity=0;
    }
    if (f->frame_capacity && (f->status==RB_FIBER_DEAD || f->frame_capacity>16)) {
        rb_mem(s,f->frames,(size_t)f->frame_capacity*sizeof(*f->frames),0); f->frames=NULL; f->frame_capacity=0;
    }
    if (f->cont_capacity && (f->status==RB_FIBER_DEAD || f->cont_capacity>16)) {
        rb_mem(s,f->continuations,(size_t)f->cont_capacity*sizeof(*f->continuations),0); f->continuations=NULL; f->cont_capacity=0;
    }
}
rb_value rb_local_get(rb_state *s, rb_index frame, rb_index local) {
    rb_frame *f = &s->current->frames[frame];
    rb_upvalue *u = !(f->flags & RB_F_LAZY_ENV) && f->env && f->env->cells ? f->env->cells[local] : NULL;
    return u && u->state == RB_UV_CLOSED ? u->closed : s->current->values[f->base + local];
}
void rb_local_set(rb_state *s, rb_index frame, rb_index local, rb_value v) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    rb_upvalue *u = !(r->flags & RB_F_LAZY_ENV) && r->env && r->env->cells ? r->env->cells[local] : NULL;
    if (!u) rb_register_store(s, f, r->base + local, v);
    else if (u->state == RB_UV_CLOSED) rb_gc_store(s, &u->h, &u->closed, v);
    else rb_root_store(s, &f->values[r->base + local], v);
}

rb_status rb_frame_environment(rb_state *s, uint32_t frame) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    rb_env *e;
    if (r->flags & RB_F_LIVE_OUTER) {
        uint32_t outer_idx = r->outer_frame;
        rb_status st = rb_capture_environment(s, outer_idx);
        if (st != RB_OK) return st;
        f = s->current;
        r = &f->frames[frame];
        rb_gc_link(s, &f->h, (rb_header *)f->frames[outer_idx].env);
        r->env = f->frames[outer_idx].env;
        r->flags &= ~RB_F_LIVE_OUTER;
        r->call_flags = 0;
    }
    if (!(r->flags & RB_F_LAZY_ENV)) return RB_OK;
    e = (rb_env *)rb_object_new(s, RB_T_ENV, sizeof(*e), RB_CORE_COUNT);
    if (!e) return RB_OOM;
    r = &f->frames[frame];
    rb_gc_link(s, &e->h, (rb_header *)r->env); e->outer = r->env;
    rb_gc_link(s, &e->h, &r->code->h); e->code = r->code;
    e->nlocal = r->code->local_count; e->flags = r->flags & RB_F_LAMBDA;
    rb_gc_link(s, &e->h, (rb_header *)r->method); e->method = r->method;
    rb_gc_link(s, &e->h, (rb_header *)r->lookup_origin); e->lookup_origin = r->lookup_origin;
    /* Publication and mode change cannot allocate, collect or invoke callbacks. */
    rb_gc_link(s, &f->h, &e->h); r->env = e;
    r->flags &= ~(RB_F_LAZY_ENV | RB_F_FAST_EXIT | RB_F_FAST_RETURN);
    return RB_OK;
}
rb_status rb_method_environment(rb_state *s, uint32_t frame, rb_env **out) {
    rb_env *e;
    rb_status status = rb_frame_environment(s, frame);
    if (status != RB_OK) return status;
    e = s->current->frames[frame].env;
    while (e && !e->method) e = e->outer;
    *out = e; return RB_OK;
}

static rb_status cells_reserve(rb_state *s, rb_env *e) {
    rb_upvalue **cells;
    size_t bytes;
    if (e->cells || !e->nlocal) return RB_OK;
    if (sizeof(*cells) > SIZE_MAX / e->nlocal) return RB_LIMIT;
    bytes = (size_t)e->nlocal * sizeof(*cells);
    cells = rb_mem(s, NULL, 0, bytes);
    if (!cells) return RB_OOM;
    memset(cells, 0, bytes); e->cells = cells;
    return RB_OK;
}
static rb_status capture(rb_state *s, uint32_t frame, uint32_t local, rb_upvalue **out) {
    rb_fiber *f = s->current;
    rb_frame r;
    rb_env *e;
    rb_upvalue *u;
    rb_status status = rb_frame_environment(s, frame);
    if (status != RB_OK) return status;
    r = f->frames[frame]; e = r.env;
    status = cells_reserve(s, e);
    if (status != RB_OK) return status;
    if (e->cells[local]) { *out = e->cells[local]; return RB_OK; }
    u = (rb_upvalue *)rb_object_new(s, RB_T_UPVALUE, sizeof(*u), RB_CORE_COUNT);
    if (!u) return RB_OOM;
    u->closed = RB_NIL; u->invocation = r.invocation; u->slot = r.base + local;
    rb_gc_link(s, &u->h, &f->h); u->owner = f;
    rb_gc_link(s, &u->h, (rb_header *)f->open_upvalues); u->open_next = f->open_upvalues;
    rb_gc_link(s, &f->h, &u->h); f->open_upvalues = u;
    rb_gc_link(s, &e->h, &u->h); e->cells[local] = u;
    *out = u; return RB_OK;
}
rb_status rb_capture_local(rb_state *s, rb_index frame, rb_index local, rb_handle *out) {
    rb_handle_scope scope = {s, s->scope_token, 0, 0, s->scope_depth};
    rb_upvalue *u;
    rb_status status = capture(s, frame, local, &u);
    return status == RB_OK ? rb_handle_push(&scope, rb_heap_value(u), out) : status;
}
enum { RB_ENV_CAPTURED = 1u << 16 };
rb_status rb_capture_environment(rb_state *s, uint32_t frame) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    rb_env *e;
    rb_status status;
    if (!(r->flags & RB_F_LAZY_ENV) && r->env && (r->env->flags & RB_ENV_CAPTURED))
        return RB_OK;
    status = rb_frame_environment(s, frame);
    if (status != RB_OK) return status;
    for (e = s->current->frames[frame].env; e && !(e->flags & RB_ENV_CAPTURED); e = e->outer) {
        uint32_t i, owner = RB_NO_INDEX;
        f = s->current;
        if (e == f->frames[frame].env) owner = frame;
        else for (i = 0; i < f->frame_count; ++i)
            if (!(f->frames[i].flags & RB_F_LAZY_ENV) && f->frames[i].env == e) { owner = i; break; }
        if (owner == RB_NO_INDEX) continue;
        for (i = 0; i < e->nlocal; ++i) {
            rb_upvalue *u;
            status = capture(s, owner, i, &u);
            if (status != RB_OK) return status;
        }
    }
    for (e = s->current->frames[frame].env; e && !(e->flags & RB_ENV_CAPTURED); e = e->outer)
        e->flags |= RB_ENV_CAPTURED;
    return RB_OK;
}
static void close_one(rb_state *s, rb_header *owner, rb_upvalue **link) {
    rb_upvalue *u = *link;
    rb_gc_store(s, &u->h, &u->closed, u->owner->values[u->slot]);
    u->owner->values[u->slot] = RB_NIL;
    rb_gc_link(s, owner, (rb_header *)u->open_next); *link = u->open_next;
    u->open_next = NULL; u->owner = NULL; u->state = RB_UV_CLOSED;
}
static void close_invocation(rb_state *s, rb_fiber *f, uint64_t id) {
    rb_upvalue **link = &f->open_upvalues;
    rb_header *owner = &f->h;
    while (*link) {
        if ((*link)->invocation == id) close_one(s, owner, link);
        else { owner = &(*link)->h; link = &(*link)->open_next; }
    }
}
void rb_close_upvalues(rb_state *s, rb_index frame) {
    close_invocation(s, s->current, s->current->frames[frame].invocation);
}
rb_status rb_bind_value(rb_state *s, uint32_t frame, rb_value *out) {
    rb_binding *b;
    rb_table *locals;
    rb_env *e;
    rb_frame r;
    rb_status status = rb_capture_environment(s, frame);
    if (status != RB_OK) return status;
    r = s->current->frames[frame];
    for (e = r.env; e; e = e->outer) {
        uint32_t i;
        if (e->cells) for (i = 0; i < e->nlocal; ++i) {
            rb_upvalue *u = e->cells[i];
            if (u && u->state == RB_UV_OPEN) close_invocation(s, u->owner, u->invocation);
        }
    }
    b = (rb_binding *)rb_object_new(s, RB_T_BINDING, sizeof(*b), RB_CORE_BINDING);
    if (!b) return RB_OOM;
    b->self = b->block = RB_NIL;
    r = s->current->frames[frame];
    if (rb_is_sblock(r.block)) {
        rb_value real_block;
        status = rb_materialize_sblock(s, s->current, r.block, r.break_home, &real_block);
        if (status != RB_OK) return status;
        rb_gc_store(s, &s->current->h, &s->current->frames[frame].block, real_block);
        r = s->current->frames[frame];
    }
    rb_gc_link(s, &b->h, (rb_header *)r.env); b->env = r.env;
    rb_gc_link(s, &b->h, (rb_header *)r.cref); b->cref = r.cref;
    rb_gc_store(s, &b->h, &b->self, r.self); rb_gc_store(s, &b->h, &b->block, r.block);
    b->return_home = r.return_home; b->break_home = r.break_home;
    locals = rb_table_new(s,RB_TABLE_PAIRS);
    if (!locals) return RB_OOM;
    rb_gc_link(s, &b->h, &locals->h); b->dynamic_locals = locals;
    *out = rb_heap_value(b);
    return RB_OK;
}
rb_status rb_materialize_binding(rb_state *s, rb_index frame, rb_handle *out) {
    rb_value v;
    rb_status status = rb_bind_value(s, frame, &v);
    rb_handle_scope scope = {s, s->scope_token, 0, 0, s->scope_depth};
    return status == RB_OK ? rb_handle_push(&scope, v, out) : status;
}

/* Prepare every new cell and all table storage before exposing new Binding names.
   A failed invocation may leave spare capacity, but no partial name mapping. */
static rb_status binding_cells(rb_state *s, rb_env *e, rb_binding *binding) {
    rb_table *t = binding->dynamic_locals;
    uint32_t i, prefix=0, added = 0, need;
    rb_status status;
    /* Compiled snapshots begin in table order. Attach the matching prefix in
     * linear time; independently supplied code still resolves each name. */
    while (prefix<e->nlocal && prefix<t->used && t->pairs[prefix].key==e->code->local_names[prefix]) ++prefix;
    for (i = prefix; i < e->nlocal; ++i)
        if (rb_table_get(t, e->code->local_names[i]) == RB_UNDEF) ++added;
    if (added > UINT32_MAX - t->used || added > UINT64_MAX - binding->names_version) return RB_LIMIT;
    need = t->used + added;
    status = cells_reserve(s, e);
    if (status != RB_OK) return status;
    status=rb_pairs_reserve(s,t,need); if (status!=RB_OK) return status;
    for (i = 0; i < e->nlocal; ++i) {
        rb_value v = i<prefix ? t->pairs[i].value : rb_table_get(t, e->code->local_names[i]);
        rb_upvalue *u;
        if (v == RB_UNDEF) {
            u = (rb_upvalue *)rb_object_new(s, RB_T_UPVALUE, sizeof(*u), RB_CORE_COUNT);
            if (!u) return RB_OOM;
            u->state = RB_UV_CLOSED; u->closed = RB_NIL;
        } else u = (rb_upvalue *)rb_header_of(v);
        rb_gc_link(s, &e->h, &u->h); e->cells[i] = u;
    }
    for (i = prefix; i < e->nlocal; ++i) if (rb_table_get(t, e->code->local_names[i]) == RB_UNDEF) {
        status = rb_table_set(s, t, e->code->local_names[i], rb_heap_value(e->cells[i]));
        if (status != RB_OK) return status;
        ++binding->names_version;
    }
    return RB_OK;
}

static rb_status push_code(rb_state *s, rb_code *code, rb_env *outer, rb_binding *binding,
                       rb_value self, rb_target home, uint32_t argc, uint32_t args,
                       uint32_t destination, unsigned flags, rb_value keywords) {
    rb_fiber *f = s->current;
    rb_frame *r;
    rb_env *e = outer;
    rb_cref *cref = binding ? binding->cref : code->cref;
    rb_status status;
    rb_parameters params;
    uint32_t i, effective=argc, slots = code->register_count, conts = code->unwind_reserve;
    unsigned kind = code->flags & (C_METHOD | C_PROC | C_CLASS);
    int lazy = !binding && !(code->flags & C_RAW_ARGS) && (kind == C_METHOD || kind == C_PROC);
    if (keywords!=RB_UNDEF && keywords!=RB_NIL && !rb_type(keywords,RB_T_HASH))
        return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid keyword transport");
    status=rb_parameters_read(s,code,&params); if (status!=RB_OK) return status;
    if (!rb_accepts_keywords(&params) && rb_keyword_count(keywords)) {
        if (effective==UINT32_MAX) return RB_LIMIT;
        ++effective;
    }
    if (code->flags & C_RAW_ARGS) { if (effective > UINT32_MAX - 4u) return RB_LIMIT; slots=effective+4u; }
    if (slots > UINT32_MAX - f->value_count || conts > UINT32_MAX - f->cont_count ||
        f->frame_count == UINT32_MAX || s->next_identity == UINT64_MAX) return RB_LIMIT;
    if (((code->flags & C_METHOD) || (flags & RB_F_LAMBDA)) && (effective<params.pre+params.post ||
        (params.rest==RB_NO_INDEX && effective>params.pre+params.optional+params.post)))
        return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    status = rb_stack_reserve(s, f->value_count + slots, f->frame_count + 1, f->cont_count + conts);
    if (status != RB_OK) return status;
    if (!lazy) {
        e = (rb_env *)rb_object_new(s, RB_T_ENV, sizeof(*e), RB_CORE_COUNT);
        if (!e) return RB_OOM;
        rb_gc_link(s, &e->h, (rb_header *)outer); e->outer = outer;
        rb_gc_link(s, &e->h, &code->h); e->code = code;
        e->nlocal = code->local_count; e->flags=flags | (binding && binding->env ? binding->env->flags & RB_F_LAMBDA : 0);
        if (binding && (status = binding_cells(s, e, binding)) != RB_OK) return status;
    }
    r = &f->frames[f->frame_count]; memset(r, 0, sizeof(*r));
    r->invocation = ++s->next_identity; r->previous = f->frame_count ? f->frame_count - 1 : RB_NO_INDEX;
    r->base = f->value_count; r->nslot = slots; r->destination = destination;
    r->arg_base = r->base; r->argc = argc;
    r->unwind_base = f->cont_count; r->continuation = r->handler = RB_NO_INDEX;
    r->self = r->block = RB_NIL; r->keywords = RB_UNDEF;
    r->flags = RB_F_BYTECODE | flags | (lazy ? RB_F_LAZY_ENV : 0);
    if (lazy && (code->h.flags & RB_CODE_SEALED) && (code->flags & C_WORD_MASK)) {
        if (!code->unwind_reserve && destination < r->base) r->flags |= RB_F_FAST_EXIT;
        if (cref == code->cref) r->flags |= RB_F_FAST_RETURN;
    }
    rb_gc_link(s, &f->h, &code->h); r->code = code;
    rb_gc_link(s, &f->h, (rb_header *)e); r->env = e;
    rb_gc_link(s, &f->h, (rb_header *)cref); r->cref = cref;
    rb_gc_store(s, &f->h, &r->self, self);
    rb_gc_store(s, &f->h, &r->keywords, keywords);
    if (binding) {
        rb_gc_store(s, &f->h, &r->block, binding->block);
        r->break_home = binding->break_home;
    }
    r->return_home.fiber = f->identity; r->return_home.invocation = r->invocation;
    if (home.invocation) r->return_home = home;
    for (i = 0; i < slots; ++i) f->values[f->value_count + i] = RB_NIL;
    for (i = 0; i < conts; ++i) {
        rb_cont *c = &f->continuations[f->cont_count + i];
        memset(c, 0, sizeof(*c)); c->pending.value = RB_NIL; c->owner_frame = f->frame_count;
    }
    f->value_count += slots; f->cont_count += conts; ++f->frame_count;
    if (code->flags & C_RAW_ARGS) {
        for (i=0;i<effective;++i) rb_root_store(s,&f->values[r->base+i],i==argc ? keywords : f->values[args+i]);
        r->argc=effective;
    } else {
        status=rb_assign_arguments(s,f->frame_count-1,args,argc,&params);
        if (status!=RB_OK) {
            /* Argument binding runs without callbacks: no cells can escape a
             * failed preparation, including direct public rb_call entry. */
            f->value_count=r->base; f->cont_count=r->unwind_base; --f->frame_count;
            return status;
        }
        if (RB_LIKELY(!(s->flags & RB_STRESS) && code->seed_pc && code->init_regs &&
                      !binding && !(code->flags & (C_BLOCK | C_DECOMPOSE)) &&
                      (code->h.flags & RB_CODE_SEALED) &&
                      ((code->h.flags & RB_CODE_SIMPLE_PARAMETERS) ||
                       (code->simple_arity & RB_SIMPLE_KW_FLAG)))) {
            rb_value *dst = f->values + r->base;
            for (i = code->local_count; i < slots; ++i) dst[i] = code->init_regs[i];
            if (code->seed_self) {
                dst[code->seed_self - 1] = self;
                if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(self) || rb_is_symbol(self))))
                    rb_register_store(s, f, r->base + code->seed_self - 1, self);
            }
            r->pc = code->seed_pc;
        }
    }
    RB_PROFILE(RB_PROF_FRAME,kind);
    if (kind == C_METHOD) RB_JIT_METHOD(s,code);
    return RB_OK;
}

/* Callers have validated the indexed argument window and the sealed
 * signature. The two windows cannot overlap. No poll or allocation until
 * the new frame, including the caller-specific fields, is published. */
static RB_NOINLINE void simple_frame_init_cold(rb_state *s, rb_code *code, rb_frame *r,
                                               rb_value *dst, uint32_t argc, uint32_t nslot) {
    rb_value *p = dst + argc, *end = dst + nslot;
    uint32_t i;
    while (p + 4 <= end) {
        p[0] = RB_NIL; p[1] = RB_NIL; p[2] = RB_NIL; p[3] = RB_NIL;
        p += 4;
    }
    while (p < end) *p++ = RB_NIL;
    r->pc = 0;
    if (RB_LIKELY(!(s->flags & RB_STRESS))) {
        uint32_t sc = code->seed_count;
        if (sc) {
            const uint32_t *w = code->words;
            const rb_value *k = code->constants;
            for (i = code->seed_start; i < sc; ++i) {
                uint32_t h = w[i];
                dst[(h >> 8) & 255u] = k[h >> 16];
            }
            r->pc = sc * 4;
        }
    }
}

static RB_ALWAYS_INLINE rb_frame *simple_frame_at(rb_state *s, rb_fiber *f, rb_frame *r, rb_code *code,
                              uint32_t args, uint32_t argc, uint32_t destination) {
    uint32_t base=f->value_count, nslot=code->register_count;
    rb_value *dst;
    const rb_value *src;
    if (RB_UNLIKELY(s->next_identity==UINT64_MAX ||
        f->frame_count==f->frame_capacity || nslot>f->value_capacity-base)) return NULL;
    if (!r) r=&f->frames[f->frame_count];
    /* Each publisher fills its own context and homes before the slot
     * becomes visible. Do not clear the entire frame just to rewrite it. */
    r->invocation=++s->next_identity;
    r->previous=f->frame_count-1;
    r->code=code;
    r->base=r->arg_base=base;
    r->nslot=nslot;
    r->argc=argc;
    r->destination=destination;
    r->unwind_base=f->cont_count;
    r->handler=r->continuation=RB_NO_INDEX;
    r->flags=RB_F_BYTECODE|RB_F_LAZY_ENV|(destination<base ? RB_F_FAST_EXIT : 0u);
    r->keywords=RB_UNDEF;
    dst=f->values+base;
    src=f->values+args;
    if (RB_LIKELY(argc<=4)) {
        if (RB_LIKELY(argc)) {
            dst[0]=src[0];
            if (argc>1) {
                dst[1]=src[1];
                if (argc>2) {
                    dst[2]=src[2];
                    if (argc>3) dst[3]=src[3];
                }
            }
        }
    } else {
        memcpy(dst,src,(size_t)argc*sizeof(rb_value));
    }
    /* Sealing checked the prefix. Redo and stress still dispatch the loads. */
    if (RB_LIKELY(!(s->flags&RB_STRESS) && code->init_regs && nslot+3u<=f->value_capacity-base)) {
        rb_value * restrict p=dst+argc;
        const rb_value * restrict q=code->init_regs+argc;
        const rb_value *end=dst+nslot;
        while (p<end) {
            memcpy(p,q,32);
            p+=4; q+=4;
        }
        r->pc=(uint32_t)code->seed_count<<2;
    } else {
        simple_frame_init_cold(s,code,r,dst,argc,nslot);
    }
    return r;
}
static RB_ALWAYS_INLINE rb_frame *simple_frame(rb_state *s, rb_fiber *f, rb_code *code,
                              uint32_t args, uint32_t argc, uint32_t destination) {
    return simple_frame_at(s,f,NULL,code,args,argc,destination);
}

static RB_NOINLINE void publish_frame_mark(rb_state *s, rb_fiber *f, rb_frame *r) {
    uint32_t i;
    if (f->h.epoch==s->gc.epoch) {
        uint8_t epoch=s->gc.epoch;
        rb_header *h;
        h=&r->code->h; if (h->epoch!=epoch) rb_gc_shade(s,h);
        h=(rb_header *)r->env; if (h && h->epoch!=epoch) rb_gc_shade(s,h);
        h=(rb_header *)r->cref; if (h && h->epoch!=epoch) rb_gc_shade(s,h);
        h=(rb_header *)r->method; if (h && h->epoch!=epoch) rb_gc_shade(s,h);
        h=(rb_header *)r->lookup_origin; if (h && h->epoch!=epoch) rb_gc_shade(s,h);
        if (rb_is_heap(r->self)) { h=rb_header_of(r->self); if (h->epoch!=epoch) rb_gc_shade(s,h); }
        else if (rb_is_symbol(r->self)) rb_gc_shade_value(s,r->self);
        if (rb_is_heap(r->block)) { h=rb_header_of(r->block); if (h->epoch!=epoch) rb_gc_shade(s,h); }
        else if (rb_is_symbol(r->block)) rb_gc_shade_value(s,r->block);
        if (rb_is_heap(r->keywords)) { h=rb_header_of(r->keywords); if (h->epoch!=epoch) rb_gc_shade(s,h); }
    }
    /* A trailing &block slot holds the already shaded block or nil.
     * Keyword frames also populate local keyword slots before publishing. */
    uint32_t limit = (r->code->simple_arity & RB_SIMPLE_KW_FLAG) ? r->code->local_count : r->argc;
    for (i=0;i<limit;++i) {
        rb_value v=f->values[r->base+i];
        if (rb_is_heap(v) || rb_is_symbol(v)) rb_register_store(s,f,r->base+i,v);
    }
}

static RB_NOINLINE rb_frame *publish_frame_mark_ret(rb_state *s, rb_fiber *f, rb_frame *r) {
    publish_frame_mark(s,f,r);
    return r;
}

static RB_ALWAYS_INLINE void publish_frame(rb_state *s, rb_fiber *f, rb_frame *r) {
    /* Constructors only know self here. The frame's self barrier below
     * shades both copies. Stress and redo execute the explicit SELF. */
    if (r->pc && r->code->seed_self) {
        f->values[r->base+r->code->seed_self-1]=r->self;
        r->pc+=4;
    }
    f->value_count+=r->nslot;
    ++f->frame_count;
    RB_PROFILE(RB_PROF_FRAME,r->code->flags & (C_METHOD|C_PROC));
    RB_PROFILE(RB_PROF_FAST_FRAME,(r->code->flags&C_PROC)!=0);
    if (RB_UNLIKELY(rb_gc_marking(s))) publish_frame_mark(s,f,r);
}

static RB_ALWAYS_INLINE uint32_t simple_arity(const rb_code *code) {
    return code->simple_arity;
}

static RB_ALWAYS_INLINE rb_frame *simple_proc(rb_state *s, rb_fiber *f, rb_proc *proc, uint32_t args,
                       uint32_t argc, uint32_t destination, int extra_id) {
    rb_code *code=proc->code;
    rb_frame *r;
    uint32_t positional;
    if (RB_UNLIKELY(s->gc.phase==RB_GC_SWEEP || !code || !(code->h.flags&RB_CODE_SIMPLE_PARAMETERS))) return NULL;
    if (extra_id && RB_UNLIKELY(s->next_identity>=UINT64_MAX-1)) return NULL;
    positional=simple_arity(code);
    if (proc->flags&RB_PROC_LAMBDA) {
        if (RB_UNLIKELY(argc!=positional)) return NULL;
    } else {
        if (RB_UNLIKELY(argc==1 && positional>1)) return NULL;
        if (argc>positional) argc=positional;
    }
    r=simple_frame(s,f,code,args,argc,destination);
    if (RB_UNLIKELY(!r)) return NULL;
    if (extra_id) r->invocation=++s->next_identity;
    r->env=proc->env;
    r->cref=proc->cref;
    if (proc->cref==code->cref) r->flags|=RB_F_FAST_RETURN;
    r->method=NULL; r->lookup_origin=NULL; r->call_flags=0;
    r->self=proc->self;
    r->block=proc->block;
    if (proc->flags&RB_PROC_LAMBDA) {
        r->flags|=RB_F_LAMBDA;
        r->return_home.fiber=f->identity;
        r->return_home.invocation=r->invocation;
        r->break_home=r->return_home;
    } else {
        r->return_home=proc->return_home;
        r->break_home=proc->break_home;
    }
    publish_frame(s,f,r);
    return r;
}

int rb_fast_push_proc(rb_state *s, rb_fiber *f, rb_proc *proc, uint32_t args,
                      uint32_t argc, uint32_t destination) {
    return simple_proc(s,f,proc,args,argc,destination,0)!=NULL;
}

static RB_NOINLINE rb_frame *rb_fast_push_proc_call_cold(rb_state *s, rb_frame *caller, rb_proc *proc,
                                                         const rb_site *sp, uint32_t qa) {
    rb_fiber *f=s->current;
    rb_code *code=proc->code;
    uint32_t cbase=caller->base;
    if (s->fast_alloc && code && (code->h.flags&RB_CODE_SIMPLE_PARAMETERS) &&
        (f->frame_count>=f->frame_capacity || code->register_count+3u>f->value_capacity-f->value_count)) {
        if (rb_stack_reserve(s,f->value_count+code->register_count+3u,f->frame_count+1,f->cont_count)!=RB_OK)
            return NULL;
    }
    return simple_proc(s,f,proc,cbase+sp->args,sp->argc,cbase+qa,1);
}

RB_NOINLINE rb_frame *rb_fast_push_proc_call(rb_state * restrict s, rb_frame * restrict caller,
                                             rb_proc * restrict proc, const rb_site * restrict sp,
                                             uint32_t qa) {
    rb_code * restrict code=proc->code;
    rb_fiber * restrict f=s->current;
    uint32_t argc=sp->argc, positional, base, nslot, fc, cbase, pflags, args_off;
    uint64_t inv;
    const rb_value * restrict tpl;
    rb_frame * restrict r;
    rb_value *vals;
    if (RB_UNLIKELY(!code || !(code->h.flags&RB_CODE_SIMPLE_PARAMETERS))) return NULL;
    positional=code->simple_arity;
    pflags=proc->flags;
    if (RB_LIKELY(pflags&RB_PROC_LAMBDA)) {
        if (RB_UNLIKELY(argc!=positional)) return NULL;
    } else {
        if (RB_UNLIKELY(argc==1 && positional>1)) return NULL;
        if (argc>positional) argc=positional;
    }
    assert(!(s->flags & RB_STRESS) && s->gc.phase != RB_GC_SWEEP && s->next_identity < UINT64_MAX - 1);
    base=f->value_count;
    nslot=code->register_count;
    fc=f->frame_count;
    tpl=code->init_regs;
    if (RB_UNLIKELY(argc>4 || fc==f->frame_capacity ||
        !tpl || nslot+3u>f->value_capacity-base))
        return rb_fast_push_proc_call_cold(s,caller,proc,sp,qa);
    cbase=caller->base;
    args_off=sp->args;
    r=caller+1;
    vals=f->values;
    inv=s->next_identity+2;
    s->next_identity=inv;
    r->invocation=inv;
    r->code=code;
    r->env=proc->env;
    r->cref=proc->cref;
    r->method=NULL;
    r->lookup_origin=NULL;
    r->self=proc->self;
    r->block=proc->block;
    r->keywords=RB_UNDEF;
    r->base=r->arg_base=base;
    r->nslot=nslot;
    r->pc=code->seed_pc;
    r->previous=fc-1;
    r->destination=cbase+qa;
    r->argc=argc;
    r->flags=RB_F_BYTECODE|RB_F_LAZY_ENV|RB_F_FAST_EXIT|
        (proc->cref==code->cref ? RB_F_FAST_RETURN : 0u)|
        (pflags&RB_PROC_LAMBDA ? RB_F_LAMBDA : 0u);
    if (RB_LIKELY(pflags&RB_PROC_LAMBDA)) {
        r->return_home.fiber=f->identity;
        r->return_home.invocation=inv;
        r->break_home=r->return_home;
    } else {
        r->return_home=proc->return_home;
        r->break_home=proc->break_home;
    }
    r->handler=r->continuation=RB_NO_INDEX;
    r->call_flags=0;
    r->unwind_base=f->cont_count;
    {
        rb_value * restrict dst=vals+base;
        const rb_value * restrict src=vals+cbase+args_off;
        if (RB_LIKELY(argc)) {
            dst[0]=src[0];
            if (argc>1) {
                dst[1]=src[1];
                if (argc>2) {
                    dst[2]=src[2];
                    if (argc>3) dst[3]=src[3];
                }
            }
        }
        {
            rb_value * restrict p=dst+argc;
            const rb_value * restrict q=tpl+argc;
            const rb_value *end=dst+nslot;
            while (p<end) {
                memcpy(p,q,32);
                p+=4; q+=4;
            }
        }
        if (code->seed_self) dst[code->seed_self-1]=proc->self;
    }
    f->value_count=base+nslot;
    f->frame_count=fc+1;
    RB_PROFILE(RB_PROF_FRAME,C_PROC);
    RB_PROFILE(RB_PROF_FAST_FRAME,1);
    if (RB_UNLIKELY(rb_gc_marking(s))) return publish_frame_mark_ret(s,f,r);
    return r;
}

RB_NOINLINE rb_status rb_materialize_sblock(rb_state *s, rb_fiber *f, rb_value sblock,
                                rb_target break_home, rb_value *out) {
    uint32_t owner_idx = rb_sblock_frame(sblock);
    uint32_t kidx = rb_sblock_const(sblock);
    rb_status status;
    rb_proc *p;
    rb_frame *owner;
    rb_value owner_block;
    assert(rb_is_sblock(sblock) && owner_idx < f->frame_count);
    status = rb_capture_environment(s, owner_idx);
    if (status != RB_OK) return status;
    owner = &f->frames[owner_idx];
    owner_block = owner->block;
    if (rb_is_sblock(owner_block)) {
        status = rb_materialize_sblock(s, f, owner_block, owner->break_home, &owner_block);
        if (status != RB_OK) return status;
        owner = &f->frames[owner_idx];
        rb_gc_store(s, &f->h, &owner->block, owner_block);
    }
    p = (rb_proc *)rb_object_new(s, RB_T_PROC, sizeof(*p), RB_CORE_PROC);
    if (!p) return RB_OOM;
    owner = &f->frames[owner_idx];
    p->self = p->block = RB_NIL; p->flags = 0;
    rb_gc_link(s, &p->h, rb_header_of(owner->code->constants[kidx]));
    p->code = (rb_code *)rb_header_of(owner->code->constants[kidx]);
    rb_gc_link(s, &p->h, (rb_header *)owner->env); p->env = owner->env;
    rb_gc_link(s, &p->h, (rb_header *)owner->cref); p->cref = owner->cref;
    rb_gc_store(s, &p->h, &p->self, owner->self);
    p->return_home = owner->return_home;
    p->break_home = break_home;
    rb_gc_store(s, &p->h, &p->block, owner->block);
    *out = rb_heap_value(p);
    return RB_OK;
}

static RB_NOINLINE rb_frame *rb_fast_push_sblock_cold(rb_state *s, rb_fiber *f, const rb_frame *caller,
                        uint32_t args, uint32_t argc, uint32_t destination) {
    uint32_t caller_idx = (uint32_t)(caller - f->frames);
    uint32_t owner_idx = rb_sblock_frame(caller->block);
    uint32_t kidx = rb_sblock_const(caller->block);
    const rb_frame *owner = &f->frames[owner_idx];
    rb_code *bcode = (rb_code *)rb_header_of(owner->code->constants[kidx]);
    uint32_t positional;
    rb_frame *r;
    /* Slow yield still borrows caller on a miss. Reject an exhausted
     * invocation serial before reserving space can move the frame stack. */
    if (RB_UNLIKELY(s->next_identity == UINT64_MAX ||
        !(bcode->h.flags & RB_CODE_SIMPLE_PARAMETERS))) return NULL;
    positional = bcode->simple_arity;
    if (RB_UNLIKELY(argc == 1 && positional > 1)) return NULL;
    if (argc > positional) argc = positional;
    if (s->fast_alloc && (f->frame_count >= f->frame_capacity ||
        bcode->register_count + 3u > f->value_capacity - f->value_count)) {
        if (rb_stack_reserve(s, f->value_count + bcode->register_count + 3u,
            f->frame_count + 1, f->cont_count) != RB_OK) return NULL;
        caller = &f->frames[caller_idx];
        owner = &f->frames[owner_idx];
    }
    r = simple_frame_at(s, f, (rb_frame *)caller + 1, bcode, args, argc, destination);
    if (RB_UNLIKELY(!r)) return NULL;
    r->flags |= RB_F_LIVE_OUTER | (owner->cref == bcode->cref ? RB_F_FAST_RETURN : 0u);
    r->outer_frame = owner_idx;
    r->env = owner->env;
    r->cref = owner->cref;
    r->method = NULL; r->lookup_origin = NULL;
    r->self = owner->self;
    r->block = owner->block;
    r->return_home = owner->return_home;
    r->break_home = caller->break_home;
    publish_frame(s, f, r);
    return r;
}

RB_NOINLINE rb_frame *rb_fast_push_sblock(rb_state * restrict s, rb_fiber * restrict f,
                        const rb_frame *caller, uint32_t args, uint32_t argc, uint32_t destination) {
    rb_value sb = caller->block;
    uint32_t owner_idx = rb_sblock_frame(sb);
    uint32_t kidx = rb_sblock_const(sb);
    const rb_frame *owner = &f->frames[owner_idx];
    rb_code * restrict bcode = (rb_code *)rb_header_of(owner->code->constants[kidx]);
    uint32_t positional, base, nslot, fc;
    uint64_t inv;
    const rb_value * restrict tpl;
    rb_frame * restrict r;
    rb_value *vals;
    assert(bcode->h.flags & RB_CODE_SIMPLE_PARAMETERS);
    positional = bcode->simple_arity;
    if (RB_UNLIKELY(argc == 1 && positional > 1)) return NULL;
    if (argc > positional) argc = positional;
    base = f->value_count;
    nslot = bcode->register_count;
    fc = f->frame_count;
    tpl = bcode->init_regs;
    assert(!(s->flags & RB_STRESS));
    if (RB_UNLIKELY(argc > 4 || fc == f->frame_capacity ||
        !tpl || nslot + 3u > f->value_capacity - base ||
        s->next_identity == UINT64_MAX))
        return rb_fast_push_sblock_cold(s, f, caller, args, argc, destination);
    r = (rb_frame *)caller + 1;
    vals = f->values;
    inv = s->next_identity + 1;
    s->next_identity = inv;
    r->invocation = inv;
    r->code = bcode;
    r->env = owner->env;
    r->cref = owner->cref;
    r->method = NULL;
    r->lookup_origin = NULL;
    r->self = owner->self;
    r->block = owner->block;
    r->keywords = RB_UNDEF;
    r->base = r->arg_base = base;
    r->nslot = nslot;
    r->pc = bcode->seed_pc;
    r->previous = fc - 1;
    r->destination = destination;
    r->argc = argc;
    r->flags = RB_F_BYTECODE | RB_F_LAZY_ENV | RB_F_LIVE_OUTER |
        (destination < base ? RB_F_FAST_EXIT : 0u) |
        (owner->cref == bcode->cref ? RB_F_FAST_RETURN : 0u);
    r->return_home = owner->return_home;
    r->break_home = caller->break_home;
    r->handler = r->continuation = RB_NO_INDEX;
    r->outer_frame = owner_idx;
    r->unwind_base = f->cont_count;
    {
        rb_value * restrict dst = vals + base;
        const rb_value * restrict src = vals + args;
        if (RB_LIKELY(argc)) {
            dst[0] = src[0];
            if (argc > 1) {
                dst[1] = src[1];
                if (argc > 2) {
                    dst[2] = src[2];
                    if (argc > 3) dst[3] = src[3];
                }
            }
        }
        {
            rb_value * restrict p = dst + argc;
            const rb_value * restrict q = tpl + argc;
            const rb_value *end = dst + nslot;
            while (p < end) {
                memcpy(p, q, 32);
                p += 4; q += 4;
            }
        }
        if (bcode->seed_self) dst[bcode->seed_self - 1] = owner->self;
    }
    f->value_count = base + nslot;
    f->frame_count = fc + 1;
    RB_PROFILE(RB_PROF_FRAME, C_PROC);
    RB_PROFILE(RB_PROF_FAST_FRAME, 1);
    if (RB_UNLIKELY(rb_gc_marking(s))) return publish_frame_mark_ret(s, f, r);
    return r;
}

rb_step rb_push_iter_block(rb_state *s, uint32_t frame, uint32_t args, uint32_t argc, uint32_t destination) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    rb_status status;
    if (rb_is_sblock(r->block)) {
        if (!(s->flags & RB_STRESS) && rb_fast_push_sblock(s, f, r, args, argc, destination))
            return RB_STEP_DISPATCH;
        {
            rb_value real_proc;
            status = rb_materialize_sblock(s, f, r->block, r->break_home, &real_proc);
            if (status != RB_OK) return rb_builtin_fail(s, status);
            r = &f->frames[frame];
            rb_gc_store(s, &f->h, &r->block, real_proc);
        }
    }
    status = rb_push_proc(s, (rb_proc *)rb_header_of(r->block), argc, args, destination);
    if (status == RB_OK) return RB_STEP_DISPATCH;
    if (status == RB_LIMIT) return rb_builtin_error(s, RB_CORE_RANGE_ERROR, "iterator resource limit exceeded");
    return rb_builtin_fail(s, status);
}

static RB_ALWAYS_INLINE void publish_method(rb_state *s, rb_fiber *f, rb_frame *frame, rb_method *method,
                           rb_ancestor *origin, rb_value receiver, rb_value block, uint32_t flags) {
    rb_code *code=method->code;
    frame->env=NULL;
    frame->cref=code->cref;
    frame->flags|=RB_F_FAST_RETURN;
    frame->method=method;
    frame->lookup_origin=origin;
    frame->call_flags=flags;
    frame->self=receiver;
    frame->block=block;
    frame->return_home.fiber=f->identity;
    frame->return_home.invocation=frame->invocation;
    if (block!=RB_NIL) {
        if (RB_LIKELY(rb_is_sblock(block))) {
            if (flags & RB_CALL_LITERAL) {
                frame->break_home.fiber=f->identity;
                frame->break_home.invocation=frame->invocation;
            } else {
                frame->break_home=(frame-1)->break_home;
            }
        } else {
            frame->break_home=(rb_target){0,0};
            if (rb_type(block,RB_T_PROC)) {
                rb_proc *proc=(rb_proc *)rb_header_of(block);
                if ((proc->code->flags&C_BLOCK) && !proc->break_home.invocation) {
                    proc->break_home.fiber=f->identity;
                    proc->break_home.invocation=frame->invocation;
                }
            }
        }
        if (code->flags&C_ARGMAP) f->values[frame->base+frame->argc]=block;
    } else {
        frame->break_home=(rb_target){0,0};
    }
    publish_frame(s,f,frame);
    RB_JIT_METHOD(s,code);
}

/* Bind the keywords before publishing the frame. A constructor supplies
 * self only after allocation, so it cannot use the ordinary method push. */
static RB_NOINLINE int keyword_frame(rb_state *s, rb_fiber *f, rb_code *code,
                                     uint32_t args, uint32_t argc, rb_value kw_val,
                                     uint32_t destination, int extra_id, rb_frame **out) {
    uint16_t desc;
    uint32_t pre, kw_count, keyreq, has_keyrest, live, found = 0, i;
    uint32_t kw_locals[4];
    rb_value kw_vals[4], rest = RB_UNDEF;
    const rb_hash *kw = NULL;
    rb_frame *r;
    if (RB_UNLIKELY((s->flags & RB_STRESS) || !code || !((desc=code->simple_arity) & RB_SIMPLE_KW_FLAG)))
        return 0;
    if (kw_val!=RB_UNDEF && kw_val!=RB_NIL) {
        if (RB_UNLIKELY(!rb_type(kw_val,RB_T_HASH))) return 0;
        kw=(const rb_hash *)rb_header_of(kw_val);
    }
    pre=desc & 15u;
    if (RB_UNLIKELY(argc!=pre || s->next_identity>=UINT64_MAX-(uint64_t)extra_id)) return 0;
    kw_count=(desc>>4) & 15u;
    keyreq=(desc>>8) & 15u;
    has_keyrest=(desc>>12) & 1u;
    live=kw ? rb_hash_live(kw) : 0;
    for (i=0;i<kw_count;++i) {
        rb_parameter p=rb_parameter_at(code,pre+i);
        rb_value v=rb_hash_symbol_get(kw,code->local_names[p.local]);
        if (RB_UNLIKELY(v==RB_UNDEF && i<keyreq)) return 0;
        kw_vals[i]=v;
        kw_locals[i]=p.local;
        if (v!=RB_UNDEF) ++found;
    }
    if (!has_keyrest && RB_UNLIKELY(live!=found)) return 0;
    if (RB_UNLIKELY(f->frame_count>=f->frame_capacity ||
                    code->register_count+3u>f->value_capacity-f->value_count)) {
        if (!s->fast_alloc) return 0;
        rb_status st=rb_stack_reserve(s,f->value_count+code->register_count+3u,f->frame_count+1,f->cont_count);
        if (st!=RB_OK) return st==RB_OOM ? -1 : 0;
    }
    if (has_keyrest) {
        rest=rb_hash_copy(s,kw_val);
        if (RB_UNLIKELY(rest==RB_UNDEF)) return -1;
        if (found) {
            rb_hash *rh=(rb_hash *)rb_header_of(rest);
            for (i=0;i<kw_count;++i)
                if (kw_vals[i]!=RB_UNDEF) rb_hash_symbol_delete(rh,code->local_names[kw_locals[i]]);
        }
    }
    r=simple_frame(s,f,code,args,argc,destination);
    if (RB_UNLIKELY(!r)) return 0;
    r->keywords=kw_val;
    {
        rb_value *dst=f->values+r->base;
        for (i=0;i<kw_count;++i) if (kw_vals[i]!=RB_UNDEF) dst[kw_locals[i]]=kw_vals[i];
        if (has_keyrest) dst[rb_parameter_at(code,pre+kw_count).local]=rest;
    }
    *out=r;
    return 1;
}

RB_NOINLINE int rb_fast_push_kw(rb_state *s, rb_fiber *f, rb_code *code, rb_env *env, rb_cref *cref,
                                rb_method *method, rb_ancestor *origin, rb_value self, uint32_t flags,
                                uint32_t args, uint32_t argc, rb_value kw_val, uint32_t destination,
                                int extra_id, int is_lambda) {
    rb_frame *r;
    int result;
    if (RB_UNLIKELY(s->gc.phase==RB_GC_SWEEP)) return 0;
    result=keyword_frame(s,f,code,args,argc,kw_val,destination,extra_id,&r);
    if (RB_UNLIKELY(result<=0)) return result;
    if (extra_id) r->invocation=++s->next_identity;
    r->env=env;
    r->cref=cref;
    r->method=method;
    r->lookup_origin=origin;
    r->call_flags=method ? flags : 0u;
    r->self=self;
    r->block=RB_NIL;
    if (cref==code->cref) r->flags|=RB_F_FAST_RETURN;
    r->return_home.fiber=f->identity;
    r->return_home.invocation=r->invocation;
    if (is_lambda) {
        r->flags|=RB_F_LAMBDA;
        r->break_home=r->return_home;
    } else {
        r->break_home=(rb_target){0,0};
    }
    publish_frame(s,f,r);
    if (method) RB_JIT_METHOD(s,code);
    return 1;
}

static inline int push_method_fast(rb_state *s, rb_fiber *f, rb_method *method, rb_ancestor *origin,
                                   rb_value receiver, rb_value block, uint32_t flags,
                                   uint32_t args, uint32_t argc, uint32_t destination) {
    rb_frame *frame;
    rb_code *code=method->code;
    if (!code) {
        /* Proc#call consumes both invocation serials even when the builtin
         * frame is elided. Exhaustion must fail at the same logical entry. */
        if (method->builtin_id!=B_CALL || (flags&2u) || !rb_type(receiver,RB_T_PROC)) return 0;
        rb_proc *proc=(rb_proc *)rb_header_of(receiver);
        if (proc->code && (proc->code->simple_arity & RB_SIMPLE_KW_FLAG) && (proc->flags & RB_PROC_LAMBDA))
            return rb_fast_push_kw(s,f,proc->code,proc->env,proc->cref,NULL,NULL,proc->self,
                                   flags,args,argc,RB_UNDEF,destination,1,1);
        return simple_proc(s,f,proc,args,argc,destination,1)!=NULL;
    }
    if (!(code->h.flags&RB_CODE_SIMPLE_PARAMETERS)) {
        if ((code->simple_arity & RB_SIMPLE_KW_FLAG) && !(flags&2u))
            return rb_fast_push_kw(s,f,code,NULL,code->cref,method,origin,receiver,
                                   flags,args,argc,RB_UNDEF,destination,0,0);
        return 0;
    }
    if (argc!=simple_arity(code)) return 0;
    frame=simple_frame(s,f,code,args,argc,destination);
    if (!frame) return 0;
    publish_method(s,f,frame,method,origin,receiver,block,flags);
    return 1;
}

int rb_fast_push_method(rb_state *s, rb_method *method, rb_ancestor *origin,
                        rb_value receiver, rb_value block, uint32_t flags,
                        uint32_t args, uint32_t argc, uint32_t destination) {
    return push_method_fast(s,s->current,method,origin,receiver,block,flags,args,argc,destination);
}

static RB_NOINLINE rb_frame *rb_quick_push_ruby_cold(rb_state *s, rb_frame *caller,
                       const rb_site_ic *ic, const rb_site *sp, rb_value receiver, uint32_t qa) {
    rb_fiber *f=s->current;
    uint32_t caller_idx=(uint32_t)(caller-f->frames);
    uint32_t fl=sp->flags, argc=sp->argc, cbase=caller->base;
    uint32_t arg_base=cbase+sp->args;
    uint32_t nslot=ic->target->register_count;
    rb_value blk=RB_NIL;
    rb_frame *frame;
    if (fl & 2u) {
        --argc;
        blk=f->values[arg_base+argc];
        if (RB_UNLIKELY(rb_is_sblock(blk) && !(ic->target->h.flags & RB_CODE_BLOCK_BORROW)))
            return NULL;
    }
    if (s->fast_alloc && (f->frame_count>=f->frame_capacity ||
        nslot+3u>f->value_capacity-f->value_count)) {
        if (rb_stack_reserve(s,f->value_count+nslot+3u,f->frame_count+1,f->cont_count)!=RB_OK)
            return NULL;
        caller=&f->frames[caller_idx];
    }
    frame=simple_frame_at(s,f,caller+1,ic->target,arg_base,argc,cbase+qa);
    if (RB_UNLIKELY(!frame)) return NULL;
    if ((fl & 2u) && rb_is_sblock(blk)) f->values[arg_base+argc]=RB_NIL;
    publish_method(s,f,frame,ic->body,ic->origin,receiver,blk,fl);
    return frame;
}

RB_NOINLINE rb_frame *rb_quick_push_ruby_plain(rb_state * restrict s, rb_frame * restrict caller,
                       const rb_site_ic * restrict ic, const rb_site * restrict sp,
                       rb_value receiver, uint32_t qa) {
    rb_fiber * restrict f=s->current;
    rb_code * restrict code=ic->target;
    uint32_t base=f->value_count, nslot=code->register_count;
    uint32_t argc=sp->argc, fc=f->frame_count, cbase, args_off;
    uint64_t inv;
    const rb_value * restrict tpl=code->init_regs;
    rb_frame * restrict frame;
    rb_value *vals;
    assert(!(s->flags & RB_STRESS) && s->next_identity < UINT64_MAX);
    if (RB_UNLIKELY(argc>4 || fc==f->frame_capacity ||
        !tpl || nslot+3u>f->value_capacity-base))
        return rb_quick_push_ruby_cold(s,caller,ic,sp,receiver,qa);
    cbase=caller->base;
    args_off=sp->args;
    frame=caller+1;
    frame->method=ic->body;
    frame->lookup_origin=ic->origin;
    frame->call_flags=sp->flags;
    frame->destination=cbase+qa;
    inv=s->next_identity+1;
    s->next_identity=inv;
    frame->invocation=inv;
    frame->code=code;
    frame->env=NULL;
    frame->cref=code->cref;
    frame->self=receiver;
    frame->block=RB_NIL;
    frame->keywords=RB_UNDEF;
    frame->base=frame->arg_base=base;
    frame->nslot=nslot;
    frame->pc=code->seed_pc;
    frame->previous=fc-1;
    frame->argc=argc;
    frame->flags=RB_F_BYTECODE|RB_F_LAZY_ENV|RB_F_FAST_EXIT|RB_F_FAST_RETURN;
    frame->return_home.fiber=f->identity;
    frame->return_home.invocation=inv;
    frame->break_home=(rb_target){0,0};
    frame->handler=frame->continuation=RB_NO_INDEX;
    frame->unwind_base=f->cont_count;
    vals=f->values;
    {
        rb_value * restrict dst=vals+base;
        const rb_value * restrict src=vals+cbase+args_off;
        if (RB_LIKELY(argc)) {
            dst[0]=src[0];
            if (argc>1) {
                dst[1]=src[1];
                if (argc>2) {
                    dst[2]=src[2];
                    if (argc>3) dst[3]=src[3];
                }
            }
        }
        {
            rb_value * restrict p=dst+argc;
            const rb_value * restrict q=tpl+argc;
            const rb_value *end=dst+nslot;
            while (p<end) {
                memcpy(p,q,32);
                p+=4; q+=4;
            }
        }
        if (code->seed_self) dst[code->seed_self-1]=receiver;
    }
    f->value_count=base+nslot;
    f->frame_count=fc+1;
    RB_PROFILE(RB_PROF_FRAME,C_METHOD);
    RB_PROFILE(RB_PROF_FAST_FRAME,0);
    RB_JIT_METHOD(s,code);
    if (RB_UNLIKELY(rb_gc_marking(s))) return publish_frame_mark_ret(s,f,frame);
    return frame;
}

RB_NOINLINE rb_frame *rb_quick_push_ruby_blk(rb_state * restrict s, rb_frame * restrict caller,
                       const rb_site_ic * restrict ic, const rb_site * restrict sp,
                       rb_value receiver, uint32_t qa) {
    rb_fiber * restrict f=s->current;
    rb_code * restrict code=ic->target;
    uint32_t base=f->value_count, nslot=code->register_count;
    uint32_t argc=sp->argc-1u, fc=f->frame_count;
    const rb_value * restrict tpl=code->init_regs;
    uint32_t fl, cbase, arg_base;
    uint64_t inv;
    rb_value *vals, blk;
    rb_frame * restrict frame;
    assert(!(s->flags & RB_STRESS) && s->next_identity < UINT64_MAX);
    if (RB_UNLIKELY(argc>4 || fc==f->frame_capacity ||
        !tpl || nslot+3u>f->value_capacity-base))
        return rb_quick_push_ruby_cold(s,caller,ic,sp,receiver,qa);
    cbase=caller->base;
    fl=sp->flags;
    arg_base=cbase+sp->args;
    vals=f->values;
    blk=vals[arg_base+argc];
    if (RB_LIKELY(rb_is_sblock(blk))) {
        if (RB_UNLIKELY(!(code->h.flags & RB_CODE_BLOCK_BORROW))) return NULL;
        vals[arg_base+argc]=RB_NIL;
    } else if (RB_UNLIKELY(blk!=RB_NIL)) {
        return NULL;
    }
    frame=caller+1;
    frame->method=ic->body;
    frame->lookup_origin=ic->origin;
    frame->destination=cbase+qa;
    frame->call_flags=fl;
    inv=s->next_identity+1;
    s->next_identity=inv;
    frame->invocation=inv;
    frame->code=code;
    frame->env=NULL;
    frame->cref=code->cref;
    frame->self=receiver;
    frame->block=blk;
    frame->keywords=RB_UNDEF;
    frame->base=frame->arg_base=base;
    frame->nslot=nslot;
    frame->pc=code->seed_pc;
    frame->previous=fc-1;
    frame->argc=argc;
    frame->flags=RB_F_BYTECODE|RB_F_LAZY_ENV|RB_F_FAST_EXIT|RB_F_FAST_RETURN;
    frame->return_home.fiber=f->identity;
    frame->return_home.invocation=inv;
    if (RB_LIKELY(blk!=RB_NIL)) {
        if (fl & RB_CALL_LITERAL) {
            frame->break_home.fiber=f->identity;
            frame->break_home.invocation=inv;
        } else {
            frame->break_home=caller->break_home;
        }
    } else {
        frame->break_home=(rb_target){0,0};
    }
    frame->handler=frame->continuation=RB_NO_INDEX;
    frame->unwind_base=f->cont_count;
    {
        rb_value * restrict dst=vals+base;
        const rb_value * restrict src=vals+arg_base;
        if (RB_LIKELY(argc)) {
            dst[0]=src[0];
            if (argc>1) {
                dst[1]=src[1];
                if (argc>2) {
                    dst[2]=src[2];
                    if (argc>3) dst[3]=src[3];
                }
            }
        }
        {
            rb_value * restrict p=dst+argc;
            const rb_value * restrict q=tpl+argc;
            const rb_value *end=dst+nslot;
            while (p<end) {
                memcpy(p,q,32);
                p+=4; q+=4;
            }
        }
        if (code->flags & C_ARGMAP) dst[argc]=blk;
        if (code->seed_self) dst[code->seed_self-1]=receiver;
    }
    f->value_count=base+nslot;
    f->frame_count=fc+1;
    RB_PROFILE(RB_PROF_FRAME,C_METHOD);
    RB_PROFILE(RB_PROF_FAST_FRAME,0);
    RB_JIT_METHOD(s,code);
    if (RB_UNLIKELY(rb_gc_marking(s))) return publish_frame_mark_ret(s,f,frame);
    return frame;
}

RB_NOINLINE int rb_quick_push_new(rb_state *s, rb_fiber *f, const rb_site_ic *ic,
                      uint32_t args, uint32_t argc, uint32_t destination) {
    rb_class *klass=ic->klass;
    rb_frame *frame;
    rb_header *object;
    if (RB_UNLIKELY(s->next_identity>UINT64_MAX-2)) return 0;
    frame=simple_frame(s,f,ic->target,args,argc,destination);
    if (RB_UNLIKELY(!frame)) return 0;
    if ((ic->target->h.flags & RB_CODE_INITIAL_IVAR) && s->shape_chunk_count) {
        rb_table *table=(rb_table *)rb_object_alloc(s,RB_T_OBJECT,ic->target->instance_bytes,sizeof(rb_header),RB_CORE_COUNT);
        if (RB_UNLIKELY(!table)) return -1;
        table->shape=NULL;
        object=&table->h;
        object->flags|=RB_TABLE_SHAPED;
        object->ivars=table;
    } else {
        object=rb_object_new(s,RB_T_OBJECT,sizeof(*object),RB_CORE_COUNT);
        if (RB_UNLIKELY(!object)) return -1;
    }
    rb_gc_link_fast(s,object,&klass->h);
    object->klass=klass;
    ++s->next_identity;
    frame->invocation=s->next_identity;
    frame->flags|=RB_F_CONSTRUCT;
    publish_method(s,f,frame,ic->body,ic->origin,rb_heap_value(object),RB_NIL,4u);
    return 1;
}

#if RB_CALL_CACHE_SIZE && RB_FAST_FIXNUM
/* The site already selected Class#new. Resolve private initialize on the
 * actual class every time, including aliases and prepends. Only a plain
 * allocation with no forwarded block can omit the constructor's break home. */
RB_NOINLINE int rb_fast_construct(rb_state *s, rb_fiber *f, rb_value receiver,
                                  uint32_t args, uint32_t argc, rb_value kw_val,
                                  uint32_t destination) {
    rb_class *klass;
    rb_ancestor *origin;
    rb_method *method;
    rb_init_cache *ic;
    rb_frame *frame=NULL;
    rb_header *object;
    if (RB_UNLIKELY((s->flags & RB_STRESS) ||
                    !rb_type(receiver,RB_T_CLASS) || s->next_identity>UINT64_MAX-2))
        return 0;
    klass=(rb_class *)rb_header_of(receiver);
    if (!(klass->flags & RB_PLAIN_INSTANCES)) return 0;
    ic=&s->init_cache[klass->cache_id & (RB_INIT_CACHE_SIZE-1)];
    if (s->gc.phase!=RB_GC_SWEEP && ic->epoch==s->lookup_epoch && ic->klass==klass) {
        method=ic->method; origin=ic->origin;
    } else {
        rb_value selector=s->core[RB_CORE_INITIALIZE_SELECTOR];
        if (!rb_is_symbol(selector)) return 0;
        origin=klass->lookup_head;
        method=rb_lookup_chain(&origin,selector);
        method=rb_method_body(method,&origin);
        if (s->gc.phase!=RB_GC_SWEEP) {
            klass->flags |= RB_CLASS_CACHED;
            ic->klass=klass; ic->method=method; ic->origin=origin;
            ic->epoch=s->lookup_epoch;
        }
    }
    if (!method) return 0;
    if (method->code) {
        rb_code *code=method->code;
        if (kw_val==RB_UNDEF && (code->h.flags & RB_CODE_SIMPLE_PARAMETERS)) {
            if (argc!=simple_arity(code)) return 0;
            if (RB_UNLIKELY(f->frame_count>=f->frame_capacity ||
                            code->register_count+3u>f->value_capacity-f->value_count)) {
                if (!s->fast_alloc) return 0;
                rb_status st=rb_stack_reserve(s,f->value_count+code->register_count+3u,f->frame_count+1,f->cont_count);
                if (st!=RB_OK) return st==RB_OOM ? -1 : 0;
            }
            frame=simple_frame(s,f,code,args,argc,destination);
            if (!frame) return 0;
        } else if (code->simple_arity & RB_SIMPLE_KW_FLAG) {
            int result=keyword_frame(s,f,code,args,argc,kw_val,destination,1,&frame);
            if (result<=0) return result;
        } else {
            return 0;
        }
    } else {
        if (method->builtin_id!=B_INITIALIZE || argc || kw_val!=RB_UNDEF) return 0;
        ++s->next_identity;
    }
    /* All guards have passed. Only new has consumed a serial so far.
     * Allocation cannot poll or relocate the unpublished frame. */
    if (frame && (frame->code->h.flags & RB_CODE_INITIAL_IVAR) && s->shape_chunk_count) {
        /* One header owns the object and the table payload. The first
         * assignment still runs the ordinary shaped/dictionary store. */
        rb_table *table=(rb_table *)rb_object_alloc(s,RB_T_OBJECT,frame->code->instance_bytes,sizeof(rb_header),RB_CORE_COUNT);
        if (!table) return -1;
        table->shape=NULL;
        object=&table->h;
        object->flags|=RB_TABLE_SHAPED;
        object->ivars=table;
    } else {
        object=rb_object_new(s,RB_T_OBJECT,sizeof(*object),RB_CORE_COUNT);
        if (!object) return -1;
    }
    rb_gc_link_fast(s,object,&klass->h); object->klass=klass;
    ++s->next_identity;
    if (!frame) {
        rb_call_store(s,f,destination,rb_heap_value(object));
        return 3;
    }
    frame->invocation=s->next_identity;
    frame->flags|=RB_F_CONSTRUCT;
    publish_method(s,f,frame,method,origin,rb_heap_value(object),RB_NIL,4u);
    return 1;
}
#endif
#if RB_CALL_CACHE_SIZE
#if RB_FAST_FIXNUM

static inline int finish_leaf(rb_state *s, rb_fiber *f, const rb_frame *caller, unsigned id,
                              rb_value receiver, uint32_t args, rb_leaf_args call, uint32_t destination) {
    rb_value out; uint32_t effects;
    int fast=rb_leaf_call(s,id,receiver,args,call,&out,&effects);
    if (RB_UNLIKELY(fast<=0)) return fast;
    ++s->next_identity;
    if (RB_LIKELY(rb_direct_local(caller))) rb_register_store(s,f,destination,out);
    else rb_call_store(s,f,destination,out);
    return effects & RB_E_ALLOCATE ? 3 : 2;
}

RB_NOINLINE int rb_fast_core_iter(rb_state *s, rb_fiber *f, const rb_frame *caller,
                                  rb_method *body, rb_ancestor *origin, rb_value receiver,
                                  uint32_t args, uint32_t argc, uint32_t flags,
                                  uint32_t destination) {
    unsigned id = body->builtin_id;
    rb_value blk;
    uint32_t cidx, cbase, nslot = 2, yargs, yargc = 1, ydst;
    uint32_t fflags = RB_F_BUILTIN;
    rb_frame *er, *br;
    rb_cont *ec;
    rb_hash *iter_hash = NULL;
    if (!(flags & 2u) || (flags & ~(3u|RB_CALL_LITERAL)) || argc!=1 || (s->flags & RB_STRESS)) return 0;
    blk=f->values[args];
    if (!rb_is_sblock(blk)) return 0;
    /* A wrapper forwarding its own Proc may yield again inside the block.
     * Keep the ordinary builtin's stack window for nested iterator batches. */
    if (rb_type(caller->block,RB_T_PROC)) return 0;
    if (id==B_EACH || id==B_ARRAY_MAP) {
        rb_array *arr, *res = NULL;
        if (!rb_type(receiver,RB_T_ARRAY)) return 0;
        arr=(rb_array *)rb_header_of(receiver);
        if (!arr->length) {
            rb_value out = receiver;
            if (id==B_ARRAY_MAP) {
                res=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*res),RB_CORE_ARRAY);
                if (!res) return -1;
                out=rb_heap_value(res);
            }
            ++s->next_identity;
            f->values[args]=RB_NIL;
            if (RB_LIKELY(rb_direct_local(caller))) rb_register_store(s,f,destination,out);
            else rb_call_store(s,f,destination,out);
            RB_PROFILE(RB_PROF_BUILTIN,id);
            return id==B_ARRAY_MAP ? 3 : 2;
        }
        /* One yielded value may require Ruby destructuring. Decline before
         * growing the vectors or allocating the map result in that case. */
        if (rb_sblock_arity(f,blk)>1) return 0;
        nslot = id==B_ARRAY_MAP ? 3u : 2u;
        if (s->fast_alloc && (f->frame_count+1>=f->frame_capacity ||
            f->value_count+nslot>f->value_capacity || f->cont_count>=f->cont_capacity)) {
            uint32_t caller_idx = (uint32_t)(caller - f->frames);
            rb_status st=rb_stack_reserve(s,f->value_count+nslot,f->frame_count+2,f->cont_count+1);
            if (st!=RB_OK) return st==RB_OOM ? -1 : 0;
            caller=&f->frames[caller_idx];
        }
        if (f->frame_count+1>=f->frame_capacity || f->value_count+nslot>f->value_capacity ||
            f->cont_count>=f->cont_capacity || s->next_identity>=UINT64_MAX-1) return 0;
        if (id==B_ARRAY_MAP) {
            rb_status st;
            res=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*res),RB_CORE_ARRAY);
            if (!res) return -1;
            st=rb_array_reserve(s,res,arr->length);
            if (st!=RB_OK) return st==RB_OOM ? -1 : 0;
        }
        cidx=f->cont_count; cbase=f->value_count;
        ec=&f->continuations[cidx];
        memset(ec,0,sizeof(*ec)); ec->pending.value=RB_NIL; ec->stage=1;
        f->values[cbase]=arr->items[0];
        f->values[cbase+1]=RB_NIL;
        if (id==B_ARRAY_MAP) f->values[cbase+2]=rb_heap_value(res);
        yargs=cbase; ydst=cbase+1;
    } else if (id==B_TIMES) {
        int64_t n;
        if (!rb_is_fixnum(receiver) || !(rb_fast_flags(s) & RB_FAST_INT_LT)) return 0;
        n=rb_fixnum_get(receiver);
        if (n<=0) {
            ++s->next_identity;
            f->values[args]=RB_NIL;
            if (RB_LIKELY(rb_direct_local(caller))) rb_register_store(s,f,destination,receiver);
            else rb_call_store(s,f,destination,receiver);
            RB_PROFILE(RB_PROF_BUILTIN,B_TIMES);
            return 2;
        }
        nslot=4;
        if (f->frame_count+1>=f->frame_capacity || f->value_count+4>f->value_capacity ||
            f->cont_count>=f->cont_capacity || s->next_identity>=UINT64_MAX-1) return 0;
        cidx=f->cont_count; cbase=f->value_count;
        ec=&f->continuations[cidx];
        memset(ec,0,sizeof(*ec)); ec->pending.value=RB_NIL; ec->stage=1; ec->flags=1; ec->limit=(uint64_t)n;
        f->values[cbase]=rb_fixnum(0);
        f->values[cbase+1]=f->values[cbase+2]=f->values[cbase+3]=RB_NIL;
        yargs=cbase; ydst=cbase+1;
    } else if (id==B_RANGE_EACH) {
        rb_range *rng;
        int64_t cur, end_v = 0;
        if (!rb_type(receiver,RB_T_RANGE)) return 0;
        rng=(rb_range *)rb_header_of(receiver);
        if (!rb_is_fixnum(rng->first) || (rng->last!=RB_NIL && !rb_is_fixnum(rng->last))) return 0;
        cur=rb_fixnum_get(rng->first);
        if (rng->last!=RB_NIL) {
            end_v=rb_fixnum_get(rng->last);
            if (rng->exclusive ? cur>=end_v : cur>end_v) {
                ++s->next_identity;
                f->values[args]=RB_NIL;
                if (RB_LIKELY(rb_direct_local(caller))) rb_register_store(s,f,destination,receiver);
                else rb_call_store(s,f,destination,receiver);
                RB_PROFILE(RB_PROF_BUILTIN,B_RANGE_EACH);
                return 2;
            }
        }
        nslot=2;
        if (f->frame_count+1>=f->frame_capacity || f->value_count+2>f->value_capacity ||
            f->cont_count>=f->cont_capacity || s->next_identity>=UINT64_MAX-1) return 0;
        cidx=f->cont_count; cbase=f->value_count;
        ec=&f->continuations[cidx];
        memset(ec,0,sizeof(*ec)); ec->pending.value=RB_NIL; ec->stage=1;
        ec->cursor=(uint64_t)cur; ec->limit=(uint64_t)end_v;
        ec->flags=rng->last==RB_NIL ? 2u : (rng->exclusive ? 1u : 0u);
        f->values[cbase]=rng->first; f->values[cbase+1]=RB_NIL;
        yargs=cbase; ydst=cbase+1;
    } else {
        rb_hash *h; rb_table *t; uint32_t cur = 0, limit_scan;
        if (!rb_type(receiver,RB_T_HASH)) return 0;
        h=(rb_hash *)rb_header_of(receiver); t=h->table;
        if (!t) {
            if (h->small_len) return 0;
            ++s->next_identity;
            f->values[args]=RB_NIL;
            if (RB_LIKELY(rb_direct_local(caller))) rb_register_store(s,f,destination,receiver);
            else rb_call_store(s,f,destination,receiver);
            RB_PROFILE(RB_PROF_BUILTIN,id);
            return 2;
        }
        if (!t->live) {
            ++s->next_identity;
            f->values[args]=RB_NIL;
            if (RB_LIKELY(rb_direct_local(caller))) rb_register_store(s,f,destination,receiver);
            else rb_call_store(s,f,destination,receiver);
            RB_PROFILE(RB_PROF_BUILTIN,id);
            return 2;
        }
        if (h->iterators==UINT32_MAX) return 0;
        if (id==B_HASH_EACH) {
            yargc=rb_sblock_arity(f,blk);
            if (yargc!=2 && yargc!=0) return 0;
        }
        limit_scan = t->used < 64u ? t->used : 64u;
        while (cur<limit_scan && !t->entries[cur].state) ++cur;
        if (cur>=limit_scan) return 0;
        nslot=4;
        if (f->frame_count+1>=f->frame_capacity || f->value_count+4>f->value_capacity ||
            f->cont_count>=f->cont_capacity || s->next_identity>=UINT64_MAX-1) return 0;
        cidx=f->cont_count; cbase=f->value_count;
        ec=&f->continuations[cidx];
        memset(ec,0,sizeof(*ec)); ec->pending.value=RB_NIL; ec->stage=10; ec->cursor=cur+1;
        f->values[cbase]=RB_NIL;
        if (id==B_HASH_EACH) {
            f->values[cbase+1]=yargc ? t->entries[cur].key : RB_NIL;
            f->values[cbase+2]=yargc ? t->entries[cur].value : RB_NIL;
        } else {
            f->values[cbase+1]=id==B_HASH_EACH_KEY ? t->entries[cur].key : t->entries[cur].value;
            f->values[cbase+2]=RB_NIL;
        }
        f->values[cbase+3]=rb_heap_value(t);
        yargs=cbase+1; ydst=cbase;
        fflags=RB_F_BUILTIN|RB_F_HASH_ITERATION;
        iter_hash=h;
    }
    er=&f->frames[f->frame_count];
    memset(er,0,sizeof(*er));
    er->invocation=++s->next_identity;
    er->previous=f->frame_count-1;
    er->base=cbase; er->nslot=nslot; er->flags=fflags;
    er->handler=RB_NO_INDEX; er->destination=destination;
    er->unwind_base=cidx; er->continuation=cidx;
    er->self=receiver; er->block=blk; er->keywords=RB_UNDEF;
    er->arg_base=cbase; er->argc=0; er->call_flags=flags;
    er->method=body; er->lookup_origin=origin;
    if (flags & RB_CALL_LITERAL) {
        er->break_home.fiber=f->identity; er->break_home.invocation=er->invocation;
    } else {
        er->break_home=caller->break_home;
    }
    if (iter_hash) ++iter_hash->iterators;
    ++f->cont_count; ++f->frame_count; f->value_count+=nslot;
    br=rb_fast_push_sblock(s,f,er,yargs,yargc,ydst);
    if (RB_UNLIKELY(!br)) {
        uint32_t i;
        if (iter_hash) --iter_hash->iterators;
        for (i=0;i<nslot;++i) f->values[cbase+i]=RB_NIL;
        --f->cont_count; --f->frame_count; f->value_count-=nslot;
        --s->next_identity;
        return 0;
    }
    if (RB_UNLIKELY(rb_gc_marking(s))) {
        uint32_t i;
        rb_gc_link(s,&f->h,&body->h);
        rb_gc_link(s,&f->h,(rb_header *)origin);
        rb_gc_shade_value(s,receiver);
        for (i=0;i<nslot;++i) {
            rb_value v=f->values[cbase+i];
            if (rb_is_heap(v) || rb_is_symbol(v)) rb_gc_shade_value(s,v);
        }
    }
    f->values[args]=RB_NIL;
    RB_PROFILE(RB_PROF_BUILTIN,id);
    return 1;
}
#endif
#if RB_THREADED_DISPATCH && RB_FAST_FIXNUM && !defined(RB_MEASURE_LOOKUP)
static RB_NOINLINE int quicken_prepare(rb_state *s, rb_code *code) {
    uint32_t n=code->word_count>>2;
    if (s->lookup_epoch==UINT64_MAX) return 0;
    if (!code->orig_words) {
        rb_value saved;
        uint32_t *copy;
        if (!s->fast_alloc) return 0;
        saved=s->pending_error;
        copy=rb_mem(s,NULL,0,(size_t)n*sizeof(*copy));
        if (!copy) { s->pending_error=saved; return 0; }
        memcpy(copy,code->words,(size_t)n*sizeof(*copy));
        code->orig_words=copy;
    }
    if (code->quick_epoch!=s->lookup_epoch) {
        uint32_t i;
        uint32_t *tail=(code->flags & C_WIDE) ? code->words+n : NULL;
        uint32_t extent=tail ? *tail++ : 0;
        memcpy(code->words,code->orig_words,(size_t)n*sizeof(*code->words));
        if (tail) {
            for (i=0;i<n;++i) {
                uint32_t w=code->words[i];
                if ((w&255u)==RB_I_WIDE16) {
                    uint32_t at=w>>8;
                    if (at+1<extent) {
                        uint32_t wop=tail[at]&UINT16_MAX;
                        if (wop>=RB_Q_FIX_ADD && wop<=RB_Q_FIX_GE)
                            tail[at]=(tail[at]&~UINT16_MAX)|OP_SEND;
                    }
                }
            }
        }
        if (code->ics) memset(code->ics,0,(size_t)code->ic_count*sizeof(*code->ics));
        code->leaf_insns=0;
        code->quick_epoch=s->lookup_epoch;
        code->ic_epoch=s->quick_epoch;
    }
    return 1;
}
static RB_NOINLINE void quicken_site(rb_state *s, const rb_frame *caller, uint32_t ip,
                                     uint32_t ordinal, rb_site site, rb_class *klass,
                                     rb_method *body, rb_ancestor *origin) {
    rb_code *code=caller->code;
    uint32_t flags=site.flags, argc=site.argc, tag=0, cur=code->words[ip]&255u;
    if (!code->cref && caller->cref && (code->flags & (C_PROC|C_BLOCK))) {
        rb_gc_link(s,&code->h,&caller->cref->h);
        code->cref=caller->cref;
        if (caller->flags & RB_F_FAST_EXIT) ((rb_frame *)caller)->flags|=RB_F_FAST_RETURN;
    }
    if ((s->flags & RB_STRESS) || site.args>255u || caller->cref!=code->cref ||
        !rb_direct_local(caller) || ordinal>255u ||
        (cur!=OP_SEND && (cur<RB_Q_FIX_ADD || cur>RB_Q_LAST))) return;
    if (body->code) {
        uint32_t pos=argc-((flags&2u)!=0);
        if ((klass->flags & RB_CLASS_SINGLETON_LEAF) ||
            (flags & ~(3u|RB_CALL_LITERAL)) || !(body->code->h.flags & RB_CODE_SIMPLE_PARAMETERS) ||
            pos!=simple_arity(body->code)) return;
        if (!quicken_prepare(s,code)) return;
        if (!code->ics) {
            uint32_t count=code->metadata_bytes/(uint32_t)sizeof(rb_site);
            rb_value saved=s->pending_error;
            if (count>256u) count=256u;
            if (ordinal>=count) return;
            code->ics=rb_mem(s,NULL,0,(size_t)count*sizeof(*code->ics));
            if (!code->ics) { s->pending_error=saved; return; }
            memset(code->ics,0,(size_t)count*sizeof(*code->ics));
            code->ic_count=(uint16_t)count;
            code->ic_epoch=s->quick_epoch;
        } else if (code->ic_epoch!=s->quick_epoch) {
            memset(code->ics,0,(size_t)code->ic_count*sizeof(*code->ics));
            code->ic_epoch=s->quick_epoch;
        }
        if (ordinal>=code->ic_count) return;
        if (code->words[ip] == ((code->orig_words[ip]&~255u)|RB_Q_SEND_RUBY) && code->ics[ordinal].klass) return;
        klass->flags |= RB_CLASS_CACHED;
        code->ics[ordinal]=(rb_site_ic){{{klass,body,origin,body->code}}};
        code->words[ip]=(code->orig_words[ip]&~255u)|RB_Q_SEND_RUBY;
        return;
    }
    if (klass==(rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]) && !(flags & ~1u)) {
        if (body->builtin_id==B_ARRAY_AT && argc==1) tag=RB_Q_ARR_AT;
        else if (body->builtin_id==B_ARRAY_STORE && argc==2) tag=RB_Q_ARR_SET;
        else if (body->builtin_id==B_ARRAY_SIZE && !argc) tag=RB_Q_ARR_LEN;
        else if (body->builtin_id==B_ARRAY_EMPTY && !argc) tag=RB_Q_ARR_EMPTY;
        else if (body->builtin_id==B_ARRAY_POP && !argc) tag=RB_Q_ARR_POP;
        else if ((body->builtin_id==B_ARRAY_PUSH && argc>=1 && argc<=3) ||
                 (body->builtin_id==B_ARRAY_APPEND && argc==1)) tag=RB_Q_ARR_PUSH;
    } else if (klass==(rb_class *)rb_header_of(s->core[RB_CORE_STRING])) {
        if (body->builtin_id==B_BYTESIZE && !argc && !(flags & ~1u)) tag=RB_Q_STR_BYTESIZE;
        else if (body->builtin_id==B_STRING_EQUAL && argc==1 && !(flags & ~(1u|RB_ARGS_TEXT))) tag=RB_Q_STR_EQ;
        else if (body->builtin_id==B_STRING_ADD && argc==1 && !(flags & ~(1u|RB_ARGS_TEXT|RB_TEXT_CHAIN))) tag=RB_Q_STR_ADD;
    } else if (klass==(rb_class *)rb_header_of(s->core[RB_CORE_HASH])) {
        if (body->builtin_id==B_HASH_SIZE && !argc && !(flags & ~1u)) tag=RB_Q_HASH_LEN;
        else if (body->builtin_id==B_HASH_KEY && argc==1 && !(flags & ~(1u|RB_ARGS_TEXT))) tag=RB_Q_HASH_KEY;
        else if (body->builtin_id==B_HASH_GET && argc==1 && !(flags & ~(1u|RB_ARGS_TEXT))) tag=RB_Q_HASH_GET;
        else if (body->builtin_id==B_HASH_SET && argc==2 && !(flags & ~(1u|RB_ARGS_TEXT))) tag=RB_Q_HASH_SET;
        else if (body->builtin_id==B_HASH_DELETE && argc==1 && !(flags & ~(1u|RB_ARGS_TEXT))) tag=RB_Q_HASH_DELETE;
    } else if (klass==(rb_class *)rb_header_of(s->core[RB_CORE_RANGE]) && !argc && !(flags & ~1u)) {
        if (body->builtin_id==B_RANGE_BEGIN) tag=RB_Q_RNG_BEGIN;
        else if (body->builtin_id==B_RANGE_END) tag=RB_Q_RNG_END;
        else if (body->builtin_id==B_RANGE_EXCLUSIVE) tag=RB_Q_RNG_EXCL;
    } else if (klass==(rb_class *)rb_header_of(s->core[RB_CORE_PROC]) && !(flags & ~1u)) {
        if (body->builtin_id==B_CALL) tag=RB_Q_SEND_PROC;
    } else if (klass==(rb_class *)rb_header_of(s->core[RB_CORE_INTEGER]) && !(flags & ~1u)) {
        if (body->builtin_id==B_TO_FLOAT && !argc) tag=RB_Q_INT_TOF;
        else if (body->builtin_id==B_INTEGER_EQUAL && argc==1 &&
                 (rb_fast_flags(s) & (RB_FAST_BOOL_EQ|RB_FAST_INT_EQ|RB_FAST_SYM_EQ))==
                     (RB_FAST_BOOL_EQ|RB_FAST_INT_EQ|RB_FAST_SYM_EQ))
            tag=RB_Q_OBJ_EQ;
        else if (body->builtin_id==B_NOT_EQUAL && argc==1 &&
                 (rb_fast_flags(s) & (RB_FAST_NIL_EQ|RB_FAST_INT_EQ))==(RB_FAST_NIL_EQ|RB_FAST_INT_EQ))
            tag=RB_Q_OBJ_NEQ;
    } else if (klass==(rb_class *)rb_header_of(s->core[RB_CORE_FLOAT]) && !(flags & ~1u)) {
        if (body->builtin_id==B_FLOAT_ADD && argc==1) tag=RB_Q_FLT_ADD;
        else if (body->builtin_id==B_FLOAT_SUB && argc==1) tag=RB_Q_FLT_SUB;
        else if (body->builtin_id==B_FLOAT_MUL && argc==1) tag=RB_Q_FLT_MUL;
        else if (body->builtin_id==B_FLOAT_ABS && !argc) tag=RB_Q_FLT_ABS;
        else if (body->builtin_id==B_TO_INTEGER && !argc) tag=RB_Q_FLT_TOI;
    } else if (argc==1 && !(flags & ~1u)) {
        if (((body->builtin_id==B_IDENTITY &&
             (klass==(rb_class *)rb_header_of(s->core[RB_CORE_NIL_CLASS]) ||
              klass==(rb_class *)rb_header_of(s->core[RB_CORE_TRUE_CLASS]) ||
              klass==(rb_class *)rb_header_of(s->core[RB_CORE_FALSE_CLASS]) ||
              klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYMBOL]))) ||
            (body->builtin_id==B_CASE_EQUAL &&
             klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYMBOL]))) &&
            (rb_fast_flags(s) & (RB_FAST_BOOL_EQ|RB_FAST_INT_EQ|RB_FAST_SYM_EQ))==
                (RB_FAST_BOOL_EQ|RB_FAST_INT_EQ|RB_FAST_SYM_EQ))
            tag=RB_Q_OBJ_EQ;
        else if (body->builtin_id==B_NOT_EQUAL &&
                 klass==(rb_class *)rb_header_of(s->core[RB_CORE_NIL_CLASS]) &&
                 (rb_fast_flags(s) & (RB_FAST_NIL_EQ|RB_FAST_INT_EQ))==(RB_FAST_NIL_EQ|RB_FAST_INT_EQ))
            tag=RB_Q_OBJ_NEQ;
        else if ((body->builtin_id==B_IDENTITY || body->builtin_id==B_NOT_EQUAL) &&
                 (rb_fast_flags(s) & RB_FAST_NIL_CMP))
            tag=body->builtin_id==B_IDENTITY ? RB_Q_OBJ_EQ : RB_Q_OBJ_NEQ;
    }
    if (!tag) return;
    if (!quicken_prepare(s,code)) return;
    if (tag==RB_Q_ARR_AT || tag==RB_Q_ARR_SET || tag==RB_Q_STR_EQ ||
        tag==RB_Q_HASH_KEY || tag==RB_Q_HASH_GET || tag==RB_Q_HASH_SET || tag==RB_Q_HASH_DELETE ||
        tag==RB_Q_FLT_ADD || tag==RB_Q_FLT_SUB || tag==RB_Q_FLT_MUL ||
        tag==RB_Q_OBJ_EQ || tag==RB_Q_OBJ_NEQ)
        code->words[ip]=(code->orig_words[ip]&0x00ffff00u)|tag|(site.args<<24);
    else
        code->words[ip]=(code->orig_words[ip]&~255u)|tag;
}
static RB_NOINLINE void quicken_class_new(rb_state *s, const rb_frame *caller, uint32_t ip,
                                          uint32_t ordinal, rb_site site, rb_class *klass) {
    rb_code *code=caller->code;
    uint32_t cur=code->words[ip]&255u;
    rb_init_cache *init=&s->init_cache[klass->cache_id & (RB_INIT_CACHE_SIZE-1)];
    if (!code->cref && caller->cref && (code->flags & (C_PROC|C_BLOCK))) {
        rb_gc_link(s,&code->h,&caller->cref->h);
        code->cref=caller->cref;
        if (caller->flags & RB_F_FAST_EXIT) ((rb_frame *)caller)->flags|=RB_F_FAST_RETURN;
    }
    if ((s->flags & RB_STRESS) || site.args>255u || caller->cref!=code->cref ||
        !rb_direct_local(caller) || ordinal>255u ||
        (cur!=OP_SEND && (cur<RB_Q_FIX_ADD || cur>RB_Q_LAST))) return;
    /* RB_Q_CLASS_NEW only copies positional arguments. Even with no
     * keywords in the send, **rest must receive a fresh empty hash. */
    if (s->gc.phase==RB_GC_SWEEP || init->epoch!=s->lookup_epoch || init->klass!=klass ||
        !init->method || !init->method->code || !(init->method->code->h.flags & RB_CODE_SIMPLE_PARAMETERS) ||
        site.argc!=simple_arity(init->method->code)) return;
    if (!quicken_prepare(s,code)) return;
    if (!code->ics) {
        uint32_t count=code->metadata_bytes/(uint32_t)sizeof(rb_site);
        rb_value saved=s->pending_error;
        if (count>256u) count=256u;
        if (ordinal>=count) return;
        code->ics=rb_mem(s,NULL,0,(size_t)count*sizeof(*code->ics));
        if (!code->ics) { s->pending_error=saved; return; }
        memset(code->ics,0,(size_t)count*sizeof(*code->ics));
        code->ic_count=(uint16_t)count;
        code->ic_epoch=s->quick_epoch;
    } else if (code->ic_epoch!=s->quick_epoch) {
        memset(code->ics,0,(size_t)code->ic_count*sizeof(*code->ics));
        code->ic_epoch=s->quick_epoch;
    }
    if (ordinal>=code->ic_count) return;
    if (cur==RB_Q_CLASS_NEW && code->ics[ordinal].klass) return;
    klass->flags |= RB_CLASS_CACHED;
    code->ics[ordinal]=(rb_site_ic){{{klass,init->method,init->origin,init->method->code}}};
    code->words[ip]=(code->orig_words[ip]&~255u)|RB_Q_CLASS_NEW;
}
void rb_quicken_cold_send(rb_state *s, const rb_frame *caller, rb_class *klass,
                          rb_method *body, rb_ancestor *origin, rb_value receiver) {
    if (s->gc.phase==RB_GC_SWEEP || !caller || !(caller->flags & RB_F_BYTECODE) ||
        caller->pc < 4 || (caller->pc & 3u))
        return;
    const rb_code *code = caller->code;
    if (!(code->h.flags & RB_CODE_SEALED) || (code->flags & C_WORD_MASK) != C_COMPACT)
        return;
    uint32_t ip = (caller->pc >> 2) - 1u;
    if (ip >= (code->word_count >> 2)) return;
    uint32_t w = code->words[ip];
    if ((w & 255u) != OP_SEND) return;
    uint32_t ordinal = w >> 24;
    if (ordinal >= code->metadata_bytes / (uint32_t)sizeof(rb_site)) return;
    rb_site sp = ((const rb_site *)code->metadata)[ordinal];
    if (sp.flags & (RB_ARGS_PACKED | RB_ARGS_KEYWORDS)) return;
    if (!body->code && body->builtin_id == B_NEW) {
        if (rb_type(receiver, RB_T_CLASS) && !(sp.flags & ~1u))
            quicken_class_new(s, caller, ip, ordinal, sp, (rb_class *)rb_header_of(receiver));
        return;
    }
    quicken_site(s, caller, ip, ordinal, sp, klass, body, origin);
}
#endif
static RB_NOINLINE int push_builtin_fast(rb_state *s, rb_fiber *f, rb_method *body, rb_ancestor *origin,
                                         rb_value receiver, uint32_t flags, const rb_value *argv, uint32_t argc,
                                         rb_value kw_val, uint32_t destination) {
    unsigned id=body->builtin_id;
    uint32_t base, slots, i;
    rb_frame *r;
    rb_cont *c;
    if (RB_UNLIKELY(s->gc.phase==RB_GC_SWEEP || !f->frame_count ||
                    s->next_identity >= (id==B_NEW ? UINT64_MAX-1 : UINT64_MAX) ||
                    (flags & (2u|RB_ARGS_TEXT|RB_TEXT_CHAIN))))
        return 0;
    if (kw_val!=RB_UNDEF) {
        int transport=id==B_CALL || id==B_NEW || id==B_EXCEPTION_BUILD || id==B_FIBER_RESUME ||
            id==B_TO_ENUM || id==B_SEND || id==B_PUBLIC_SEND || id==B_MISSING_DRIVER || id==B_PROC_PARAMETERS ||
            (id>=B_NATIVE && (s->natives[id-B_NATIVE].native_flags & RB_NATIVE_KW));
        if (kw_val!=RB_NIL && !rb_type(kw_val,RB_T_HASH)) return 0;
        if (!transport && rb_keyword_count(kw_val)) return 0;
    }
    slots=argc+8u;
    base=f->value_count;
    if (RB_UNLIKELY(slots<argc || f->frame_count>=f->frame_capacity || f->cont_count>=f->cont_capacity ||
                    slots>f->value_capacity-base))
        return 0;
    r=&f->frames[f->frame_count];
    memset(r,0,sizeof(*r));
    r->invocation=++s->next_identity;
    r->previous=f->frame_count-1;
    r->base=r->arg_base=base;
    r->nslot=slots;
    r->flags=RB_F_BUILTIN;
    r->handler=RB_NO_INDEX;
    r->destination=destination;
    r->unwind_base=r->continuation=f->cont_count;
    r->self=receiver;
    r->block=RB_NIL;
    r->keywords=kw_val;
    r->argc=argc;
    r->call_flags=flags;
    r->method=body;
    r->lookup_origin=origin;
    c=&f->continuations[f->cont_count];
    memset(c,0,sizeof(*c));
    c->pending.value=RB_NIL;
    for (i=0;i<argc;++i) f->values[base+i]=argv[i];
    for (;i<slots;++i) f->values[base+i]=RB_NIL;
    ++f->cont_count; ++f->frame_count; f->value_count+=slots;
    RB_PROFILE(RB_PROF_BUILTIN,id);
    if (RB_UNLIKELY(rb_gc_marking(s))) {
        rb_gc_link(s,&f->h,&body->h);
        rb_gc_link(s,&f->h,(rb_header *)origin);
        rb_gc_shade_value(s,receiver);
        if (rb_is_heap(kw_val)) rb_gc_shade(s,rb_header_of(kw_val));
        for (i=0;i<argc;++i) {
            rb_value v=f->values[base+i];
            if (rb_is_heap(v) || rb_is_symbol(v)) rb_gc_shade_value(s,v);
        }
    }
    return 1;
}

/* Keep the actual builtin frame for backtraces, suspension and unwinding.
 * With both cache hits we can enter its stage-3 continuation directly.
 * No stack growth or safepoint while argv or a weak target is borrowed. */
static RB_NOINLINE int push_symbol_send(rb_state *s, const rb_call_cache *outer,
        rb_value receiver, rb_site site, uint32_t args, uint32_t destination) {
    rb_fiber *f=s->current;
    const rb_value *argv=f->values+args;
    uint32_t argc=site.argc, flags=outer->body->builtin_id==B_SEND ? 4u : RB_CALL_PUBLIC;
    if (site.flags & RB_ARGS_PACKED) {
        if (argc!=1 || !rb_type(*argv,RB_T_ARRAY)) return 0;
        const rb_array *v=(const rb_array *)rb_header_of(*argv);
        argc=v->length;
        argv=v->items;
    }
    if (!argc || argc>5 || !rb_is_symbol(*argv) || s->next_identity>=UINT64_MAX-1 ||
        s->gc.phase!=RB_GC_IDLE || s->gc.debt>=s->gc.threshold || rb_gc_observed ||
        (s->flags & (RB_STRESS|RB_BOOT)) || rb_thread_has_interrupt(s) ||
        s->heap_limit!=SIZE_MAX || !s->fast_alloc) return 0;
    const rb_call_cache *hit=rb_send_target(s,outer->klass,*argv,flags);
    rb_code *code;
    if (!hit || !(code=hit->body->code) || !(code->h.flags&RB_CODE_SIMPLE_PARAMETERS) ||
        simple_arity(code)!=argc-1 || !code->init_regs ||
        f->frame_capacity-f->frame_count<2 ||
        (uint64_t)code->register_count+argc+11u>f->value_capacity-f->value_count) return 0;
    if (!push_builtin_fast(s,f,outer->body,outer->origin,receiver,site.flags&1u,
                           argv,argc,RB_UNDEF,destination)) return 0;
    rb_frame *send=&f->frames[f->frame_count-1];
    rb_site target={0,1,argc-1,flags};
    rb_site_ic ic={{{outer->klass,hit->body,hit->origin,code}}};
    if (rb_quick_push_ruby_plain(s,send,&ic,&target,receiver,argc)) {
        f->continuations[send->continuation].stage=3;
        ++s->instructions;
        RB_CACHE_EVENT(s,RB_CACHE_HIT);
    }
    RB_CACHE_EVENT(s,RB_CACHE_HIT);
    return 1;
}

int rb_fast_send_site(rb_state *s, const rb_frame *caller, uint32_t ordinal,
                      rb_value receiver, uint32_t args, uint32_t destination) {
    rb_fiber *f=s->current;
    const rb_code *ccode=caller->code;
    rb_site site=((const rb_site *)ccode->metadata)[ordinal];
    const rb_call_cache *cache;
    rb_class *klass;
    rb_method *body;
    rb_value block=RB_NIL;
    uint32_t flags=site.flags, lookup_flags, index, pc;
    if (s->next_identity==UINT64_MAX) return 0;
#if RB_FAST_FIXNUM
    if (flags==RB_CALL_HASH_STORE) {
        int fast=finish_leaf(s,f,caller,B_HASH_SET,receiver,args,(rb_leaf_args){site.argc,flags},destination);
#if RB_THREADED_DISPATCH && !defined(RB_MEASURE_LOOKUP)
        if (fast>0 && s->gc.phase!=RB_GC_SWEEP && !(s->flags & RB_STRESS) &&
            site.args<=255u && site.argc==2 && rb_direct_local(caller)) {
            rb_code *mc=(rb_code *)ccode;
            if (!mc->cref && caller->cref && (mc->flags & (C_PROC|C_BLOCK))) {
                rb_gc_link(s,&mc->h,&caller->cref->h);
                mc->cref=caller->cref;
                if (caller->flags & RB_F_FAST_EXIT) ((rb_frame *)caller)->flags|=RB_F_FAST_RETURN;
            }
            if (caller->cref==mc->cref) {
                uint32_t ip=(caller->pc-4)>>2, cur=mc->words[ip]&255u;
                if (cur==OP_SEND || (cur==RB_Q_HASH_SET && mc->quick_epoch!=s->lookup_epoch)) {
                    if (quicken_prepare(s,mc))
                        mc->words[ip]=(mc->orig_words[ip]&0x00ffff00u)|RB_Q_HASH_SET|(site.args<<24);
                }
            }
        }
#endif
        return fast;
    }
#endif
    if (s->gc.phase==RB_GC_SWEEP || (flags & ~(3u|RB_CALL_LITERAL|RB_ARGS_TEXT|RB_TEXT_CHAIN|RB_ARGS_KEYWORDS|RB_ARGS_PACKED))) return 0;
    if ((flags & RB_ARGS_PACKED) && (flags & ~(1u|RB_ARGS_PACKED))) return 0;
    if ((flags & RB_ARGS_KEYWORDS) && (flags & (2u|RB_ARGS_TEXT|RB_TEXT_CHAIN))) return 0;
    klass=rb_fast_lookup_class(s,receiver);
    lookup_flags=(flags & ~(RB_ARGS_TEXT|RB_TEXT_CHAIN|RB_ARGS_KEYWORDS|RB_ARGS_PACKED)) | RB_CACHE_SITE;
    pc=caller->pc-4;
    index=rb_receiver_index(s,ccode,pc,ordinal,klass);
    cache=&s->call_cache[index];
    /* A sealed (code, pc) with RB_CACHE_SITE uniquely fixes its selector. */
    if (cache->epoch!=s->lookup_epoch || cache->klass!=klass ||
        cache->code!=ccode || cache->pc!=pc ||
        cache->call_flags!=lookup_flags || cache->cref!=caller->cref) {
#if RB_CALL_CACHE_SIZE > 1
        cache=&s->call_cache[index^RB_CACHE_OTHER];
        if (cache->epoch!=s->lookup_epoch || cache->klass!=klass ||
            cache->code!=ccode || cache->pc!=pc ||
            cache->call_flags!=lookup_flags || cache->cref!=caller->cref)
            return 0;
#if RB_FAST_FIXNUM
        /* The primary way and cache misses both compute this send without
         * a builtin frame. Give a secondary hit the same step count via
         * immediate_call, including the usual overflow fallback. */
        if (s->fixnum_op[index^RB_CACHE_OTHER] && site.argc==1 && !(flags & ~1u) &&
            rb_is_fixnum(receiver) && rb_is_fixnum(f->values[args])) return 0;
#endif
#else
        return 0;
#endif
    }
    body=cache->body;
    if (body && body->builtin_id==B_BOUND_CALL) return 0;
    if (!body || (cache->entry->visibility && !(cache->entry->visibility==1 && (flags&1u)))) return 0;
    if (!body->code && (body->builtin_id==B_SEND || body->builtin_id==B_PUBLIC_SEND) &&
        !(flags & ~(1u|RB_ARGS_PACKED)) &&
        push_symbol_send(s,cache,receiver,site,args,destination)) return 1;
    if (flags & RB_ARGS_PACKED) return 0;
    if ((flags&RB_TEXT_CHAIN) && body->builtin_id!=B_STRING_ADD) {
        /* A replacement may retain its receiver. Drop private ownership
         * through the common fallback before exposing the String to Ruby. */
        if ((flags&RB_TEXT_CONSUME) && rb_type(receiver,RB_T_STRING)) return 0;
        flags&=~RB_TEXT_CHAIN;
    }
    if (flags & RB_ARGS_KEYWORDS) {
        int kw;
        uint32_t pos=site.argc-1u;
        rb_value kw_val=f->values[args+pos];
        if (body->code) {
            kw=rb_fast_push_kw(s,f,body->code,NULL,body->code->cref,body,cache->origin,receiver,
                               flags & ~RB_ARGS_KEYWORDS,args,pos,kw_val,destination,0,0);
        } else if (body->builtin_id==B_CALL && rb_type(receiver,RB_T_PROC)) {
            rb_proc *proc=(rb_proc *)rb_header_of(receiver);
            if (!(proc->flags & RB_PROC_LAMBDA)) return 0;
            kw=rb_fast_push_kw(s,f,proc->code,proc->env,proc->cref,NULL,NULL,proc->self,
                               flags & ~RB_ARGS_KEYWORDS,args,pos,kw_val,destination,1,1);
#if RB_FAST_FIXNUM
        } else if (body->builtin_id==B_NEW && !(flags & ~(1u|RB_ARGS_KEYWORDS|RB_CALL_LITERAL))) {
            kw=rb_fast_construct(s,f,receiver,args,pos,kw_val,destination);
#endif
        } else {
            kw=push_builtin_fast(s,f,body,cache->origin,receiver,
                                 flags & ~RB_ARGS_KEYWORDS,f->values+args,pos,kw_val,destination);
        }
        if (kw>0) RB_CACHE_EVENT(s,RB_CACHE_HIT);
        return kw;
    }
    if (!body->code && body->builtin_id!=B_CALL) {
#if RB_FAST_FIXNUM
        int fast;
        if (body->builtin_id==B_NEW) {
            if (flags & ~1u) return 0;
            fast=rb_fast_construct(s,f,receiver,args,site.argc,RB_UNDEF,destination);
        } else if (rb_core_iter_id(body->builtin_id)) {
            fast=rb_fast_core_iter(s,f,caller,body,cache->origin,receiver,args,site.argc,flags,destination);
        } else {
            if (flags & ~(1u|RB_ARGS_TEXT|RB_TEXT_CHAIN)) return 0;
            fast=finish_leaf(s,f,caller,body->builtin_id,receiver,args,(rb_leaf_args){site.argc,flags},destination);
        }
        if (fast>0) {
#if RB_THREADED_DISPATCH && !defined(RB_MEASURE_LOOKUP)
            if (fast>1) {
                uint32_t ip=pc>>2;
                if (RB_UNLIKELY((ccode->words[ip]&255u)==OP_SEND || ccode->quick_epoch!=s->lookup_epoch))
                    quicken_site(s,caller,ip,ordinal,site,klass,body,cache->origin);
            } else if (body->builtin_id==B_NEW) {
                uint32_t ip=pc>>2;
                if (RB_UNLIKELY((ccode->words[ip]&255u)==OP_SEND || ccode->quick_epoch!=s->lookup_epoch ||
                    ccode->ic_epoch!=s->quick_epoch || (ccode->ics && ordinal<ccode->ic_count && !ccode->ics[ordinal].klass)))
                    quicken_class_new(s,&f->frames[f->frame_count-2],ip,ordinal,site,(rb_class *)rb_header_of(receiver));
            }
#endif
            RB_CACHE_EVENT(s,RB_CACHE_HIT);
            return fast;
        }
        if (fast<0) return fast;
#endif
        if (body->builtin_id!=B_NEW && !(flags & (2u|RB_ARGS_TEXT|RB_TEXT_CHAIN)) &&
            push_builtin_fast(s,f,body,cache->origin,receiver,flags,f->values+args,site.argc,RB_UNDEF,destination)) {
            RB_CACHE_EVENT(s,RB_CACHE_HIT);
            return 1;
        }
        return 0;
    }
    if (flags&RB_ARGS_TEXT) return 0;
    if (flags&2u) {
        block=f->values[args+site.argc-1];
        if (rb_is_sblock(block) && (!body->code || !(body->code->h.flags & RB_CODE_BLOCK_BORROW))) {
            rb_target bh=(flags & RB_CALL_LITERAL) ? (rb_target){0,0} : caller->break_home;
            rb_status st=rb_materialize_sblock(s,f,block,bh,&block);
            if (st!=RB_OK) return st==RB_OOM ? -1 : 0;
            rb_register_store(s,f,args+site.argc-1,block);
        }
    }
#if RB_THREADED_DISPATCH && RB_FAST_FIXNUM && !defined(RB_MEASURE_LOOKUP)
    {
        uint32_t ip=pc>>2;
        if (RB_UNLIKELY((ccode->words[ip]&255u)==OP_SEND || ccode->quick_epoch!=s->lookup_epoch ||
            (body->code && (ccode->ic_epoch!=s->quick_epoch || (ccode->ics && ordinal<ccode->ic_count && !ccode->ics[ordinal].klass)))))
            quicken_site(s,caller,ip,ordinal,site,klass,body,cache->origin);
    }
#endif
    {
        int pushed=push_method_fast(s,f,body,cache->origin,receiver,block,flags,
                                    args,site.argc-((flags&2u)!=0),destination);
        if (pushed<=0) return pushed;
    }
    if ((flags&2u) && rb_is_sblock(block)) f->values[args+site.argc-1]=RB_NIL;
    RB_CACHE_EVENT(s,RB_CACHE_HIT);
    return 1;
}
#endif

rb_status rb_push_code(rb_state *s, rb_code *code, rb_env *outer, rb_binding *binding,
                       rb_value self, rb_target home, uint32_t argc, uint32_t args,
                       uint32_t destination) {
    return push_code(s,code,outer,binding,self,home,argc,args,destination,0,RB_UNDEF);
}
rb_status rb_push_code_keywords(rb_state *s, rb_code *code, rb_value self, uint32_t argc,
                                uint32_t args, uint32_t destination, rb_value keywords) {
    rb_target home={0,0}; return push_code(s,code,NULL,NULL,self,home,argc,args,destination,0,keywords);
}

/* Ruby block invocation bypasses Proc#call lookup. All source operands are
 * rooted in the caller's indexed window; no vector pointer survives the push. */
static rb_status push_proc(rb_state *s, rb_proc *proc, uint32_t argc, uint32_t args,
                            uint32_t destination, rb_value keywords, int blockarg) {
    rb_fiber *f = s->current;
    rb_frame *r;
    rb_status status;
    if (!proc || proc->h.type != RB_T_PROC || !proc->code)
        return rb_fail(s, RB_CORE_LOCAL_JUMP_ERROR, "no block given");
    if (args > f->value_count || argc > f->value_count - args ||
        (destination != RB_NO_INDEX && destination >= f->value_count))
        return rb_fail(s, RB_CORE_RUNTIME_ERROR, "invalid block argument window");
    status = push_code(s, proc->code, proc->env, NULL, proc->self, proc->return_home,
                       argc, args, destination,(proc->flags & RB_PROC_LAMBDA) && !blockarg ? RB_F_LAMBDA : 0,keywords);
    if (status != RB_OK) return status;
    r = &f->frames[f->frame_count-1];
    rb_gc_link(s, &f->h, (rb_header *)proc->cref); r->cref = proc->cref;
    if (proc->cref == proc->code->cref && (r->flags & RB_F_LAZY_ENV) &&
        (proc->code->h.flags & RB_CODE_SEALED) && (proc->code->flags & C_WORD_MASK))
        r->flags |= RB_F_FAST_RETURN;
    else
        r->flags &= ~RB_F_FAST_RETURN;
    rb_gc_store(s, &f->h, &r->block, proc->block);
    r->return_home = proc->return_home; r->break_home = proc->break_home;
    if ((proc->flags & RB_PROC_LAMBDA) && !blockarg) {
        r->return_home.fiber=f->identity; r->return_home.invocation=r->invocation;
        r->break_home=r->return_home;
    }
    return RB_OK;
}
rb_status rb_push_proc_keywords(rb_state *s, rb_proc *proc, uint32_t argc, uint32_t args,
                                uint32_t destination, rb_value keywords) {
    return push_proc(s,proc,argc,args,destination,keywords,0);
}
rb_status rb_push_proc_blockarg(rb_state *s, rb_proc *proc, uint32_t args, uint32_t destination) {
    return push_proc(s,proc,1,args,destination,RB_UNDEF,1);
}
rb_status rb_push_proc(rb_state *s, rb_proc *proc, uint32_t argc, uint32_t args, uint32_t destination) {
    return rb_push_proc_keywords(s,proc,argc,args,destination,RB_UNDEF);
}
