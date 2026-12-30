#include "rb_internal.h"

#ifdef RB_MEASURE_GC
const uint8_t rb_gc_observed = 1;
#else
const uint8_t rb_gc_observed = 0;
#endif

typedef struct rb_slab { struct rb_slab *next; uint64_t reserved; } rb_slab;
enum { RB_SLAB_BYTES = 32768 };
static const uint16_t pool_sizes[8] = { 64, 80, 96, 112, 128, 160, 192, 256 };

static inline int pool_class(size_t bytes) {
    if (bytes <= 64) return 0;
    if (bytes <= 128) return (int)((bytes - 49) >> 4);
    if (bytes <= 160) return 5;
    if (bytes <= 192) return 6;
    if (bytes <= 256) return 7;
    return -1;
}

void rb_pool_drain(rb_state *s) {
    rb_slab *slab = s->slabs;
    unsigned i;
    while (slab) {
        rb_slab *next = slab->next;
        free(slab);
        slab = next;
    }
    s->slabs = NULL;
    for (i = 0; i < 8; ++i) s->pools[i] = NULL;
}

static RB_NOINLINE void *pool_refill(rb_state *s, int cls) {
    size_t stride = pool_sizes[cls];
    rb_slab *slab = (rb_slab *)malloc(RB_SLAB_BYTES);
    unsigned char *base, *p;
    size_t count, i;
    if (!slab) return NULL;
    slab->next = s->slabs;
    slab->reserved = 0;
    s->slabs = slab;
    base = (unsigned char *)(slab + 1);
    count = (RB_SLAB_BYTES - sizeof(*slab)) / stride;
    p = base;
    for (i = 1; i < count; ++i) {
        unsigned char *next = p + stride;
        *(void **)p = next;
        p = next;
    }
    *(void **)p = s->pools[cls];
    s->pools[cls] = base + stride;
    return base;
}

static inline void *pool_take(rb_state *s, int cls) {
    void *p = s->pools[cls];
    if (RB_LIKELY(p != NULL)) {
        void *next = *(void **)p;
        s->pools[cls] = next;
        if (next) RB_PREFETCH(next);
        return p;
    }
    return pool_refill(s, cls);
}

static inline void pool_give(rb_state *s, void *p, int cls) {
    *(void **)p = s->pools[cls];
    s->pools[cls] = p;
}

static inline int exceeds_limit(rb_state *s, size_t growth) {
#if RB_ENABLE_JIT
    /* Ruby allocations have priority over the optional profile. Defer unmap
     * if native JIT code is currently active on the C call stack. */
    if (RB_UNLIKELY(growth > s->heap_limit || s->gc.allocated_bytes > s->heap_limit - growth)) {
        if (s->jit) {
#if RB_JIT_X64
            if (s->jit_mode && ((rb_jit_cache *)s->jit)->in_jit) {
                ((rb_jit_cache *)s->jit)->deferred_release = 1;
                return 1;
            }
#endif
            rb_jit_release(s);
        } else return 1;
    }
#endif
    return growth > s->heap_limit || s->gc.allocated_bytes > s->heap_limit - growth;
}

void *rb_mem(rb_state *s, void *old, size_t before, size_t after) {
    void *p;
    if (after > before && exceeds_limit(s, after - before)) goto oom;
    if (RB_LIKELY(s->fast_alloc)) {
        if (!after) {
            if (old) {
                int cls = pool_class(before);
                if (cls >= 0) pool_give(s, old, cls);
                else free(old);
            }
            s->gc.allocated_bytes -= before;
            return NULL;
        }
        if (!old) {
            int cls = pool_class(after);
            p = cls >= 0 ? pool_take(s, cls) : malloc(after);
            if (RB_UNLIKELY(!p)) goto oom;
        } else {
            int ocls = pool_class(before), ncls = pool_class(after);
            if (ocls >= 0 && ocls == ncls) {
                p = old;
            } else if (ocls >= 0 || ncls >= 0) {
                p = ncls >= 0 ? pool_take(s, ncls) : malloc(after);
                if (RB_UNLIKELY(!p)) goto oom;
                if (before) memcpy(p, old, before < after ? before : after);
                if (ocls >= 0) pool_give(s, old, ocls);
                else free(old);
            } else {
                p = realloc(old, after);
                if (RB_UNLIKELY(!p)) goto oom;
            }
        }
        s->gc.allocated_bytes = s->gc.allocated_bytes - before + after;
        if (s->gc.allocated_bytes > s->peak_bytes) s->peak_bytes = (size_t)s->gc.allocated_bytes;
        if (after > before) {
            uint64_t added = after - before;
            s->gc.debt = added > UINT64_MAX - s->gc.debt ? UINT64_MAX : s->gc.debt + added;
        }
        return p;
    }
    s->flags |= RB_IN_ALLOCATOR;
    RB_PROFILE(RB_PROF_ALLOC,after!=0);
    p = s->allocator(s->allocator_context, old, before, after);
    s->flags &= ~RB_IN_ALLOCATOR;
    if (!p && after) goto oom;
    s->gc.allocated_bytes = s->gc.allocated_bytes - before + after;
    if (s->gc.allocated_bytes > s->peak_bytes) s->peak_bytes = (size_t)s->gc.allocated_bytes;
    if (after > before) {
        uint64_t added = after - before;
        s->gc.debt = added > UINT64_MAX - s->gc.debt ? UINT64_MAX : s->gc.debt + added;
    }
    return p;
oom:
    rb_root_store(s, &s->pending_error, s->core[RB_CORE_OOM]);
    return NULL;
}

static inline uint8_t gc_color(const rb_header *h) {
    return (uint8_t)(h->color & RB_GC_COLOR_MASK);
}
static inline void gc_set_color(rb_header *h, uint8_t c) {
    h->color = (uint8_t)((h->color & ~RB_GC_COLOR_MASK) | c);
}
static inline int gc_gen_enabled(const rb_state *s) {
    return s->fast_alloc && !rb_gc_observed && !(s->flags & RB_STRESS) &&
           s->heap_limit == SIZE_MAX;
}
static inline int gc_is_meta(uint8_t type) {
    return type == RB_T_CODE || type == RB_T_CLASS || type == RB_T_MODULE ||
           type == RB_T_METHOD || type == RB_T_ANCESTOR || type == RB_T_CREF ||
           type == RB_T_NAME;
}
static inline int gc_is_pure_leaf(const rb_header *h) {
    return (h->type == RB_T_FLOAT || h->type == RB_T_BIGINT ||
            h->type == RB_T_STRING || h->type == RB_T_NAME) &&
           (!h->klass || (h->klass->h.color & RB_GEN_OLD)) &&
           (!h->ivars || (h->ivars->h.color & RB_GEN_OLD));
}
static inline uint64_t gc_young_threshold(const rb_state *s) {
    uint64_t n = 262144u; /* 256 KiB L2-friendly nursery. */
    if (s->heap_limit / 4 < n) n = s->heap_limit / 4;
    return n < 4096 ? 4096 : n;
}

RB_NOINLINE void rb_gc_remember_old(rb_state *s, rb_header *owner) {
    rb_gc *g = &s->gc;
    if (g->phase == RB_GC_SWEEP && owner->epoch != g->epoch) return;
    if (owner->color & RB_GEN_REMEMBERED) return;
    owner->color |= RB_GEN_REMEMBERED;
    if (g->rem_count == g->rem_cap) {
        uint32_t cap = g->rem_cap ? g->rem_cap * 2u : 64u;
        rb_header **p = (rb_header **)realloc(g->rem_old, (size_t)cap * sizeof(*p));
        if (!p) {
            /* Never inject OOM from a write barrier; degrade cleanly to Major GC. */
            owner->color &= (uint8_t)~RB_GEN_REMEMBERED;
            g->force_major = 1;
            g->rem_overflow = 1;
            return;
        }
        g->rem_old = p;
        g->rem_cap = cap;
    }
    g->rem_old[g->rem_count++] = owner;
}

static RB_NOINLINE void shade_gray(rb_gc *g, rb_header *h) {
    h->epoch = g->epoch; gc_set_color(h, RB_GRAY);
    h->flags |= RB_GC_QUEUED;
    h->gc_next = g->gray; g->gray = h;
}
static inline void shade_ptr(rb_state *s, rb_header *h) {
    rb_gc *g = &s->gc;
    if (h && h->epoch != g->epoch) shade_gray(g, h);
}
static RB_NOINLINE void shade_symbol(rb_state *s, rb_value v) {
    uint32_t i = rb_symbol_index(v);
    if (i < s->symbol_count && s->symbols[i].name &&
        s->symbols[i].generation == rb_symbol_generation(v))
        shade_ptr(s, s->symbols[i].name);
}
static inline void shade_val(rb_state *s, rb_value v) {
    if (rb_is_heap(v)) shade_ptr(s, (rb_header *)rb_heap_get(v));
    else if (rb_is_symbol(v)) shade_symbol(s, v);
}
static RB_NOINLINE void shade_values(rb_state *s, const rb_value *vals, uint32_t count) {
    uint32_t k;
    for (k = 0; k < count; ++k) shade_val(s, vals[k]);
}

