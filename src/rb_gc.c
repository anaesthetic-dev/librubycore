#include "rb_internal.h"

void *rb_mem(rb_state *s, void *old, size_t before, size_t after) {
    void *p;
    if (after > before && (after - before > s->heap_limit ||
        s->gc.allocated_bytes > s->heap_limit - (after - before))) goto oom;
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

rb_header *rb_object_new(rb_state *s, uint8_t type, size_t bytes, unsigned klass) {
    rb_header *h;
    if (bytes > UINT32_MAX) return NULL;
    h = rb_mem(s, NULL, 0, bytes);
    if (!h) return NULL;
    memset(h, 0, bytes);
    h->bytes = (uint32_t)bytes; h->type = type;
    if (type==RB_T_CLASS || type==RB_T_MODULE) ((rb_class *)h)->cache_id=++s->next_class_id;
    h->epoch = s->gc.epoch; h->color = RB_BLACK;
    if (klass < RB_CORE_COUNT && rb_is_heap(s->core[klass]))
        h->klass = (rb_class *)rb_header_of(s->core[klass]);
    h->alloc_next = s->gc.objects; s->gc.objects = h;
    rb_gc_link(s, h, (rb_header *)h->klass);
    return h;
}

void rb_gc_shade(rb_state *s, rb_header *h) {
    if (!h || h->epoch == s->gc.epoch) return;
    h->epoch = s->gc.epoch; h->color = RB_GRAY;
    h->flags |= RB_GC_QUEUED;
    h->gc_next = s->gc.gray; s->gc.gray = h;
}
void rb_gc_shade_value(rb_state *s, rb_value v) {
    if (rb_is_heap(v)) rb_gc_shade(s, rb_header_of(v));
    else if (rb_is_symbol(v)) {
        uint32_t i = rb_symbol_index(v);
        if (i < s->symbol_count && s->symbols[i].name &&
            s->symbols[i].generation == rb_symbol_generation(v))
            rb_gc_shade(s, s->symbols[i].name);
    }
}
void rb_gc_rescan(rb_state *s, rb_header *h) {
    if (!rb_gc_marking(s) || h->epoch != s->gc.epoch) return;
    if (h->color == RB_BLACK) {
        h->color = RB_GRAY; h->flags |= RB_GC_QUEUED;
        h->gc_next = s->gc.gray; s->gc.gray = h;
    } else if (s->gc.active == h) s->gc.overflow = 1;
}

void rb_gc_store(rb_state *s, rb_header *owner, rb_value *slot, rb_value v) {
    if (rb_gc_marking(s) && owner->epoch == s->gc.epoch) rb_gc_shade_value(s, v);
    *slot = v;
}
void rb_gc_link(rb_state *s, rb_header *owner, rb_header *child) {
    if (child && rb_gc_marking(s) && owner->epoch == s->gc.epoch) rb_gc_shade(s, child);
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
static rb_value edge(rb_header *h, uint64_t *cursor, int *done) {
    uint64_t n = (*cursor)++;
    rb_header *p = NULL;
    *done = 0;
    if (n == 0) p = (rb_header *)h->klass;
    else if (n == 1) p = (rb_header *)h->ivars;
    else {
        n -= 2;
        switch (storage_type(h)) {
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
                    return n&1 ? t->shaped_values[n/2] : rb_shape_key(t->shape,(uint32_t)(n/2));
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
            else if (n == 2) return v->default_proc; else *done = 1;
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
        default: *done = 1; break;
        }
    }
    return p ? rb_heap_value(p) : RB_NIL;
}

void rb_object_free(rb_state *s, rb_header *h) {
#define FREE(p, n) do { if (p) rb_mem(s, (p), (n), 0); } while (0)
    switch (storage_type(h)) {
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
        if (h->flags & RB_TABLE_SHAPED) rb_shape_release(v->shape);
        else if (h->flags & RB_TABLE_PAIRS) { FREE(v->pairs, (size_t)v->capacity * sizeof(*v->pairs)); }
        else if (v->capacity>RB_HASH_INLINE) { FREE(v->entries,rb_hash_buffer_bytes(v->capacity)); }
        break; }
    case RB_T_CODE: { rb_code *v = (rb_code *)h;
        FREE(v->words, rb_code_bytes(v));
        FREE(v->constants, rb_code_storage(v,v->constant_count,8,C_SPARE_CONSTANTS));
        FREE(v->local_names, rb_code_storage(v,v->local_count,8,C_SPARE_LOCALS));
        FREE(v->handlers, rb_code_storage(v,v->handler_count,sizeof(rb_handler),C_SPARE_HANDLERS));
        FREE(v->metadata, rb_code_storage(v,v->metadata_bytes,1,C_SPARE_METADATA)); break; }
    case RB_T_ENV: { rb_env *v = (rb_env *)h;
        FREE(v->cells, (size_t)v->nlocal * sizeof(rb_upvalue *)); break; }
    case RB_T_FIBER: { rb_fiber *v = (rb_fiber *)h;
        FREE(v->values, (size_t)v->value_capacity * 8);
        FREE(v->frames, (size_t)v->frame_capacity * sizeof(rb_frame));
        FREE(v->continuations, (size_t)v->cont_capacity * sizeof(rb_cont)); break; }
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
    rb_mem(s, h, h->bytes, 0);
#undef FREE
}

static int root_step(rb_state *s) {
    uint64_t n = s->gc.root_cursor++;
    if (n < RB_CORE_COUNT) rb_gc_shade_value(s, s->core[n]);
    else if (n == RB_CORE_COUNT) rb_gc_shade_value(s, s->pending_error);
    else if (n == RB_CORE_COUNT+1) rb_gc_shade_value(s, s->handoff);
    else if (n == RB_CORE_COUNT+2) rb_gc_shade(s, (rb_header *)s->current);
    else if (n == RB_CORE_COUNT+3) rb_gc_shade(s, (rb_header *)s->main_fiber);
    else if (n - (RB_CORE_COUNT+4) < s->root_count) rb_gc_shade_value(s, s->roots[n - (RB_CORE_COUNT+4)].value);
    else return 0;
    return 1;
}
static void metric_inc(uint64_t *value) { if (*value != UINT64_MAX) ++*value; }
#ifdef RB_MEASURE_GC
/* Measurement-only linkage: no clock, observer, or extra state in normal builds. */
uint64_t rb_measure_gc_begin(rb_state *s);
void rb_measure_gc_end(rb_state *s, uint32_t budget, uint64_t started);
static void gc_step_body(rb_state *s, uint32_t budget) {
#else
void rb_gc_step(rb_state *s, uint32_t budget) {
#endif
    rb_gc *g = &s->gc;
    g->metrics.last_step = 0;
    if (!budget) return;
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR)) return;
    if (g->phase == RB_GC_IDLE) {
        if (g->debt < 4096 && !(s->flags & RB_STRESS)) return;
        assert(!g->remembered);
        g->debt = 0; g->epoch ^= 1; g->root_cursor = 0; g->phase = RB_GC_ROOTS;
    }
    metric_inc(&g->metrics.steps);
    while (budget--) {
        uint64_t *category = &g->metrics.transitions;
        ++g->metrics.last_step;
        if (g->metrics.last_step > g->metrics.max_step) g->metrics.max_step = g->metrics.last_step;
        metric_inc(&g->metrics.units);
        if (g->phase == RB_GC_SWEEP) {
            rb_header *h = g->unswept;
            if (!h) {
                metric_inc(category); g->phase = RB_GC_IDLE; ++s->collections; return;
            }
            category = &g->metrics.sweep;
            g->unswept = h->alloc_next;
            if (h->epoch != g->epoch) rb_object_free(s, h);
            else { h->alloc_next = g->objects; g->objects = h; }
        } else if (g->overflow || g->recovery) {
            if (!g->recovery) {
                g->overflow = 0; g->recovery = 1; g->recovery_cursor = g->objects;
                /* The active gray object is not in the queue or the BLACK
                   recovery set. Its already-scanned prefix must be revisited. */
                if (g->active) g->scan_cursor = 0;
            }
            if (g->recovery_cursor) {
                category = &g->metrics.recovery;
                rb_header *h = g->recovery_cursor; g->recovery_cursor = h->alloc_next;
                if (h->epoch == g->epoch && h->color == RB_BLACK) rb_gc_rescan(s, h);
            } else g->recovery = 0;
        } else if (g->phase == RB_GC_ROOTS) {
            if (!root_step(s)) g->phase = RB_GC_MARK;
            else category = &g->metrics.roots;
        } else if (g->active || g->gray) {
            int done;
            rb_value v;
            if (!g->active) {
                g->active = g->gray; g->gray = g->gray->gc_next;
                g->active->gc_next = NULL; g->active->flags &= (uint8_t)~RB_GC_QUEUED;
                g->scan_cursor = 0;
            }
            v = edge(g->active, &g->scan_cursor, &done);
            if (!done) { category = &g->metrics.edges; rb_gc_shade_value(s, v); }
            else { g->active->color = RB_BLACK; g->active = NULL; }
        } else if (g->phase == RB_GC_MARK) {
            g->phase = RB_GC_REMARK; g->root_cursor = 0;
        } else if (g->remembered) {
            rb_fiber *f = g->remembered;
            assert(g->phase == RB_GC_REMARK && f->h.epoch == g->epoch && f->h.color == RB_BLACK);
            g->remembered = f->remembered_next;
            f->remembered_next = NULL;
            f->h.flags &= (uint8_t)~RB_FIBER_REMEMBERED;
            /* Use the ordinary budgeted scan, including its Symbol handling.
             * Drain gray work again before taking another remembered Fiber. */
            rb_gc_rescan(s, &f->h);
        } else if (!root_step(s)) {
            rb_call_cache_clear(s);
            g->phase = RB_GC_SWEEP; g->unswept = g->objects; g->objects = NULL;
        } else category = &g->metrics.roots;
        metric_inc(category);
    }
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
    uint64_t trigger=g->allocated_bytes/4, extra=g->debt/16;
    uint32_t budget;
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR)) return;
    if (trigger<4096) trigger=4096;
    if (g->phase==RB_GC_IDLE && g->debt<trigger && !(s->flags & RB_STRESS)) {
        rb_gc_step(s,0); return;
    }
    if (extra>248) extra=248;
    budget=8+(uint32_t)extra;
    /* Debt starts cycles; during a cycle it also pays for additional tracing.
     * The eight-unit floor makes progress without further allocations. */
    if (g->phase!=RB_GC_IDLE) g->debt-=extra*16;
    rb_gc_step(s,budget);
}
void rb_collect(rb_state *s) {
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR)) return;
    s->gc.debt = 4096;
    do { rb_gc_step(s, 1024); } while (s->gc.phase != RB_GC_IDLE);
}