static RB_ALWAYS_INLINE rb_header *object_alloc(rb_state *s, uint8_t type, size_t bytes, size_t zero_bytes, unsigned klass) {
    rb_header *h;
    if (RB_UNLIKELY(bytes > UINT32_MAX)) return NULL;
    if (RB_LIKELY(s->fast_alloc && bytes <= 256)) {
        int cls;
        if (RB_UNLIKELY(exceeds_limit(s, bytes))) {
            rb_root_store(s, &s->pending_error, s->core[RB_CORE_OOM]);
            return NULL;
        }
        cls = pool_class(bytes);
        h = (rb_header *)pool_take(s, cls);
        if (RB_UNLIKELY(!h)) {
            rb_root_store(s, &s->pending_error, s->core[RB_CORE_OOM]);
            return NULL;
        }
        s->gc.allocated_bytes += bytes;
        if (s->gc.allocated_bytes > s->peak_bytes) s->peak_bytes = (size_t)s->gc.allocated_bytes;
        s->gc.debt = bytes > UINT64_MAX - s->gc.debt ? UINT64_MAX : s->gc.debt + bytes;
    } else {
        h = rb_mem(s, NULL, 0, bytes);
        if (!h) return NULL;
    }
    switch (zero_bytes) {
    case 40: memset(h, 0, 40); break;
    case 56: memset(h, 0, 56); break;
    case 64: memset(h, 0, 64); break;
    case 72: memset(h, 0, 72); break;
    case 80: memset(h, 0, 80); break;
    case 104: memset(h, 0, 104); break;
    default: memset(h, 0, zero_bytes); break;
    }
    h->bytes = (uint32_t)bytes; h->type = type;
    if (type == RB_T_HASH || type == RB_T_PROC || type == RB_T_UPVALUE ||
        type == RB_T_FLOAT || type == RB_T_RANGE || type == RB_T_METHOD ||
        type == RB_T_ANCESTOR || type == RB_T_CREF || type == RB_T_EXCEPTION)
        h->flags = RB_GC_FAST_FREE;
    else if (type == RB_T_CLASS || type == RB_T_MODULE)
        ((rb_class *)h)->cache_id = ++s->next_class_id;
    h->epoch = s->gc.epoch; h->color = RB_BLACK;
    if (RB_UNLIKELY(gc_is_meta(type))) ++s->gc.young_meta;
    if (klass < RB_CORE_COUNT && rb_is_heap(s->core[klass])) {
        rb_class *c = (rb_class *)rb_header_of(s->core[klass]);
        h->klass = c;
        if (rb_gc_marking(s)) shade_ptr(s, &c->h);
    }
    h->alloc_next = s->gc.objects; s->gc.objects = h;
    return h;
}
rb_header *rb_object_alloc(rb_state *s, uint8_t type, size_t bytes, size_t zero_bytes, unsigned klass) {
    return object_alloc(s, type, bytes, zero_bytes, klass);
}
rb_header *rb_object_new(rb_state *s, uint8_t type, size_t bytes, unsigned klass) {
    return rb_object_alloc(s, type, bytes, bytes, klass);
}

/* Keep these constructors next to object_alloc so their fixed header
 * sizes and core classes specialize even in builds without LTO. */
rb_value rb_hash_new(rb_state *s) {
    rb_hash *h=(rb_hash *)object_alloc(s,RB_T_HASH,sizeof(*h),sizeof(*h),RB_CORE_HASH);
    if (!h) return RB_UNDEF;
    h->default_value=h->default_proc=RB_NIL; return rb_heap_value(h);
}
/* The nonmoving object owns short payloads in its allocation. Only the
 * header needs to be zeroed before publishing the String. Resumable
 * copies publish length as they progress, independently of capacity. */
static RB_ALWAYS_INLINE rb_string *string_alloc(rb_state *s, uint32_t capacity, size_t header) {
    uint32_t extra=capacity<=512 ? capacity : 0;
    rb_string *v=(rb_string *)object_alloc(s,RB_T_STRING,header+extra,header,RB_CORE_STRING);
    if (!v) return NULL;
    if (extra) {
        v->bytes=(unsigned char *)v+header;
        v->flags=RB_STR_EMBEDDED;
        if (header==sizeof(rb_string) && header+extra<=256) v->h.flags|=RB_GC_FAST_FREE;
    } else if (capacity) {
        v->bytes=rb_mem(s,NULL,0,capacity);
        if (!v->bytes) return NULL;
    }
    v->encoding=RB_ENC_UTF8; v->capacity=capacity;
    return v;
}
rb_string *rb_string_alloc(rb_state *s, uint32_t capacity) {
    return string_alloc(s,capacity,sizeof(rb_string));
}
rb_fstring *rb_fstring_alloc(rb_state *s, uint32_t capacity) {
    return (rb_fstring *)string_alloc(s,capacity,sizeof(rb_fstring));
}

RB_NOINLINE void rb_gc_shade(rb_state *s, rb_header *h) {
    shade_ptr(s, h);
}
RB_NOINLINE void rb_gc_shade_value(rb_state *s, rb_value v) {
    shade_val(s, v);
}
void rb_gc_rescan(rb_state *s, rb_header *h) {
    if (!rb_gc_marking(s) || h->epoch != s->gc.epoch) return;
    if (gc_color(h) == RB_BLACK) {
        gc_set_color(h, RB_GRAY); h->flags |= RB_GC_QUEUED;
        h->gc_next = s->gc.gray; s->gc.gray = h;
    } else if (s->gc.active == h) s->gc.overflow = 1;
}

void rb_gc_store(rb_state *s, rb_header *owner, rb_value *slot, rb_value v) {
    *slot = v;
    rb_gc_barrier_value_fast(s, owner, v);
}
void rb_gc_link(rb_state *s, rb_header *owner, rb_header *child) {
    rb_gc_link_fast(s, owner, child);
    /* Caller immediately performs the correctly typed pointer store. */
}
void rb_root_store(rb_state *s, rb_value *slot, rb_value v) {
    if (rb_gc_marking(s)) rb_gc_shade_value(s, v);
    *slot = v;
}

/* A plain instance with inline ivars keeps its Ruby type even after
 * conversion to pairs. Its payload follows the same scan and release rules
 * as a standalone table. The self edge is already marked on entry. */
static unsigned storage_type(const rb_header *h) {
    if (h->type==RB_T_OBJECT && (h->flags & (RB_TABLE_SHAPED|RB_TABLE_PAIRS))) {
        assert(h->ivars==(const rb_table *)h);
        return RB_T_TABLE;
    }
    return h->type;
}

/* Return one outgoing edge. Scan cursors never point into resizable storage. */
static RB_NOINLINE rb_value edge(rb_header *h, uint64_t *cursor, int *done) {
    uint64_t n = (*cursor)++;
    rb_header *p = NULL;
    *done = 0;
    if (n == 0) p = (rb_header *)h->klass;
    else if (n == 1) p = (rb_header *)h->ivars;
    else {
        n -= 2;
        switch (storage_type(h)) {
        case RB_T_AUTOLOAD: {
            rb_autoload *a=(rb_autoload *)h;
            if (!n) return a->owner;
            if (n==1) return a->name;
            if (n==2) return a->path;
            *done=1; break;
        }
        case RB_T_DATA: if (!n) return ((rb_data *)h)->reference; *done=1; break;
        case RB_T_RANGE: {
            rb_range *r=(rb_range *)h; if (!n) return r->first; if (n==1) return r->last; *done=1; break;
        }
        case RB_T_CLASS: case RB_T_MODULE: {
            rb_class *c = (rb_class *)h;
            rb_header *refs[] = {(rb_header *)c->superclass, (rb_header *)c->methods,
                (rb_header *)c->constants, (rb_header *)c->lookup_head};
            if (n < 4) p = refs[n]; else if (n == 4) return c->attached;
            else if (n == 5) return c->name;
            else *done = 1;
            break;
        }
        case RB_T_ANCESTOR: {
            rb_ancestor *a = (rb_ancestor *)h;
            if (n == 0) p = (rb_header *)a->module;
            else if (n == 1) p = (rb_header *)a->next;
            else if (n == 2) p = (rb_header *)a->host;
            else if (n == 3) p = (rb_header *)a->source; else *done = 1;
            break;
        }
        case RB_T_ARRAY: {
            rb_array *a = (rb_array *)h;
            if (n < a->length) return a->items[n];
            *done = 1; break;
        }
        case RB_T_TABLE: {
            rb_table *t = (rb_table *)h;
            if (t->h.flags & RB_TABLE_SHAPED) {
                if (n / 2 < rb_shape_count(t))
                    return n&1 ? *rb_shape_slot(t,(uint32_t)(n/2)) : rb_shape_key(t->shape,(uint32_t)(n/2));
                *done = 1; break;
            }
            if (n / 2 < t->used) {
                if (t->h.flags & RB_TABLE_PAIRS) {
                    rb_name_pair *pair=&t->pairs[n/2]; return (n&1) ? pair->value : pair->key;
                }
                rb_entry *e = &t->entries[n / 2];
                return e->state ? ((n & 1) ? e->value : e->key) : RB_NIL;
            }
            *done = 1; break;
        }
        case RB_T_HASH: {
            rb_hash *v = (rb_hash *)h;
            if (n == 0) p = (rb_header *)v->table;
            else if (n == 1) return v->default_value;
            else if (n == 2) return v->default_proc;
            else if (n - 3 < (uint64_t)v->small_len * 2u) {
                uint32_t idx = (uint32_t)(n - 3);
                return (idx & 1u) ? v->small[idx >> 1].value : v->small[idx >> 1].key;
            } else *done = 1;
            break;
        }
        case RB_T_CODE: {
            rb_code *c = (rb_code *)h;
            if (n == 0) p = (rb_header *)c->cref;
            else if (--n < c->constant_count) return c->constants[n];
            else if ((n -= c->constant_count) < c->local_count) return c->local_names[n];
            else *done = 1;
            break;
        }
        case RB_T_ENV: {
            rb_env *e = (rb_env *)h;
            if (n == 0) p = (rb_header *)e->outer;
            else if (n == 1) p = (rb_header *)e->code;
            else if (n == 2) p = (rb_header *)e->method;
            else if (n == 3) p = (rb_header *)e->lookup_origin;
            else if (n - 4 < e->nlocal && e->cells) p = (rb_header *)e->cells[n - 4];
            else *done = 1;
            break;
        }
        case RB_T_UPVALUE: {
            rb_upvalue *u = (rb_upvalue *)h;
            if (n == 0) p = (rb_header *)u->owner;
            else if (n == 1) p = (rb_header *)u->open_next;
            else if (n == 2) return u->closed; else *done = 1;
            break;
        }
        case RB_T_PROC: {
            rb_proc *v = (rb_proc *)h;
            if (n == 0) p = (rb_header *)v->code;
            else if (n == 1) p = (rb_header *)v->env;
            else if (n == 2) p = (rb_header *)v->cref;
            else if (n == 3) return v->self;
            else if (n == 4) return v->block; else *done = 1;
            break;
        }
        case RB_T_BINDING: {
            rb_binding *b = (rb_binding *)h;
            if (n == 0) p = (rb_header *)b->env;
            else if (n == 1) p = (rb_header *)b->cref;
            else if (n == 2) p = (rb_header *)b->dynamic_locals;
            else if (n == 3) return b->self;
            else if (n == 4) return b->block; else *done = 1;
            break;
        }
        case RB_T_METHOD: {
            rb_method *m = (rb_method *)h;
            if (n == 0) p = (rb_header *)m->code;
            else if (n == 1) p = (rb_header *)m->owner;
            else if (n == 2) return m->selector;
            else if (n == 3) p = (rb_header *)m->alias_origin; else *done = 1;
            break;
        }
        case RB_T_CREF: {
            rb_cref *c = (rb_cref *)h;
            if (n == 0) p = (rb_header *)c->outer;
            else if (n == 1) p = (rb_header *)c->scope;
            else if (n == 2) return c->refinements; else *done = 1;
            break;
        }
        case RB_T_EXCEPTION: {
            rb_exception *e = (rb_exception *)h;
            if (n == 0) return e->message;
            if (n == 1) return e->backtrace;
            if (n == 2) return e->cause;
            if (n == 3) return e->result;
            *done = 1; break;
        }
        case RB_T_ENUMERATOR: {
            rb_enumerator *e=(rb_enumerator *)h;
            rb_value refs[]={e->receiver,e->method,e->arguments,e->feed,e->peek,e->result,e->size_proc};
            if (n==0) p=(rb_header *)e->producer;
            else if (n<=7) return refs[n-1]; else *done=1;
            break;
        }
        case RB_T_FIBER: {
            rb_fiber *f = (rb_fiber *)h;
            /* Fixed cursor ranges keep truncating one vector from skipping
               unvisited edges in the next. Each range fits every uint32_t index. */
            const uint64_t frame_edges = UINT64_C(1) << 36;
            const uint64_t cont_edges = UINT64_C(1) << 37;
            rb_value roots[] = {f->exception, f->entry_proc, f->storage, f->transfer.value,
                f->request.receiver, f->request.selector, f->request.block, f->request.keywords,
                f->handled_exception};
            if (n < 9) return roots[n];
            if (n == 9) p = (rb_header *)f->open_upvalues;
             else if (n == 10) p = (rb_header *)f->resumer;
             else if (n == 11) p = (rb_header *)f->request.lookup_origin;
             else {
                 n += 2;
                 if (n < frame_edges) {
                     if (n - 14 < f->value_count) return f->values[n - 14];
                    n = frame_edges; *cursor = n + 1;
                }
                if (n < cont_edges) {
                    uint64_t index = n - frame_edges;
                    if (index / 8 < f->frame_count) {
                        rb_frame *r = &f->frames[index / 8];
                        rb_header *refs[] = {(rb_header *)r->code, (rb_header *)r->env,
                            (rb_header *)r->cref, (rb_header *)r->method, (rb_header *)r->lookup_origin};
                        index %= 8;
                        if (index < 5) p = refs[index];
                        else return index == 5 ? r->self : (index == 6 ? r->block : r->keywords);
                        break;
                    }
                    n = cont_edges; *cursor = n + 1;
                }
                if (n - cont_edges < f->cont_count) return f->continuations[n - cont_edges].pending.value;
                *done = 1;
            }
            break;
        }
        case RB_T_THREAD: {
            rb_thread *t = (rb_thread *)h;
            rb_value vals[] = {
                t->value, t->exception, t->entry_proc, t->entry_args,
                t->locals, t->name, t->async_exc,
                t->ec.pending_error, t->ec.handoff
            };
            if (n < 9) return vals[n];
            if (n == 9) p = (rb_header *)t->next_live;
            else if (n == 10) p = (rb_header *)t->ec.current;
            else if (n == 11) p = (rb_header *)t->ec.main_fiber;
            else if (n - 12 < t->ec.root_count) return t->ec.roots[n - 12].value;
            else *done = 1;
            break;
        }
        default: *done = 1; break;
        }
    }
    return p ? rb_heap_value(p) : RB_NIL;
}

static inline void free_mem(rb_state *s, void *p, size_t bytes) {
    if (RB_LIKELY(s->fast_alloc)) {
        int cls = pool_class(bytes);
        if (RB_LIKELY(cls >= 0)) pool_give(s, p, cls);
        else free(p);
        s->gc.allocated_bytes -= bytes;
        return;
    }
    s->flags |= RB_IN_ALLOCATOR;
    RB_PROFILE(RB_PROF_ALLOC, 0);
    s->allocator(s->allocator_context, p, bytes, 0);
    s->flags &= ~RB_IN_ALLOCATOR;
    s->gc.allocated_bytes -= bytes;
}

void rb_object_free(rb_state *s, rb_header *h) {
#define FREE(p, n) do { if (p) free_mem(s, (p), (n)); } while (0)
    switch (storage_type(h)) {
    case RB_T_DATA: {
        rb_data *data=(rb_data *)h;
        if (data->type && data->type->release) {
            s->flags|=RB_IN_ALLOCATOR;
            data->type->release(data->payload);
            s->flags&=~RB_IN_ALLOCATOR;
        }
        break;
    }
    case RB_T_STRING: { rb_string *v = (rb_string *)h;
        if (v->flags & RB_STR_INTERNED) {
            rb_fstring *entry=(rb_fstring *)v;
            *entry->prev=entry->next;
            if (entry->next) entry->next->prev=entry->prev;
            if (!--s->fstring_count) {
                FREE(s->fstrings,(size_t)s->fstring_capacity*sizeof(*s->fstrings));
                s->fstrings=NULL; s->fstring_capacity=0;
            }
        }
        if (!(v->flags & (RB_STR_STATIC_BYTES|RB_STR_EMBEDDED))) { FREE(v->bytes, v->capacity); }
        break; }
    case RB_T_BIGINT: { rb_bigint *v = (rb_bigint *)h;
        FREE(v->limbs, (size_t)v->capacity * 4); break; }
    case RB_T_ARRAY: { rb_array *v = (rb_array *)h;
        FREE(v->items, (size_t)v->capacity * sizeof(rb_value)); break; }
    case RB_T_TABLE: { rb_table *v = (rb_table *)h;
        if (h->flags & RB_TABLE_SHAPED) rb_shape_release(s, v->shape);
        else if (h->flags & RB_TABLE_PAIRS) { FREE(v->pairs, (size_t)v->capacity * sizeof(*v->pairs)); }
        else if (v->capacity>RB_HASH_INLINE) { FREE(v->entries,rb_hash_buffer_bytes(v->capacity)); }
        break; }
    case RB_T_CODE: { rb_code *v = (rb_code *)h;
        FREE(v->words, rb_code_bytes(v));
        FREE(v->constants, rb_code_storage(v,v->constant_count,8,C_SPARE_CONSTANTS));
        FREE(v->local_names, rb_code_storage(v,v->local_count,8,C_SPARE_LOCALS));
        FREE(v->handlers, rb_code_storage(v,v->handler_count,sizeof(rb_handler),C_SPARE_HANDLERS));
        FREE(v->metadata, rb_code_storage(v,v->metadata_bytes,1,C_SPARE_METADATA));
        FREE(v->ics, (size_t)v->ic_count * sizeof(*v->ics));
        FREE(v->orig_words, (size_t)(v->word_count >> 2) * sizeof(*v->orig_words));
        FREE(v->init_regs, (size_t)(v->register_count + 3u) * sizeof(*v->init_regs)); break; }
    case RB_T_ENV: { rb_env *v = (rb_env *)h;
        FREE(v->cells, (size_t)v->nlocal * sizeof(rb_upvalue *)); break; }
    case RB_T_FIBER: { rb_fiber *v = (rb_fiber *)h;
        FREE(v->values, (size_t)v->value_capacity * 8);
        FREE(v->frames, (size_t)v->frame_capacity * sizeof(rb_frame));
        FREE(v->continuations, (size_t)v->cont_capacity * sizeof(rb_cont)); break; }
    case RB_T_THREAD: { rb_thread *v = (rb_thread *)h;
        FREE(v->ec.roots, (size_t)v->ec.root_capacity * sizeof(*v->ec.roots)); break; }
    case RB_T_NAME: { rb_name *v = (rb_name *)h;
        uint32_t i = v->hash;
        if (i < s->symbol_count && s->symbols[i].name == h) {
            rb_symbol_entry *e = &s->symbols[i]; e->name = NULL;
            if (e->generation < 0xffffffu) {
                ++e->generation; e->next_free = s->free_symbol; s->free_symbol = i;
            }
        }
        break; }
    default: break;
    }
    free_mem(s, h, h->bytes);
#undef FREE
}

static inline int root_step(rb_state *s) {
    uint64_t n = s->gc.root_cursor++;
    if (n < RB_CORE_COUNT) shade_val(s, s->core[n]);
    else if (n == RB_CORE_COUNT) shade_val(s, s->pending_error);
    else if (n == RB_CORE_COUNT+1) shade_val(s, s->handoff);
    else if (n == RB_CORE_COUNT+2) shade_ptr(s, (rb_header *)s->current);
    else if (n == RB_CORE_COUNT+3) {
        shade_ptr(s, (rb_header *)s->main_fiber);
        if (RB_UNLIKELY(s->main_thread || s->threads_head || s->thread_class)) {
            shade_ptr(s, (rb_header *)s->main_thread);
            shade_ptr(s, (rb_header *)s->threads_head);
            shade_ptr(s, (rb_header *)s->thread_class);
            shade_ptr(s, (rb_header *)s->thread_error_class);
        }
    }
    else if (n - (RB_CORE_COUNT+4) < s->root_count) shade_val(s, s->roots[n - (RB_CORE_COUNT+4)].value);
    else return 0;
    return 1;
}
static inline void metric_add(uint64_t *value, uint32_t n) {
    *value = UINT64_MAX - *value < n ? UINT64_MAX : *value + n;
}
static inline void metric_inc(uint64_t *value) { if (*value != UINT64_MAX) ++*value; }
static inline uint64_t gc_live_bytes(const rb_state *s) {
    uint64_t live = s->gc.allocated_bytes;
#if RB_ENABLE_JIT
    if (s->jit) live -= rb_jit_bytes(s);
#endif
    return live;
}

/* ============================================================================
 * Non-moving Generational Minor GC (young nursery + remembered old set)
 * ============================================================================ */

static inline int minor_shade_ptr(rb_gc *g, rb_header *h, uint8_t minor_mark) {
    if (!h || (h->color & RB_GEN_OLD)) return 0;
    if (h->epoch != minor_mark) {
        h->epoch = minor_mark;
        h->gc_next = g->gray;
        g->gray = h;
    }
    /* Remains young after this Minor GC unless AGE1 non-Fiber/Thread (which promotes). */
    return !(h->color & RB_GEN_AGE1) || h->type == RB_T_FIBER || h->type == RB_T_THREAD;
}
static inline int minor_shade_sym(rb_state *s, rb_value v, uint8_t minor_mark) {
    uint32_t i = rb_symbol_index(v);
    if (i < s->symbol_count && s->symbols[i].name &&
        s->symbols[i].generation == rb_symbol_generation(v))
        return minor_shade_ptr(&s->gc, s->symbols[i].name, minor_mark);
    return 0;
}
static inline int minor_shade_val(rb_state *s, rb_value v, uint8_t minor_mark) {
    if (rb_is_heap(v)) return minor_shade_ptr(&s->gc, (rb_header *)rb_heap_get(v), minor_mark);
    if (rb_is_symbol(v)) return minor_shade_sym(s, v, minor_mark);
    return 0;
}

static int minor_scan_object(rb_state *s, rb_header *h, uint8_t minor_mark, int is_rem) {
    rb_gc *g = &s->gc;
    int young = 0;
    unsigned kind = storage_type(h);
    young |= minor_shade_ptr(g, (rb_header *)h->klass, minor_mark);
    young |= minor_shade_ptr(g, (rb_header *)h->ivars, minor_mark);
    switch (kind) {
    case RB_T_OBJECT: case RB_T_FLOAT: case RB_T_BIGINT:
    case RB_T_STRING: case RB_T_NAME:
        break;
    case RB_T_ARRAY: {
        rb_array *a = (rb_array *)h;
        for (uint32_t k = 0; k < a->length; ++k)
            young |= minor_shade_val(s, a->items[k], minor_mark);
        break;
    }
    case RB_T_HASH: {
        rb_hash *v = (rb_hash *)h;
        young |= minor_shade_ptr(g, (rb_header *)v->table, minor_mark);
        young |= minor_shade_val(s, v->default_value, minor_mark);
        young |= minor_shade_val(s, v->default_proc, minor_mark);
        for (uint32_t k = 0; k < v->small_len; ++k) {
            young |= minor_shade_val(s, v->small[k].key, minor_mark);
            young |= minor_shade_val(s, v->small[k].value, minor_mark);
        }
        break;
    }
    case RB_T_TABLE: {
        rb_table *t = (rb_table *)h;
        if (t->h.flags & RB_TABLE_SHAPED) {
            uint32_t count = rb_shape_count(t);
            if (t->shape && !(t->shape->flags & RB_SHAPE_OLD_NAMES)) {
                uint8_t me = g->shape_mark_epoch;
                if (is_rem || t->shape->mark_epoch != me) {
                    rb_shape *chain[RB_INLINE_FIELDS];
                    rb_shape *sh = t->shape;
                    uint32_t depth = 0;
                    int any_young = 0;
                    while (sh && !(sh->flags & RB_SHAPE_OLD_NAMES) && depth < RB_INLINE_FIELDS) {
                        chain[depth++] = sh;
                        sh = sh->parent;
                    }
                    for (; sh && !(sh->flags & RB_SHAPE_OLD_NAMES); sh = sh->parent) {
                        any_young |= minor_shade_sym(s, sh->name, minor_mark);
                        sh->mark_epoch = me;
                    }
                    for (uint32_t j = depth; j > 0; --j) {
                        rb_shape *node = chain[j - 1];
                        any_young |= minor_shade_sym(s, node->name, minor_mark);
                        if (!any_young) node->flags |= RB_SHAPE_OLD_NAMES;
                        node->mark_epoch = me;
                    }
                    young |= any_young;
                }
            }
            for (uint32_t k = 0; k < count; ++k)
                young |= minor_shade_val(s, *rb_shape_slot(t, k), minor_mark);
        } else if (t->h.flags & RB_TABLE_PAIRS) {
            for (uint32_t k = 0; k < t->used; ++k) {
                young |= minor_shade_val(s, t->pairs[k].key, minor_mark);
                young |= minor_shade_val(s, t->pairs[k].value, minor_mark);
            }
        } else {
            for (uint32_t k = 0; k < t->used; ++k) if (t->entries[k].state) {
                young |= minor_shade_val(s, t->entries[k].key, minor_mark);
                young |= minor_shade_val(s, t->entries[k].value, minor_mark);
            }
        }
        break;
    }
    case RB_T_UPVALUE: {
        rb_upvalue *u = (rb_upvalue *)h;
        young |= minor_shade_ptr(g, (rb_header *)u->owner, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)u->open_next, minor_mark);
        young |= minor_shade_val(s, u->closed, minor_mark);
        break;
    }
    case RB_T_PROC: {
        rb_proc *v = (rb_proc *)h;
        young |= minor_shade_ptr(g, (rb_header *)v->code, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)v->env, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)v->cref, minor_mark);
        young |= minor_shade_val(s, v->self, minor_mark);
        young |= minor_shade_val(s, v->block, minor_mark);
        break;
    }
    case RB_T_ENV: {
        rb_env *e = (rb_env *)h;
        young |= minor_shade_ptr(g, (rb_header *)e->outer, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)e->code, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)e->method, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)e->lookup_origin, minor_mark);
        if (e->cells) {
            for (uint32_t k = 0; k < e->nlocal; ++k)
                young |= minor_shade_ptr(g, (rb_header *)e->cells[k], minor_mark);
        }
        break;
    }
    case RB_T_CODE: {
        rb_code *c = (rb_code *)h;
        young |= minor_shade_ptr(g, (rb_header *)c->cref, minor_mark);
        for (uint32_t k = 0; k < c->constant_count; ++k)
            young |= minor_shade_val(s, c->constants[k], minor_mark);
        for (uint32_t k = 0; k < c->local_count; ++k)
            young |= minor_shade_val(s, c->local_names[k], minor_mark);
        break;
    }
    case RB_T_METHOD: {
        rb_method *m = (rb_method *)h;
        young |= minor_shade_ptr(g, (rb_header *)m->code, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)m->owner, minor_mark);
        young |= minor_shade_val(s, m->selector, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)m->alias_origin, minor_mark);
        break;
    }
    case RB_T_ANCESTOR: {
        rb_ancestor *a = (rb_ancestor *)h;
        young |= minor_shade_ptr(g, (rb_header *)a->module, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)a->next, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)a->host, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)a->source, minor_mark);
        break;
    }
    case RB_T_CLASS: case RB_T_MODULE: {
        rb_class *c = (rb_class *)h;
        young |= minor_shade_ptr(g, (rb_header *)c->superclass, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)c->methods, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)c->constants, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)c->lookup_head, minor_mark);
        young |= minor_shade_val(s, c->attached, minor_mark);
        young |= minor_shade_val(s, c->name, minor_mark);
        break;
    }
    case RB_T_CREF: {
        rb_cref *c = (rb_cref *)h;
        young |= minor_shade_ptr(g, (rb_header *)c->outer, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)c->scope, minor_mark);
        young |= minor_shade_val(s, c->refinements, minor_mark);
        break;
    }
    case RB_T_FIBER: {
        rb_fiber *f = (rb_fiber *)h;
        young |= minor_shade_val(s, f->exception, minor_mark);
        young |= minor_shade_val(s, f->entry_proc, minor_mark);
        young |= minor_shade_val(s, f->storage, minor_mark);
        young |= minor_shade_val(s, f->transfer.value, minor_mark);
        young |= minor_shade_val(s, f->request.receiver, minor_mark);
        young |= minor_shade_val(s, f->request.selector, minor_mark);
        young |= minor_shade_val(s, f->request.block, minor_mark);
        young |= minor_shade_val(s, f->request.keywords, minor_mark);
        young |= minor_shade_val(s, f->handled_exception, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)f->open_upvalues, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)f->resumer, minor_mark);
        young |= minor_shade_ptr(g, (rb_header *)f->request.lookup_origin, minor_mark);
        for (uint32_t k = 0; k < f->value_count; ++k)
            young |= minor_shade_val(s, f->values[k], minor_mark);
        for (uint32_t k = 0; k < f->frame_count; ++k) {
            const rb_frame *r = &f->frames[k];
            young |= minor_shade_ptr(g, (rb_header *)r->code, minor_mark);
            young |= minor_shade_ptr(g, (rb_header *)r->env, minor_mark);
            young |= minor_shade_ptr(g, (rb_header *)r->cref, minor_mark);
            young |= minor_shade_ptr(g, (rb_header *)r->method, minor_mark);
            young |= minor_shade_ptr(g, (rb_header *)r->lookup_origin, minor_mark);
            young |= minor_shade_val(s, r->self, minor_mark);
            young |= minor_shade_val(s, r->block, minor_mark);
            young |= minor_shade_val(s, r->keywords, minor_mark);
        }
        for (uint32_t k = 0; k < f->cont_count; ++k)
            young |= minor_shade_val(s, f->continuations[k].pending.value, minor_mark);
        break;
    }
    default: {
        uint64_t cur = 2;
        for (;;) {
            int done;
            rb_value v = edge(h, &cur, &done);
            if (done) break;
            young |= minor_shade_val(s, v, minor_mark);
        }
        break;
    }
    }
    return young;
}

static void gc_bump_shape_epoch(rb_state *s) {
    if (++s->gc.shape_mark_epoch == 0) {
        for (uint32_t c = 0; c < s->shape_chunk_count; ++c) {
            rb_shape *chunk = s->shape_chunks[c];
            for (uint32_t k = 0; k < RB_SHAPE_CHUNK; ++k) chunk[k].mark_epoch = 0;
        }
        s->gc.shape_mark_epoch = 1;
    }
}

static RB_NOINLINE void gc_minor(rb_state *s) {
    rb_gc *g = &s->gc;
    uint8_t minor_mark = (uint8_t)(g->epoch ^ 1u);
    uint32_t scanned = 0, swept = 0;
    assert(g->phase == RB_GC_IDLE && !g->gray && !g->active && !g->remembered);
    gc_bump_shape_epoch(s);
    /* 1. Trace roots into young space (stopping immediately at OLD objects). */
    for (uint32_t k = 0; k < RB_CORE_COUNT; ++k)
        (void)minor_shade_val(s, s->core[k], minor_mark);
    (void)minor_shade_val(s, s->pending_error, minor_mark);
    (void)minor_shade_val(s, s->handoff, minor_mark);
    (void)minor_shade_ptr(g, (rb_header *)s->current, minor_mark);
    (void)minor_shade_ptr(g, (rb_header *)s->main_fiber, minor_mark);
    if (RB_UNLIKELY(s->main_thread || s->threads_head || s->thread_class)) {
        (void)minor_shade_ptr(g, (rb_header *)s->main_thread, minor_mark);
        (void)minor_shade_ptr(g, (rb_header *)s->threads_head, minor_mark);
        (void)minor_shade_ptr(g, (rb_header *)s->thread_class, minor_mark);
        (void)minor_shade_ptr(g, (rb_header *)s->thread_error_class, minor_mark);
    }
    for (uint32_t k = 0; k < s->root_count; ++k)
        (void)minor_shade_val(s, s->roots[k].value, minor_mark);
    /* 2. Trace and compact remembered OLD objects. */
    if (g->rem_count) {
        uint32_t keep = 0;
        for (uint32_t k = 0; k < g->rem_count; ++k) {
            rb_header *o = g->rem_old[k];
            ++scanned;
            if (minor_scan_object(s, o, minor_mark, 1))
                g->rem_old[keep++] = o;
            else
                o->color &= (uint8_t)~RB_GEN_REMEMBERED;
        }
        g->rem_count = keep;
    }
    /* 3. Drain young gray worklist completely. */
    while (g->gray) {
        rb_header *h = g->gray;
        g->gray = h->gc_next;
        h->gc_next = NULL;
        ++scanned;
        (void)minor_scan_object(s, h, minor_mark, 0);
    }
    /* 4. Prune weak caches only for dead young entries (keep live ICs/JIT warm). */
#if RB_CALL_CACHE_SIZE
    for (uint32_t k = 0; k < RB_CONST_CACHE_SIZE; ++k) {
        rb_const_cache *cc = &s->const_cache[k];
        if (cc->epoch != s->lookup_epoch) continue;
        if ((cc->cref && !(cc->cref->h.color & RB_GEN_OLD) && cc->cref->h.epoch != minor_mark) ||
            (rb_is_heap(cc->value) && !(rb_header_of(cc->value)->color & RB_GEN_OLD) &&
             rb_header_of(cc->value)->epoch != minor_mark)) {
            cc->epoch = 0;
        } else if (rb_is_symbol(cc->name)) {
            uint32_t si = rb_symbol_index(cc->name);
            rb_header *nm = (si < s->symbol_count &&
                             s->symbols[si].generation == rb_symbol_generation(cc->name))
                                ? s->symbols[si].name : NULL;
            if (!nm || (!(nm->color & RB_GEN_OLD) && nm->epoch != minor_mark))
                cc->epoch = 0;
        }
    }
#endif
#if RB_ENABLE_JIT
    if (RB_UNLIKELY(g->young_meta && s->jit)) rb_jit_prune(s, minor_mark, 1);
#endif
    /* 5. Sweep ONLY the young list, promoting AGE1 survivors to g->old. */
    {
        rb_header *h = g->objects, *young = NULL, *old_head = g->old;
        uint64_t freed = 0;
        int dead_meta = 0;
        while (h) {
            rb_header *next = h->alloc_next;
            if (next) RB_PREFETCH(next);
            ++swept;
            if (h->epoch != minor_mark) {
                if (RB_UNLIKELY(gc_is_meta(h->type))) { --g->young_meta; dead_meta = 1; }
                if (RB_LIKELY(h->flags & RB_GC_FAST_FREE)) {
                    uint32_t sz = h->bytes;
                    pool_give(s, h, pool_class(sz));
                    freed += sz;
                } else if (h->type == RB_T_OBJECT && (h->flags & RB_TABLE_SHAPED) &&
                           (!((rb_table *)h)->shape || ((rb_table *)h)->shape->references > 1)) {
                    uint32_t sz = h->bytes;
                    if (((rb_table *)h)->shape) --((rb_table *)h)->shape->references;
                    pool_give(s, h, pool_class(sz));
                    freed += sz;
                } else if (h->type == RB_T_OBJECT && !(h->flags & (RB_TABLE_SHAPED | RB_TABLE_PAIRS))) {
                    uint32_t sz = h->bytes;
                    pool_give(s, h, pool_class(sz));
                    freed += sz;
                } else {
                    g->allocated_bytes -= freed; freed = 0;
                    g->objects = next; g->old = old_head;
                    rb_object_free(s, h);
                    old_head = g->old;
                }
            } else {
                h->epoch = g->epoch;
                if ((h->color & RB_GEN_AGE1) && h->type != RB_T_FIBER && h->type != RB_T_THREAD) {
                    h->color = (uint8_t)((h->color & ~(RB_GEN_AGE1 | RB_GC_COLOR_MASK)) |
                                         RB_GEN_OLD | RB_BLACK);
                    if (RB_UNLIKELY(gc_is_meta(h->type))) --g->young_meta;
                    h->alloc_next = old_head; old_head = h;
                    if (!gc_is_pure_leaf(h)) rb_gc_remember_old(s, h);
                } else {
                    if (h->type != RB_T_FIBER && h->type != RB_T_THREAD) h->color |= RB_GEN_AGE1;
                    h->alloc_next = young; young = h;
                }
            }
            h = next;
        }
        g->allocated_bytes -= freed;
        g->objects = young;
        g->old = old_head;
        if (RB_UNLIKELY(dead_meta)) rb_call_cache_clear(s);
    }
    g->debt = 0;
    ++s->collections;
    ++g->minor_collections;
    {
        uint32_t spent = scanned + swept;
        metric_inc(&g->metrics.steps);
        if (scanned) metric_add(&g->metrics.edges, scanned);
        if (swept) metric_add(&g->metrics.sweep, swept);
        g->metrics.last_step = spent;
        if (spent > g->metrics.max_step) g->metrics.max_step = spent;
        metric_add(&g->metrics.units, spent);
    }
    {
        uint64_t live = gc_live_bytes(s);
        if (live >= g->major_threshold) {
            g->force_major = 1;
            g->threshold = 4096;
        } else {
            g->threshold = gc_young_threshold(s);
        }
    }
}
#ifdef RB_MEASURE_GC
/* Measurement-only linkage: no clock, observer, or extra state in normal builds. */
uint64_t rb_measure_gc_begin(rb_state *s);
void rb_measure_gc_end(rb_state *s, uint32_t budget, uint64_t started);
static void gc_step_body(rb_state *s, uint32_t budget) {
#else
void rb_gc_step(rb_state *s, uint32_t budget) {
#endif
    rb_gc *g = &s->gc;
    uint32_t spent = 0;
    g->metrics.last_step = 0;
    if (!budget) return;
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR)) return;
    if (g->phase == RB_GC_IDLE) {
        if (g->debt < 4096 && !(s->flags & RB_STRESS)) return;
        assert(!g->remembered);
        g->debt = 0; g->epoch ^= 1; g->root_cursor = 0; g->phase = RB_GC_ROOTS;
        gc_bump_shape_epoch(s);
    }
    metric_inc(&g->metrics.steps);
    while (budget) {
        if (g->phase == RB_GC_SWEEP) {
            if (!g->unswept && g->unswept_old) {
                g->unswept = g->unswept_old;
                g->unswept_old = NULL;
            }
            rb_header *h = g->unswept, *objs = g->objects, *old_objs = g->old;
            uint8_t epoch = g->epoch;
            uint32_t swept = 0;
            int gen_on = gc_gen_enabled(s) && !g->rem_overflow;
            if (RB_LIKELY(s->fast_alloc)) {
                uint64_t freed = 0;
                for (;;) {
                    while (budget && h) {
                        rb_header *next = h->alloc_next;
                        if (next) RB_PREFETCH(next);
                        --budget; ++swept;
                        if (h->epoch != epoch) {
                            if (RB_UNLIKELY(!(h->color & RB_GEN_OLD) && gc_is_meta(h->type)))
                                --g->young_meta;
                            if (RB_LIKELY(h->flags & RB_GC_FAST_FREE)) {
                                uint32_t sz = h->bytes;
                                int cls = pool_class(sz);
                                pool_give(s, h, cls);
                                freed += sz;
                                h = next;
                            } else if (h->type == RB_T_OBJECT && (h->flags & RB_TABLE_SHAPED) &&
                                       (!((rb_table *)h)->shape || ((rb_table *)h)->shape->references > 1)) {
                                uint32_t sz = h->bytes;
                                if (((rb_table *)h)->shape) --((rb_table *)h)->shape->references;
                                pool_give(s, h, pool_class(sz));
                                freed += sz;
                                h = next;
                            } else if (h->type == RB_T_OBJECT && !(h->flags & (RB_TABLE_SHAPED | RB_TABLE_PAIRS))) {
                                uint32_t sz = h->bytes;
                                pool_give(s, h, pool_class(sz));
                                freed += sz;
                                h = next;
                            } else {
                                g->allocated_bytes -= freed; freed = 0;
                                g->unswept = next; g->objects = objs; g->old = old_objs;
                                rb_object_free(s, h);
                                h = g->unswept; objs = g->objects; old_objs = g->old;
                            }
                        } else if (h->color & RB_GEN_OLD) {
                            h->alloc_next = old_objs; old_objs = h; h = next;
                        } else if (gen_on && h->type != RB_T_FIBER && h->type != RB_T_THREAD) {
                            if (h->color & RB_GEN_AGE1) {
                                h->color = (uint8_t)((h->color & ~(RB_GEN_AGE1 | RB_GC_COLOR_MASK)) |
                                                     RB_GEN_OLD | RB_BLACK);
                                if (RB_UNLIKELY(gc_is_meta(h->type))) --g->young_meta;
                                h->alloc_next = old_objs; old_objs = h;
                                if (!gc_is_pure_leaf(h)) rb_gc_remember_old(s, h);
                            } else {
                                h->color |= RB_GEN_AGE1;
                                h->alloc_next = objs; objs = h;
                            }
                            h = next;
                        } else {
                            h->alloc_next = objs; objs = h; h = next;
                        }
                    }
                    if (!h && g->unswept_old) {
                        h = g->unswept_old;
                        g->unswept_old = NULL;
                        continue;
                    }
                    break;
                }
                g->allocated_bytes -= freed;
            } else {
                for (;;) {
                    while (budget && h) {
                        rb_header *next = h->alloc_next;
                        if (next) RB_PREFETCH(next);
                        --budget; ++swept;
                        if (h->epoch != epoch) {
                            if (RB_UNLIKELY(!(h->color & RB_GEN_OLD) && gc_is_meta(h->type)))
                                --g->young_meta;
                            g->unswept = next; g->objects = objs; g->old = old_objs;
                            rb_object_free(s, h);
                            h = g->unswept; objs = g->objects; old_objs = g->old;
                        } else if (h->color & RB_GEN_OLD) {
                            h->alloc_next = old_objs; old_objs = h; h = next;
                        } else {
                            h->alloc_next = objs; objs = h; h = next;
                        }
                    }
                    if (!h && g->unswept_old) {
                        h = g->unswept_old;
                        g->unswept_old = NULL;
                        continue;
                    }
                    break;
                }
            }
            g->unswept = h; g->objects = objs; g->old = old_objs;
            if (swept) { metric_add(&g->metrics.sweep, swept); spent += swept; }
            if (budget && !h && !g->unswept_old) {
                uint64_t live = gc_live_bytes(s);
                uint64_t next;
                g->old_bytes = live;
                g->major_threshold = live + (live > 262144u ? live : 262144u);
                g->force_major = 0;
                if (gc_gen_enabled(s) && !g->rem_overflow) {
                    next = gc_young_threshold(s);
                } else {
                    next = live;
                    if (s->heap_limit / 4 < next) next = s->heap_limit / 4;
                    if (next < 4096) next = 4096;
                }
                --budget; ++spent;
                metric_inc(&g->metrics.transitions);
                g->phase = RB_GC_IDLE; ++s->collections; ++g->major_collections;
                g->threshold = next;
                rb_sync_quick_epoch(s);
                break;
            }
        } else if (g->overflow || g->recovery) {
            if (!g->recovery) {
                g->overflow = 0; g->recovery = 1; g->recovery_cursor = g->objects;
                /* The active gray object is not in the queue or the BLACK
                   recovery set. Its already-scanned prefix must be revisited. */
                if (g->active) g->scan_cursor = 0;
            }
            if (g->recovery_cursor) {
                rb_header *rc = g->recovery_cursor;
                uint8_t epoch = g->epoch;
                uint32_t rec = 0;
                while (budget && rc) {
                    rb_header *next = rc->alloc_next;
                    --budget; ++rec;
                    if (rc->epoch == epoch && gc_color(rc) == RB_BLACK) {
                        gc_set_color(rc, RB_GRAY); rc->flags |= RB_GC_QUEUED;
                        rc->gc_next = g->gray; g->gray = rc;
                    }
                    rc = next;
                }
                g->recovery_cursor = rc;
                metric_add(&g->metrics.recovery, rec); spent += rec;
            } else if (g->recovery == 1 && g->old) {
                g->recovery = 2; g->recovery_cursor = g->old;
            } else {
                g->recovery = 0; --budget; ++spent;
                metric_inc(&g->metrics.transitions);
            }
        } else if (g->phase == RB_GC_ROOTS) {
            uint32_t roots = 0;
            while (budget && root_step(s)) { --budget; ++roots; }
            if (roots) { metric_add(&g->metrics.roots, roots); spent += roots; }
            if (budget) {
                --budget; ++spent;
                metric_inc(&g->metrics.transitions);
                g->phase = RB_GC_MARK;
            }
        } else if (g->active || g->gray) {
            uint32_t edges = 0, trans = 0;
            while (budget) {
                rb_header *h = g->active;
                unsigned kind;
                if (!h) {
                    h = g->gray;
                    if (!h) break;
                    g->gray = h->gc_next;
                    h->gc_next = NULL; h->flags &= (uint8_t)~RB_GC_QUEUED;
                    g->active = h; g->scan_cursor = 0;
                }
                kind = storage_type(h);
                if (g->scan_cursor == 0) {
                    uint32_t need;
                    switch (kind) {
                    case RB_T_OBJECT: case RB_T_FLOAT: case RB_T_BIGINT:
                    case RB_T_STRING: case RB_T_NAME:
                        if (budget >= 3) {
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            need = 3; goto finish_black;
                        }
                        break;
                    case RB_T_TABLE:
                        if (budget >= 2) {
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            g->scan_cursor = 2; budget -= 2; edges += 2;
                        }
                        break;
                    case RB_T_ARRAY:
                        if (budget >= 2) {
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            g->scan_cursor = 2; budget -= 2; edges += 2;
                        }
                        break;
                    case RB_T_CODE:
                        if (budget >= 3) {
                            rb_code *c = (rb_code *)h;
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            shade_ptr(s, (rb_header *)c->cref);
                            g->scan_cursor = 3; budget -= 3; edges += 3;
                        }
                        break;
                    case RB_T_HASH: {
                        rb_hash *v = (rb_hash *)h;
                        uint32_t extra = (uint32_t)v->small_len * 2u;
                        if (budget >= 6 + extra) {
                            uint32_t k;
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            shade_ptr(s, (rb_header *)v->table);
                            shade_val(s, v->default_value);
                            shade_val(s, v->default_proc);
                            for (k = 0; k < v->small_len; ++k) {
                                shade_val(s, v->small[k].key);
                                shade_val(s, v->small[k].value);
                            }
                            need = 6 + extra; goto finish_black;
                        }
                        break;
                    }
                    case RB_T_UPVALUE:
                        if (budget >= 6) {
                            rb_upvalue *u = (rb_upvalue *)h;
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            shade_ptr(s, (rb_header *)u->owner);
                            shade_ptr(s, (rb_header *)u->open_next);
                            shade_val(s, u->closed);
                            need = 6; goto finish_black;
                        }
                        break;
                    case RB_T_PROC:
                        if (budget >= 8) {
                            rb_proc *v = (rb_proc *)h;
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            shade_ptr(s, (rb_header *)v->code);
                            shade_ptr(s, (rb_header *)v->env);
                            shade_ptr(s, (rb_header *)v->cref);
                            shade_val(s, v->self);
                            shade_val(s, v->block);
                            need = 8; goto finish_black;
                        }
                        break;
                    case RB_T_ENV: {
                        rb_env *e = (rb_env *)h;
                        uint32_t nc = e->cells ? e->nlocal : 0;
                        if (nc <= UINT32_MAX - 7 && budget >= 7 + nc) {
                            uint32_t k;
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            shade_ptr(s, (rb_header *)e->outer);
                            shade_ptr(s, (rb_header *)e->code);
                            shade_ptr(s, (rb_header *)e->method);
                            shade_ptr(s, (rb_header *)e->lookup_origin);
                            for (k = 0; k < nc; ++k) shade_ptr(s, (rb_header *)e->cells[k]);
                            need = 7 + nc; goto finish_black;
                        }
                        break;
                    }
                    case RB_T_METHOD:
                        if (budget >= 7) {
                            rb_method *m = (rb_method *)h;
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            shade_ptr(s, (rb_header *)m->code);
                            shade_ptr(s, (rb_header *)m->owner);
                            shade_val(s, m->selector);
                            shade_ptr(s, (rb_header *)m->alias_origin);
                            need = 7; goto finish_black;
                        }
                        break;
                    case RB_T_ANCESTOR:
                        if (budget >= 7) {
                            rb_ancestor *a = (rb_ancestor *)h;
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            shade_ptr(s, (rb_header *)a->module);
                            shade_ptr(s, (rb_header *)a->next);
                            shade_ptr(s, (rb_header *)a->host);
                            shade_ptr(s, (rb_header *)a->source);
                            need = 7; goto finish_black;
                        }
                        break;
                    case RB_T_CLASS: case RB_T_MODULE:
                        if (budget >= 9) {
                            rb_class *c = (rb_class *)h;
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            shade_ptr(s, (rb_header *)c->superclass);
                            shade_ptr(s, (rb_header *)c->methods);
                            shade_ptr(s, (rb_header *)c->constants);
                            shade_ptr(s, (rb_header *)c->lookup_head);
                            shade_val(s, c->attached);
                            shade_val(s, c->name);
                            need = 9; goto finish_black;
                        }
                        break;
                    case RB_T_CREF:
                        if (budget >= 6) {
                            rb_cref *c = (rb_cref *)h;
                            shade_ptr(s, (rb_header *)h->klass);
                            shade_ptr(s, (rb_header *)h->ivars);
                            shade_ptr(s, (rb_header *)c->outer);
                            shade_ptr(s, (rb_header *)c->scope);
                            shade_val(s, c->refinements);
                            need = 6; goto finish_black;
                        }
                        break;
                    default: break;
                    }
                    if (!budget) break;
                    goto scan_partial;
                finish_black:
                    gc_set_color(h, RB_BLACK); g->active = NULL;
                    budget -= need; edges += need - 1; ++trans;
                    continue;
                }
            scan_partial:
                if (kind == RB_T_TABLE && g->scan_cursor >= 2) {
                    rb_table *t = (rb_table *)h;
                    uint64_t off = g->scan_cursor - 2;
                    uint32_t total = (t->h.flags & RB_TABLE_SHAPED) ? rb_shape_count(t) : t->used;
                    if (off >= 2 * (uint64_t)total) {
                        gc_set_color(h, RB_BLACK); g->active = NULL;
                        --budget; ++trans;
                        continue;
                    }
                    if (!(off & 1u) && budget >= 2) {
                        uint32_t idx = (uint32_t)(off >> 1);
                        uint32_t rem = total - idx;
                        uint32_t take = (budget >> 1) < rem ? (budget >> 1) : rem;
                        uint32_t k;
                        if (t->h.flags & RB_TABLE_SHAPED) {
                            uint8_t me = g->shape_mark_epoch;
                            if (t->shape && t->shape->mark_epoch != me) {
                                rb_shape *sh;
                                for (sh = t->shape; sh && sh->mark_epoch != me; sh = sh->parent) {
                                    shade_symbol(s, sh->name);
                                    sh->mark_epoch = me;
                                }
                            }
                            for (k = 0; k < take; ++k) shade_val(s, *rb_shape_slot(t, idx + k));
                        } else if (t->h.flags & RB_TABLE_PAIRS) {
                            const rb_name_pair *pairs = t->pairs + idx;
                            for (k = 0; k < take; ++k) {
                                shade_val(s, pairs[k].key);
                                shade_val(s, pairs[k].value);
                            }
                        } else {
                            const rb_entry *ent = t->entries + idx;
                            for (k = 0; k < take; ++k) if (ent[k].state) {
                                shade_val(s, ent[k].key);
                                shade_val(s, ent[k].value);
                            }
                        }
                        g->scan_cursor += 2 * (uint64_t)take;
                        budget -= 2 * take; edges += 2 * take;
                        if (idx + take == total && budget) {
                            gc_set_color(h, RB_BLACK); g->active = NULL;
                            --budget; ++trans;
                        }
                        continue;
                    }
                }
                if (kind == RB_T_ARRAY && g->scan_cursor >= 2) {
                    rb_array *a = (rb_array *)h;
                    uint64_t idx = g->scan_cursor - 2;
                    if (idx < a->length) {
                        uint32_t rem = (uint32_t)(a->length - idx);
                        uint32_t take = budget < rem ? budget : rem;
                        shade_values(s, a->items + idx, take);
                        g->scan_cursor += take; budget -= take; edges += take;
                        continue;
                    }
                    if (!budget) break;
                    gc_set_color(h, RB_BLACK); g->active = NULL;
                    --budget; ++trans;
                    continue;
                }
                if (kind == RB_T_CODE && g->scan_cursor >= 3) {
                    rb_code *c = (rb_code *)h;
                    uint64_t idx = g->scan_cursor - 3;
                    if (idx < c->constant_count) {
                        uint32_t rem = (uint32_t)(c->constant_count - idx);
                        uint32_t take = budget < rem ? budget : rem;
                        shade_values(s, c->constants + idx, take);
                        g->scan_cursor += take; budget -= take; edges += take;
                        continue;
                    }
                    idx -= c->constant_count;
                    if (idx < c->local_count) {
                        uint32_t rem = (uint32_t)(c->local_count - idx);
                        uint32_t take = budget < rem ? budget : rem;
                        shade_values(s, c->local_names + idx, take);
                        g->scan_cursor += take; budget -= take; edges += take;
                        continue;
                    }
                    if (!budget) break;
                    gc_set_color(h, RB_BLACK); g->active = NULL;
                    --budget; ++trans;
                    continue;
                }
                if (kind == RB_T_FIBER) {
                    rb_fiber *f = (rb_fiber *)h;
                    const uint64_t frame_edges = UINT64_C(1) << 36;
                    const uint64_t cont_edges = UINT64_C(1) << 37;
                    uint64_t cur = g->scan_cursor;
                    if (cur >= 14 && cur < frame_edges && cur - 14 < f->value_count) {
                        uint32_t idx = (uint32_t)(cur - 14);
                        uint32_t rem = f->value_count - idx;
                        uint32_t take = budget < rem ? budget : rem;
                        shade_values(s, f->values + idx, take);
                        g->scan_cursor = cur + take; budget -= take; edges += take;
                        continue;
                    }
                    if (cur >= frame_edges && cur < cont_edges && !((cur - frame_edges) & 7u) && budget >= 8) {
                        uint64_t fi = (cur - frame_edges) >> 3;
                        if (fi < f->frame_count) {
                            const rb_frame *r = &f->frames[fi];
                            shade_ptr(s, (rb_header *)r->code);
                            shade_ptr(s, (rb_header *)r->env);
                            shade_ptr(s, (rb_header *)r->cref);
                            shade_ptr(s, (rb_header *)r->method);
                            shade_ptr(s, (rb_header *)r->lookup_origin);
                            shade_val(s, r->self);
                            shade_val(s, r->block);
                            shade_val(s, r->keywords);
                            g->scan_cursor = cur + 8; budget -= 8; edges += 8;
                            continue;
                        }
                    }
                }
                {
                    int done;
                    rb_value v = edge(h, &g->scan_cursor, &done);
                    --budget;
                    if (!done) { ++edges; shade_val(s, v); }
                    else { gc_set_color(h, RB_BLACK); g->active = NULL; ++trans; }
                }
            }
            if (edges) { metric_add(&g->metrics.edges, edges); spent += edges; }
            if (trans) { metric_add(&g->metrics.transitions, trans); spent += trans; }
        } else if (g->phase == RB_GC_MARK) {
            --budget; ++spent;
            metric_inc(&g->metrics.transitions);
            g->phase = RB_GC_REMARK; g->root_cursor = 0;
        } else if (g->remembered) {
            rb_fiber *f = g->remembered;
            assert(g->phase == RB_GC_REMARK && f->h.epoch == g->epoch && gc_color(&f->h) == RB_BLACK);
            g->remembered = f->remembered_next;
            f->remembered_next = NULL;
            f->h.flags &= (uint8_t)~RB_FIBER_REMEMBERED;
            /* Use the ordinary budgeted scan, including its Symbol handling.
             * Drain gray work again before taking another remembered Fiber. */
            rb_gc_rescan(s, &f->h);
            --budget; ++spent;
            metric_inc(&g->metrics.transitions);
        } else {
            uint32_t roots = 0;
            while (budget && !g->gray && root_step(s)) { --budget; ++roots; }
            if (roots) { metric_add(&g->metrics.roots, roots); spent += roots; }
            if (budget && !g->gray) {
                --budget; ++spent;
                metric_inc(&g->metrics.transitions);
                if (g->rem_count) {
                    uint32_t keep = 0;
                    for (uint32_t k = 0; k < g->rem_count; ++k) {
                        rb_header *o = g->rem_old[k];
                        if (o->epoch == g->epoch) g->rem_old[keep++] = o;
                        else o->color &= (uint8_t)~RB_GEN_REMEMBERED;
                    }
                    g->rem_count = keep;
                }
                rb_call_cache_clear(s);
#if RB_ENABLE_JIT
                if (s->jit) rb_jit_prune(s, g->epoch, 0);
#endif
                g->phase = RB_GC_SWEEP;
                g->unswept = g->objects; g->objects = NULL;
                g->unswept_old = g->old; g->old = NULL;
                s->active_quick_epoch = UINT64_MAX;
            }
        }
    }
    g->metrics.last_step = spent;
    if (spent > g->metrics.max_step) g->metrics.max_step = spent;
    metric_add(&g->metrics.units, spent);
}
#ifdef RB_MEASURE_GC
void rb_gc_step(rb_state *s, uint32_t budget) {
    uint64_t started = rb_measure_gc_begin(s);
    gc_step_body(s, budget);
    rb_measure_gc_end(s, budget, started);
}
#endif
void rb_gc_poll(rb_state *s) {
    rb_gc *g=&s->gc;
    uint64_t trigger=g->threshold < 4096 ? 4096 : g->threshold, extra;
    uint32_t budget;
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR)) return;
    if (RB_UNLIKELY(rb_thread_has_interrupt(s))) rb_thread_poll(s);
    if (g->phase==RB_GC_IDLE && g->debt<trigger && !(s->flags & RB_STRESS)) {
        rb_gc_step(s,0); return;
    }
    if (g->phase == RB_GC_IDLE && gc_gen_enabled(s) && !g->force_major && !g->rem_overflow) {
        gc_minor(s);
        return;
    }
    extra=g->debt/16;
    if (extra>248) extra=248;
    budget=8+(uint32_t)extra;
    /* On the slab allocator, short batches during tracing let many new
     * objects survive until the next cycle. Give all active phases the
     * sweep floor, charging only the work backed by allocation debt. */
    if (g->phase!=RB_GC_IDLE) {
        if (s->fast_alloc && budget<64) budget=64;
        g->debt-=extra*16;
    }
    rb_gc_step(s,budget);
}
void rb_collect(rb_state *s) {
    uint64_t trigger;
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR)) return;
    s->gc.debt = 4096;
    do { rb_gc_step(s, 1024); } while (s->gc.phase != RB_GC_IDLE);
    if (gc_gen_enabled(s) && !s->gc.rem_overflow) {
        s->gc.threshold = gc_young_threshold(s);
    } else {
        trigger = gc_live_bytes(s) >> 2;
        s->gc.threshold = trigger < 4096 ? 4096 : trigger;
    }
}
