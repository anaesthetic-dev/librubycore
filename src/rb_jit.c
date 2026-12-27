#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define RB_JIT_INTERNAL
#include "rb_internal.h"

#if RB_ENABLE_JIT
#if RB_JIT_X64
#include <time.h>
#endif

_Static_assert(sizeof(rb_jit_profile) <= 8192, "JIT profile budget");
_Static_assert(sizeof(rb_jit_cache) <= 16384, "JIT metadata budget");
_Static_assert(!(RB_JIT_CAPACITY & (RB_JIT_CAPACITY - 1)), "power of two");

/* ============================================================================
 * 1. Profiling, cache lifecycle, eviction and W^X publication
 * ============================================================================ */

static RB_NOINLINE rb_jit_profile *profile_new(rb_state *s) {
    rb_value pending = s->pending_error;
    uint64_t debt = s->gc.debt;
    size_t bytes = s->jit_mode ? sizeof(rb_jit_cache) : sizeof(rb_jit_profile);
    rb_jit_profile *profile = rb_mem(s, NULL, 0, bytes);
    if (!profile) {
        /* Optional metadata must never inject an exception into the VM. */
        rb_root_store(s, &s->pending_error, pending);
        s->jit_enabled = s->jit_mode = 0;
        return NULL;
    }
    s->gc.debt = debt; /* Fixed storage, not garbage the next cycle can reclaim. */
    memset(profile, 0, bytes);
    s->jit = profile;
    return profile;
}

#if RB_JIT_X64
static void jit_unmap(rb_state *s, rb_jit_loop *loop) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    unsigned index = (unsigned)(loop - cache->loops);
    const rb_jit_site *site = &s->jit->sites[index];
    if (site->pc & RB_JIT_CALL) {
        uint16_t *hint = &cache->blocks[block_hash(site->code)];
        if (*hint == index + 1) {
            *hint = 0;
            --cache->block_hints;
        }
    }
    rb_jit_arch_unmap(loop->page);
    s->gc.allocated_bytes -= RB_JIT_PAGE;
    cache->committed -= RB_JIT_PAGE;
    cache->used -= loop->size;
    loop->page = NULL;
    loop->size = 0;
    ++cache->retired;
}
#endif

/* Native regions have no callouts. Invalidation, sweep, suspension and
 * allocator callbacks can only occur after they return. */
static void retire(rb_state *s, unsigned i) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (s->jit_trace == &s->jit->sites[i]) s->jit_trace = NULL;
    if (cache->recorded == &s->jit->sites[i]) cache->recorded = NULL;
    rb_jit_loop *loop = &cache->loops[i];
#if RB_JIT_X64
    if (loop->page) jit_unmap(s, loop);
#endif
    *loop = (rb_jit_loop){0};
}

void rb_jit_invalidate(rb_state *s) {
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_site *site = &s->jit->sites[i];
        if (!site->code || site->pc == RB_JIT_ENTRY) continue;
        retire(s, i);
        site->hits = 0;
    }
}

void rb_jit_release(rb_state *s) {
    rb_jit_profile *profile = s->jit;
    if (profile && s->jit_mode) rb_jit_invalidate(s);
    size_t bytes = rb_jit_bytes(s);
    s->jit_enabled = s->jit_mode = 0;
    s->jit = NULL;
    if (profile) rb_mem(s, profile, bytes, 0);
}

void rb_jit_prune(rb_state *s, uint8_t epoch) {
    int pruned = 0;
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_site *site = &s->jit->sites[i];
        if (site->code && site->code->h.epoch != epoch) {
            if (s->jit_mode) retire(s, i);
            pruned |= site->pc == RB_JIT_ENTRY;
            site->code = NULL;
        }
    }
#if RB_JIT_X64
    if (pruned && s->jit_mode) {
        rb_jit_cache *cache = (rb_jit_cache *)s->jit;
        for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
            rb_jit_site *site = &cache->profile.sites[i];
            if (!cache->loops[i].page) continue;
            int dead = 0;
            if (site->pc & RB_JIT_CALL) {
                const call_plan *p = call_info(&cache->loops[i]);
                for (unsigned j = 0; j < p->bodies; ++j) dead |= !call_code(s, p, j);
            } else {
                const rb_jit_objects *o = loop_info(&cache->loops[i]);
                for (unsigned j = 0; j < o->count; ++j) {
                    const rb_jit_dispatch *d = &o->sends[j];
                    dead |= !s->jit->sites[d->key].code;
                    if (d->super_key) dead |= !s->jit->sites[d->super_key - 1].code;
                }
            }
            if (dead) {
                retire(s, i);
                site->hits = 0;
            }
        }
    }
#else
    (void)pruned;
#endif
}

static inline rb_jit_site *probe(rb_state *s, const rb_code *code, uint32_t pc, int count) {
    rb_jit_profile *profile = s->jit;
    rb_jit_site *empty = NULL;
    unsigned start = (unsigned)((uintptr_t)code >> 4) + (pc >> 2) * 37u;
    if (RB_UNLIKELY(!profile)) {
        if (!count) return NULL;
        profile = profile_new(s);
        if (!profile) return NULL;
    }
    /* Sweep can leave holes. Probe past them before inserting a new key. */
    for (unsigned i = 0; i < RB_JIT_PROBES; ++i) {
        rb_jit_site *site = &profile->sites[(start + i) & (RB_JIT_CAPACITY - 1)];
        if (site->code == code && site->pc == pc) {
            if (count && site->hits != UINT32_MAX) ++site->hits;
            return site;
        }
        if (!site->code && !empty) empty = site;
    }
    if (!count) return NULL;
    if (empty) *empty = (rb_jit_site){code, pc, 1};
    else if (profile->dropped != UINT64_MAX) ++profile->dropped;
    return empty;
}

RB_NOINLINE void rb_jit_record(rb_state *s, const rb_code *code, uint32_t pc) {
    (void)probe(s, code, pc, 1);
}

#if RB_JIT_X64
_Static_assert(sizeof(rb_jit_call_ir) + RB_JIT_PAGE <= 64 * 1024, "call compiler scratch budget");

size_t rb_jit_scratch_bytes(void) {
    return sizeof(rb_jit_call_ir) + RB_JIT_PAGE + rb_jit_arch_buffer_bytes();
}

static int jit_key(rb_state *s, const rb_code *code, uint8_t *key) {
    rb_jit_site *site = probe(s, code, RB_JIT_ENTRY, 0);
    if (!site) {
        site = probe(s, code, RB_JIT_ENTRY, 1);
        if (!site) return 0;
        site->hits = 0;
    }
    *key = (uint8_t)(site - s->jit->sites);
    return 1;
}

/* Sample a short warmup window. This pointer only addresses a slot in the
 * fixed table. A non-local exit can abandon the loop, so bound work even if
 * no further backedge is taken. No code, frame or operand is retained here. */
RB_NOINLINE void rb_jit_branch(rb_state *s, const rb_code *code, uint32_t index, int yes) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    rb_jit_site *site = s->jit_trace;
    if (!--cache->trace_fuel) s->jit_trace = NULL;
    unsigned i = index - (site->pc >> 2);
    if (code != site->code || i >= RB_JIT_INSNS - 1 ||
        index + 1 >= (code->word_count >> 2)) return;
    unsigned op = code->words[index + 1] & 255u;
    if (op >= RB_I_AD) op -= RB_I_AD;
    if (op != OP_BRANCH_TRUE && op != OP_BRANCH_FALSE) return;
    i += (op == OP_BRANCH_TRUE) == yes;
    cache->paths.seen[i >> 3] |= (uint8_t)(1u << (i & 7));
}

static uint32_t after(uint32_t hits, unsigned n) {
    return hits > UINT32_MAX - n ? UINT32_MAX : hits + n;
}

static uint64_t cpu_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)) return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

enum { MISS_LIMIT = 4, MAX_MISSES = 10, REBUILD = MAX_MISSES + 1, MAX_SLICES = 64 };

/* Drop just the users of the dying shape before its slot can be recycled.
 * Unrelated collections must not turn healthy pages into permanent misses.
 * Keep the existing version budget even for repeatedly recreated shapes. */
void rb_jit_forget_shape(rb_state *s, const rb_shape *shape) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    unsigned index = (unsigned)(shape - s->shapes);
    uint64_t bit = UINT64_C(1) << index;
    if (!(cache->shapes & bit)) return;
    cache->shapes &= ~bit;
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_loop *loop = &cache->loops[i];
        if (!loop->page) continue;
        rb_jit_site *site = &cache->profile.sites[i];
        if (site->pc & RB_JIT_CALL) {
            if (call_info(loop)->shape != index + 1) continue;
        } else if (!(loop_info(loop)->shapes & bit)) continue;
        jit_unmap(s, loop);
        loop->misses = 0;
        loop->retry = loop->versions < RB_JIT_VERSIONS ? after(site->hits, RB_JIT_HOT) : UINT32_MAX;
    }
}

/* Every region retains exactly one page. The common denominator cancels:
 * estimate two ns saved per reached bytecode, less the measured build cost.
 * Cap history and halve the resident's weight every 4096 other backedges.
 * The wrapping clock is only a ranking hint, never an execution guard. */
static int64_t benefit(const rb_jit_cache *cache, const rb_jit_loop *loop) {
    uint32_t hits = cache->profile.sites[loop - cache->loops].hits;
    if (hits > 16384) hits = 16384;
    if (loop->page) {
        uint32_t age = (cache->clock - loop->last_use) >> 12;
        hits >>= age > 14 ? 14 : age;
    }
    return (int64_t)hits * loop->weight * 2 - 1000 * (int64_t)loop->cost_us;
}

static uint32_t reconsider(uint32_t hits) {
    return hits > UINT32_MAX / 4 ? UINT32_MAX : hits * 4;
}

static int make_room(rb_state *s, rb_jit_loop *loop, uint32_t hits) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (loop->page) {
        jit_unmap(s, loop);
        return 1;
    }
    if (cache->committed + RB_JIT_PAGE <= s->jit_limit) return 1;
    if (hits >= RB_JIT_HOT * 4) {
        rb_jit_loop *victim = NULL;
        ++cache->ranked;
        for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
            rb_jit_loop *p = &cache->loops[i];
            if (p->page && (!victim || benefit(cache, p) < benefit(cache, victim))) victim = p;
        }
        int64_t gain = benefit(cache, loop);
        if (victim && gain > 0 && gain * 4 > benefit(cache, victim) * 5) {
            uint32_t old = cache->profile.sites[victim - cache->loops].hits;
            victim->retry = victim->versions < RB_JIT_VERSIONS ? reconsider(old) : UINT32_MAX;
            jit_unmap(s, victim);
            ++cache->evicted;
            return 1;
        }
    }
    loop->retry = reconsider(hits);
    return 0;
}

/* No code bytes are ever simultaneously writable and executable. The only
 * owning pointer is published after the entire region is immutable. */
static int publish(rb_state *s, rb_jit_loop *loop, const uint8_t *code, unsigned size,
                   unsigned handler, const void *tail, size_t bytes) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (size > RB_JIT_PAGE || bytes > RB_JIT_PAGE - size ||
        cache->committed + RB_JIT_PAGE > s->jit_limit ||
        s->heap_limit < RB_JIT_PAGE || s->gc.allocated_bytes > s->heap_limit - RB_JIT_PAGE)
        return 0;
    void *page = rb_jit_arch_publish(code, size, tail, bytes);
    if (!page) return 0;
    s->gc.allocated_bytes += RB_JIT_PAGE;
    if (s->peak_bytes < s->gc.allocated_bytes) s->peak_bytes = s->gc.allocated_bytes;
    cache->committed += RB_JIT_PAGE;
    if (cache->peak < cache->committed) cache->peak = cache->committed;
    cache->used += size;
    ++cache->compiled;
    loop->retry = 0;
    loop->size = (uint16_t)size;
    loop->handler = (uint16_t)handler;
    loop->last_use = cache->clock;
    loop->page = page;
    return 1;
}

/* ============================================================================
 * 2. Shared loop and object-reader analysis (architecture-independent)
 * ============================================================================ */

enum { ANALYZE_UNSUPPORTED, ANALYZE_RETRY, ANALYZE_READY };

static unsigned observed(const rb_jit_paths *paths, unsigned i) {
    return (paths->seen[i >> 3] >> (i & 7)) & 1u;
}

/* Prove a subset of entry equalities from the sealed, unquickened code.
 * Restrict the proof to a bounded body with a straight-line constant prefix,
 * disjoint temporary slots and an explicit list of known destinations. Scan
 * even cold blocks: they can run in the interpreter between native slices. */
static void prologue_constants(rb_jit_region *body, const rb_code *code) {
    unsigned n = code->word_count >> 2;
    if (n > 512 || code->handler_count > 32) return;
    rb_jit_slots constants = {0};
    int prefix = 1;
    for (unsigned i = 0; i < n; ++i) {
        unsigned w = code->orig_words[i], op = w & 255u, a = (w >> 8) & 255u;
        if (op >= RB_I_PAIR) return;
        if (op >= RB_I_AD) op -= RB_I_AD;
        if (op != OP_CONST) prefix = 0;
        switch (op) {
        case OP_CONST:
            if (prefix && a >= code->local_count && jit_slot_has(&body->fixed, a) &&
                (w >> 16) < code->constant_count &&
                code->constants[w >> 16] == (rb_value)(int64_t)body->value[a]) {
                jit_slot_mark(&constants, a);
                break;
            }
            jit_slot_clear(&constants, a);
            break;
        case OP_MOVE: case OP_GET: case OP_SELF: case OP_SEND:
            jit_slot_clear(&constants, a);
            break;
        case OP_SET:
            if (!((w >> 16) & 255u)) jit_slot_clear(&constants, w >> 24);
            break;
        case OP_BRANCH_TRUE: case OP_BRANCH_FALSE: case OP_JUMP:
        case OP_LOOP_ENTER: case OP_LOOP_LEAVE: case OP_FINISH: case OP_RETURN:
            break;
        default: return;
        }
    }
    for (unsigned i = 0; i < code->handler_count; ++i) {
        const rb_handler *h = &code->handlers[i];
        if (h->kind != RB_H_LOOP) return;
        if (h->value_slot < RB_JIT_MAX_SLOTS) jit_slot_clear(&constants, h->value_slot);
    }
    body->proven = constants;
}

static void flow_edge(rb_jit_region *body, rb_jit_slots *incoming, unsigned target,
                      rb_jit_slots defined) {
    if (body->reached[target]) {
        for (unsigned i = 0; i < RB_JIT_MAX_SLOTS / 64; ++i)
            incoming[target].words[i] &= defined.words[i];
    } else {
        incoming[target] = defined;
        body->reached[target] = 1;
    }
}

/* Guard field offsets by the full shape, including its lifetime. Both the
 * dispatch cache and the weak method key are checked before entering a loop.
 * The receiver itself can still vary on every iteration. */
static const rb_shape *object_shape(rb_value v) {
    if (!rb_type(v, RB_T_OBJECT)) return NULL;
    const rb_table *t = rb_header_of(v)->ivars;
    return t && (t->h.flags & RB_TABLE_SHAPED) ? t->shape : NULL;
}

static int object_field(const rb_shape *shape, rb_value name) {
    while (shape && shape->name != name) shape = shape->parent;
    return shape ? (int)shape->slot : -1;
}

/* Match vm_push_super's selector and lookup origin, including aliases and
 * prepends. This is read-only and never fills or evicts an interpreter IC. */
static inline const rb_code *rb_jit_super_code(const rb_method *method, rb_ancestor *origin) {
    if (!method || !origin) return NULL;
    origin = rb_ancestor_next(origin);
    rb_method *entry = rb_lookup_chain(&origin, method->selector);
    rb_method *body = rb_method_body(entry, &origin);
    return body ? body->code : NULL;
}

/* A straight-line Ruby reader can compute a short expression over existing
 * fields, a positional argument and immediate constants. Require every
 * arithmetic result to feed the next operation so that no exception is
 * optimized away. All guards and overflow exits precede the result store. */
static int inline_reader(rb_state *s, const rb_code *code, const rb_shape *shape,
                         unsigned argc, rb_jit_inline_method *m, const rb_method *method,
                         rb_ancestor *origin, const rb_code **parent) {
    rb_jit_term regs[16] = {0};
    unsigned n = code->register_count;
    if (!code->init_regs || n > 16 || code->handler_count || code->seed_self ||
        (code->flags & (C_WORD_MASK | C_ARGMAP)) != C_COMPACT ||
        !(code->h.flags & RB_CODE_SEALED) || !(code->h.flags & RB_CODE_SIMPLE_PARAMETERS) ||
        code->simple_arity != argc)
        return 0;
    unsigned steps = (code->word_count - code->seed_pc) >> 2;
    if (!steps || steps > RB_JIT_READER_INSNS) return 0;
    m->steps += (uint8_t)steps;
    if (argc) regs[0].kind = RB_JIT_TERM_ARG;
    for (unsigned i = argc; i < n; ++i) {
        rb_value v = code->init_regs[i];
        if (rb_is_fixnum(v) && (rb_value)(int64_t)(int32_t)v == v)
            regs[i] = (rb_jit_term){RB_JIT_TERM_CONST, 0, 0, (int32_t)v};
    }
    for (unsigned i = 0; i < steps; ++i) {
        uint32_t w = code->words[(code->seed_pc >> 2) + i];
        unsigned op = w & 255u, a = (w >> 8) & 255u, b = (w >> 16) & 255u, c = w >> 24;
        if (a >= n) return 0;
        switch (op) {
        case OP_GET:
            if (b || c >= n) return 0;
            regs[a] = regs[c];
            break;
        case OP_MOVE:
            if (b >= n) return 0;
            regs[a] = regs[b];
            break;
        case OP_IVAR_GET: {
            if (c || b >= code->constant_count) return 0;
            int field = object_field(shape, code->constants[b]);
            if (field < 0) return 0;
            regs[a] = (rb_jit_term){RB_JIT_TERM_FIELD, (uint8_t)field, 0, 0};
            break;
        }
        case OP_SUPER: {
            /* One parent, no implicit argument forwarding or block. The
             * parent produces the first term(s) of the same expression. */
            if (!method || m->n || c || b >= code->metadata_bytes / sizeof(rb_site)) return 0;
            const rb_site *sp = &((const rb_site *)code->metadata)[b];
            if (sp->flags != RB_META_SUPER || sp->argc > 1 ||
                (sp->argc && (sp->args >= n || regs[sp->args].kind != RB_JIT_TERM_ARG))) return 0;
            *parent = rb_jit_super_code(method, origin);
            if (!*parent || !inline_reader(s, *parent, shape, sp->argc, m, NULL, NULL, NULL))
                return 0;
            regs[a] = (rb_jit_term){RB_JIT_TERM_RESULT, m->n, 0, 0};
            break;
        }
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
            if (code->quick_epoch != s->lookup_epoch || b >= n || c >= n ||
                !regs[b].kind || !regs[c].kind || regs[c].kind == RB_JIT_TERM_RESULT) return 0;
            if (!m->n) m->terms[m->n++] = regs[b];
            else if (regs[b].kind != RB_JIT_TERM_RESULT || regs[b].slot != m->n) return 0;
            if (m->n == RB_JIT_MAX_TERMS) return 0;
            m->terms[m->n] = regs[c];
            m->terms[m->n++].op = (uint8_t)op;
            regs[a] = (rb_jit_term){RB_JIT_TERM_RESULT, (uint8_t)m->n, 0, 0};
            break;
        case OP_FINISH:
            if (i + 1 != steps) return 0;
            if (m->n) return regs[a].kind == RB_JIT_TERM_RESULT && regs[a].slot == m->n;
            if (regs[a].kind != RB_JIT_TERM_FIELD) return 0;
            m->terms[m->n++] = regs[a];
            return 1;
        default: return 0;
        }
    }
    return 0;
}

static int add_reader(rb_state *s, rb_jit_region *body, const rb_shape *shape,
                      const rb_method *method, rb_ancestor *origin, unsigned argc,
                      unsigned ordinal, unsigned relative, unsigned cache_slot) {
    rb_jit_objects *o = &body->objects;
    rb_jit_inline_method m = {0};
    const rb_code *parent = NULL;
    if (!method || !method->code ||
        !inline_reader(s, method->code, shape, argc, &m, method, origin, &parent)) return 0;
    rb_jit_dispatch d = {0};
    if (!jit_key(s, method->code, &d.key)) return 0;
    if (parent) {
        uint8_t key;
        if (!jit_key(s, parent, &key)) return 0;
        d.super_key = (uint16_t)(key + 1);
    }
    d.ordinal = (uint8_t)ordinal;
    d.relative = (uint8_t)relative;
    d.shape = (uint8_t)(1 + (shape - s->shapes));
    d.cache_slot = (uint16_t)cache_slot;
    m.group = o->groups;
    body->methods[o->count] = m;
    o->sends[o->count++] = d;
    o->shapes |= UINT64_C(1) << (d.shape - 1);
    return 1;
}

static int analyze_object(rb_state *s, const rb_frame *r, const rb_value *regs,
                          rb_jit_region *body, unsigned word, rb_jit_op *ins,
                          unsigned *left, unsigned *right,
                          int *reads, int *writes, int *opaque) {
    rb_jit_objects *o = &body->objects;
    const rb_code *code = r->code;
    unsigned op = word & 255u, a = (word >> 8) & 255u, b = (word >> 16) & 255u, c = word >> 24;
    if (a >= code->register_count) return 0;
    *reads = 0;
    if (op == OP_GET) {
        if (b != 1 || (o->capture && o->slot != c)) return 0;
        o->capture = 1;
        o->slot = (uint8_t)c;
        *opaque = !rb_is_fixnum(regs[a]);
        return 1;
    }
    if (op == OP_IVAR_GET || op == OP_IVAR_SET) {
        const rb_shape *shape = object_shape(r->self);
        if (!shape || c || b >= code->constant_count) return 0;
        int slot = object_field(shape, code->constants[b]);
        if (slot < 0) return 0;
        o->shape = (uint8_t)(1 + (shape - s->shapes));
        o->shapes |= UINT64_C(1) << (o->shape - 1);
        ins->literal = (unsigned)slot;
        if (op == OP_IVAR_SET) {
            o->write = 1;
            *writes = 0; *reads = 1; *left = a;
        }
        return 1;
    }
    if (b >= code->register_count) return 0;
    *right = b;
    if (op == RB_Q_ARR_AT || op == RB_Q_ARR_LEN) {
        o->array = 1;
        if (op == RB_Q_ARR_AT) {
            *reads = 1; *left = c;
            *opaque = !rb_is_fixnum(regs[a]);
        }
        return 1;
    }
    if (o->groups == RB_JIT_INLINE || o->count == RB_JIT_TARGETS ||
        c >= code->ic_count || code->ic_epoch != s->quick_epoch)
        return 0;
    const rb_site *sp = &((const rb_site *)code->metadata)[c];
    const rb_site_ic *ic = &code->ics[c];
    const rb_shape *shape = object_shape(regs[b]);
    if (!shape || !ic->klass || !ic->body || ic->target != ic->body->code ||
        sp->argc > 1 || (sp->flags & ~1u)) return 0;
    unsigned first = o->count, relative = (unsigned)(ins - body->ops);
    if (!add_reader(s, body, shape, ic->body, ic->origin, sp->argc, c, relative, 0)) return 0;
    /* Reuse the public secondary entries populated by vm_push_other_class.
     * Placement is a hint. Recheck each full key on every native entry. */
    uint32_t pc = code->handlers[r->handler].start_pc + relative * 4;
    for (unsigned j = 0; j < RB_CALL_CACHE_SIZE && j < UINT16_MAX && o->count < RB_JIT_TARGETS; ++j) {
        const rb_call_cache *v = &s->call_cache[j];
        if (v->epoch != s->lookup_epoch || v->call_flags != (RB_CACHE_SITE | sp->flags) ||
            v->code != code || v->pc != pc || v->klass == ic->klass || !v->klass ||
            v->cref != r->cref || v->selector != code->constants[sp->selector] ||
            !v->entry || v->entry->visibility) continue;
        (void)add_reader(s, body, shape, v->body, v->origin, sp->argc, c, relative, j + 1);
    }
    rb_jit_inline_method *m = &body->methods[first];
    m->variants = (uint8_t)(o->count - first);
    ++o->groups;
    ins->literal = first;
    *reads = (int)sp->argc;
    *left = sp->args;
    *opaque = m->n == 1 && !rb_is_fixnum(regs[a]);
    return 1;
}

/* Only compile already specialized sends. Their lookup epoch and lexical
 * context are checked at every entry. All arithmetic writes either produce
 * a Fixnum or leave before the write. Materialized boolean slots are disjoint
 * from arithmetic operands. The intersection at each forward join determines
 * which operands still need an entry tag guard. */
static int analyze_loop(rb_state *s, rb_jit_region *body, rb_jit_slots *incoming,
                        const rb_frame *r, const rb_value *regs, uint32_t pc,
                        const rb_jit_loop *loop, const rb_jit_paths *seen) {
    const rb_code *code = r->code;
    if (!(code->h.flags & RB_CODE_SEALED) || (code->flags & C_WORD_MASK) != C_COMPACT ||
        !code->orig_words || r->handler >= code->handler_count || r->handler > UINT16_MAX ||
        code->register_count > RB_JIT_MAX_SLOTS || r->nslot < code->register_count)
        return ANALYZE_UNSUPPORTED;
    const rb_handler *h = &code->handlers[r->handler];
    if (h->kind != RB_H_LOOP || h->start_pc != pc || h->entry_pc <= pc ||
        h->entry_pc >= code->word_count || ((pc | h->entry_pc) & 3u)) return ANALYZE_UNSUPPORTED;
    unsigned start = pc >> 2, end = h->entry_pc >> 2, n = end - start;
    if (n > RB_JIT_INSNS || n < 3 || (code->words[end] & 255u) != OP_LOOP_LEAVE)
        return ANALYZE_UNSUPPORTED;
    body->length = n;
    body->reached[0] = body->label[0] = 1;
    incoming[0] = (rb_jit_slots){0};
    for (unsigned i = 0; i < n; ++i) {
        unsigned w = code->words[start + i], op = w & 255u;
        unsigned a = (w >> 8) & 255u, b = (w >> 16) & 255u, c = w >> 24;
        unsigned target = 0, width = 1, dst = a, left = b, right = c;
        int reads = 2, writes = 1, opaque = 0;
        rb_jit_op *ins = &body->ops[i];
        if (!body->reached[i]) { ++body->skipped; continue; }
        rb_jit_slots defined = incoming[i];
        if (i == n - 1 && op != OP_JUMP && op != RB_I_AD + OP_JUMP) return ANALYZE_UNSUPPORTED;
        switch (op) {
        case OP_JUMP: case RB_I_AD + OP_JUMP:
            op = OP_JUMP;
            target = w >> 16;
            if (i == n - 1) {
                if (target != start) return ANALYZE_UNSUPPORTED;
            } else if (target <= start + i || target >= end) return ANALYZE_UNSUPPORTED;
            reads = writes = 0;
            break;
        case RB_Q_FIX_LT_BF: case RB_Q_FIX_GT_BF:
            /* The VM already proved that the skipped boolean is dead. Reject
             * any second incoming edge to that fused branch instruction. */
            if (i + 2 >= n || body->reached[i + 1] || c <= start + i + 1 || c > end ||
                (code->words[start + i + 1] & 255u) != OP_BRANCH_FALSE ||
                (code->words[start + i + 1] >> 16) != c) return ANALYZE_UNSUPPORTED;
            left = a; right = b; target = c; width = 2; writes = 0;
            ins->condition = op == RB_Q_FIX_LT_BF ? RB_JCC_GE : RB_JCC_LE;
            break;
        case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
        case RB_Q_FIX_GT: case RB_Q_FIX_GE: {
            /* Some regions (e.g. an enclosing ensure) prevent the VM from
             * proving the comparison result dead. Write its real Ruby value
             * and leave the flags intact for the immediately following branch. */
            if (i + 2 >= n || body->reached[i + 1] || a >= code->register_count ||
                jit_slot_has(&body->inputs, a) || jit_slot_has(&body->written, a))
                return ANALYZE_UNSUPPORTED;
            unsigned next = code->words[start + i + 1], jump_op = next & 255u;
            target = next >> 16;
            if (jump_op >= RB_I_AD) jump_op -= RB_I_AD;
            if ((jump_op != OP_BRANCH_TRUE && jump_op != OP_BRANCH_FALSE) ||
                ((next >> 8) & 255u) != a || target <= start + i + 1 || target > end)
                return ANALYZE_UNSUPPORTED;
            jit_slot_mark(&body->booleans, a);
            unsigned pred = op == RB_Q_FIX_EQ ? RB_JCC_EQ : op == RB_Q_FIX_LT ? RB_JCC_LT :
                            op == RB_Q_FIX_LE ? RB_JCC_LE : op == RB_Q_FIX_GT ? RB_JCC_GT : RB_JCC_GE;
            ins->predicate = (uint8_t)pred;
            ins->condition = (uint8_t)(pred ^ (jump_op == OP_BRANCH_FALSE));
            op = RB_Q_FIX_LT_BF; /* All comparisons emit the same signed cmp. */
            width = 2; writes = 0;
            break;
        }
        case OP_GET:
            if (!b) {
                if (c >= code->register_count) return ANALYZE_UNSUPPORTED;
                opaque = s->jit_mode == RB_JIT_DIRECT && !rb_is_fixnum(regs[c]);
                left = c; op = OP_MOVE; reads = !opaque;
                break;
            }
            /* fall through */
        case OP_IVAR_GET: case OP_IVAR_SET: case RB_Q_ARR_AT: case RB_Q_ARR_LEN: case RB_Q_SEND_RUBY:
            if (s->jit_mode != RB_JIT_DIRECT ||
                !analyze_object(s, r, regs, body, w, ins, &left, &right, &reads, &writes, &opaque))
                return ANALYZE_UNSUPPORTED;
            break;
        case OP_SET:
            if (b) return ANALYZE_UNSUPPORTED;
            left = a;
            dst = c;
            op = OP_MOVE;
            reads = 1;
            break;
        case OP_MOVE:
            reads = 1;
            break;
        case OP_CONST: case RB_I_AD + OP_CONST:
            if ((w >> 16) >= code->constant_count) return ANALYZE_UNSUPPORTED;
            ins->literal = code->constants[w >> 16];
            if (!rb_is_fixnum(ins->literal)) return ANALYZE_UNSUPPORTED;
            op = OP_CONST; reads = 0;
            break;
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL: case RB_Q_FIX_MOD:
            break;
        case RB_Q_FIX_MOD_K: case RB_Q_FIX_MOD_POW2: {
            unsigned original = code->orig_words[start + i], ordinal = original >> 24;
            if ((original & 255u) != OP_SEND || ordinal >= code->metadata_bytes / sizeof(rb_site))
                return ANALYZE_UNSUPPORTED;
            right = ((const rb_site *)code->metadata)[ordinal].args;
            op = RB_Q_FIX_MOD_K;
            break;
        }
        case OP_SEND:
            return ANALYZE_RETRY; /* A cold arm can gain a specialization later. */
        default:
            return ANALYZE_UNSUPPORTED;
        }
        if ((reads && (left >= code->register_count || jit_slot_has(&body->booleans, left))) ||
            (reads == 2 && (right >= code->register_count || jit_slot_has(&body->booleans, right))) ||
            (writes && (dst >= code->register_count || jit_slot_has(&body->booleans, dst))))
            return ANALYZE_UNSUPPORTED;
        /* Values such as a receiver or an array are never implicitly
         * integers. Only guarded receiver positions may consume them. */
        if (reads) jit_slot_mark(&body->numeric, left);
        if (reads == 2) jit_slot_mark(&body->numeric, right);
        if (writes) jit_slot_mark(opaque ? &body->opaque : &body->numeric, dst);
        if (reads && !jit_slot_has(&defined, left)) jit_slot_mark(&body->inputs, left);
        if (reads == 2 && !jit_slot_has(&defined, right)) jit_slot_mark(&body->inputs, right);
        if (op == RB_Q_FIX_MUL && jit_slot_has(&defined, left)) jit_slot_mark(&body->bounded_mul, i);
        if (writes) {
            jit_slot_mark(&defined, dst);
            jit_slot_mark(&body->written, dst);
        }
        ins->op = (uint8_t)op; ins->dst = (uint8_t)dst;
        ins->left = (uint8_t)left; ins->right = (uint8_t)right;
        /* A completed backedge already proves the main loop condition. The
         * LOOP_LEAVE itself stays in the interpreter. Internal comparisons
         * only propagate definitions to successors seen during warmup. */
        unsigned paths = RB_JIT_PATH_BOTH;
        if (ins->condition && target != end && target != start + i + width) {
            paths = observed(seen, i) | (observed(seen, i + 1) << 1);
            if (!paths) return ANALYZE_RETRY;
        }
        ins->paths = (uint8_t)paths;
        if (target) {
            ins->target = (uint8_t)(target - start);
            if (paths & RB_JIT_PATH_TAKEN) {
                body->label[ins->target] = 1;
                if (ins->target) flow_edge(body, incoming, ins->target, defined);
            }
        }
        if (op != OP_JUMP && (paths & RB_JIT_PATH_FALL)) flow_edge(body, incoming, i + width, defined);
        i += width - 1;
    }
    if (!body->reached[n] || !body->reached[n - 1]) return ANALYZE_UNSUPPORTED;
    for (unsigned i = 0; i < RB_JIT_MAX_SLOTS / 64; ++i)
        if (body->opaque.words[i] & body->numeric.words[i]) return ANALYZE_UNSUPPORTED;
    for (unsigned k = 0; k < code->register_count; ++k) {
        if (!jit_slot_has(&body->inputs, k)) continue;
        if (!rb_is_fixnum(regs[k])) return ANALYZE_RETRY;
        if (k >= code->local_count && !jit_slot_has(&body->written, k) &&
            (int64_t)regs[k] >= INT32_MIN && (int64_t)regs[k] <= INT32_MAX) {
            jit_slot_mark(&body->fixed, k);
            body->value[k] = (int32_t)regs[k];
        }
    }
    rb_jit_slots other_writes = {0};
    for (unsigned i = 0; i < n; ++i) {
        rb_jit_op *ins = &body->ops[i];
        if (!body->reached[i] || ins->condition || ins->op == OP_JUMP) continue;
        /* A multiply must have a definition on every incoming path. Keep
         * the proof only if every possible earlier writer is a remainder
         * with a positive immediate divisor smaller than 2^30. */
        if (ins->op == RB_Q_FIX_MUL && jit_slot_has(&other_writes, ins->left))
            jit_slot_clear(&body->bounded_mul, i);
        if (ins->op != RB_Q_FIX_MOD_K && ins->op != RB_Q_FIX_MOD) {
            jit_slot_mark(&other_writes, ins->dst);
            continue;
        }
        unsigned k = ins->right;
        /* An invariant argument is worth specializing once. If a later
         * invocation changes it, the second version accepts any Fixnum. */
        if (!loop->versions && !jit_slot_has(&body->fixed, k) && !jit_slot_has(&body->written, k) &&
            regs[k] >= 5 && regs[k] <= INT32_MAX) {
            jit_slot_mark(&body->specialized, k);
            jit_slot_mark(&body->fixed, k);
            body->value[k] = (int32_t)regs[k];
        }
        ins->op = jit_slot_has(&body->fixed, k) && body->value[k] >= 5 ? RB_Q_FIX_MOD_K : RB_Q_FIX_MOD;
        if (ins->op == RB_Q_FIX_MOD) jit_slot_mark(&other_writes, ins->dst);
        if (ins->op == RB_Q_FIX_MOD && !body->divisor && !jit_slot_has(&body->written, k) &&
            regs[k] >= 5 && (regs[k] >> 1) <= UINT32_MAX)
            body->divisor = k + 1;
    }
    if (body->objects.shapes || body->objects.capture || body->objects.array) body->divisor = 0;
    if (RB_JIT_MERGE_GUARDS) prologue_constants(body, code);
    return ANALYZE_READY;
}

static RB_NOINLINE void jit_compile_loop(rb_state *s, const rb_frame *r, rb_jit_site *site,
                                         rb_jit_loop *loop) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    uint64_t begin = cpu_ns();
    rb_jit_region body;
    union {
        rb_jit_slots incoming[RB_JIT_INSNS + 1];
        uint8_t code[RB_JIT_PAGE];
    } scratch;
    rb_jit_emit_stats stats = {0};
    memset(&body, 0, sizeof(body));
    ++cache->attempts;
    loop->retry = UINT32_MAX;
    rb_jit_paths paths = cache->recorded == site ? cache->paths : (rb_jit_paths){0};
    int status = analyze_loop(s, &body, scratch.incoming, r, s->current->values + r->base,
                              site->pc, loop, &paths);
    if (status == ANALYZE_READY &&
        rb_jit_arch_emit_loop(&body, s->jit_mode, scratch.code, &stats) &&
        stats.size <= RB_JIT_PATH_OFFSET) {
        paths.objects = body.objects;
        loop->weight = (uint8_t)(body.length - body.skipped);
        if (!make_room(s, loop, site->hits) ||
            !publish(s, loop, scratch.code, stats.size, r->handler, &paths, sizeof(paths))) {
            ++cache->denied;
        } else {
            if (loop->versions) ++cache->recompiled;
            ++loop->versions;
            loop->misses = 0;
            cache->skipped += body.skipped;
            cache->shapes |= paths.objects.shapes;
            cache->guard_tests += stats.guard_tests;
            cache->combined += stats.combined;
            cache->forwarded += stats.forwarded;
        }
    } else if (loop->page) {
        /* The cold arm needs the interpreter. Retain the original path and
         * spend the second version budget so it cannot trigger another build. */
        loop->versions = RB_JIT_VERSIONS;
        loop->retry = 0;
    } else if (status == ANALYZE_RETRY && site->hits <= UINT32_MAX / 2) {
        loop->retry = site->hits * 2;
    }
    uint64_t finish = cpu_ns();
    if (finish >= begin && begin) {
        uint64_t ns = finish - begin;
        cache->compile_ns += ns;
        loop->cost_us = ns / 1000 >= UINT8_MAX ? UINT8_MAX : (uint8_t)(ns / 1000 + 1);
    }
}

/* ============================================================================
 * 3. Shared call-graph, iterator and yield-schedule analysis
 * ============================================================================ */

static rb_value *cell_slot(const rb_env *e, unsigned depth, unsigned slot) {
    while (depth-- && e) e = e->outer;
    if (!e || slot >= e->nlocal || !e->cells || !e->cells[slot]) return NULL;
    rb_upvalue *u = e->cells[slot];
    return u->state == RB_UV_CLOSED ? &u->closed : &u->owner->values[u->slot];
}

/* The literal block would be a child of r. Walk deeper owners for
 * read-only inputs such as a lambda. All addresses expire on VM reentry. */
static rb_value *local_slot(const rb_state *s, const rb_frame *r, const call_local *local) {
    const rb_fiber *f = s->current;
    unsigned depth = local->depth - 1u, slot = local->slot;
    while (depth && (r->flags & RB_F_LIVE_OUTER)) {
        r = &f->frames[r->outer_frame];
        --depth;
    }
    if (!depth) {
        if (!r->code || slot >= r->code->local_count || !rb_direct_local(r)) return NULL;
        return f->values + r->base + slot;
    }
    if (r->flags & RB_F_LAZY_ENV) --depth;
    return cell_slot(r->env, depth, slot);
}

static int jit_local(const rb_state *s, const rb_frame *r, const call_local *local, rb_value *out) {
    rb_value *value = local_slot(s, r, local);
    if (!value || rb_is_sblock(*value) || *value == RB_UNDEF) return 0;
    *out = *value;
    return 1;
}

/* Worklist order also assigns labels for internal relative calls. A recursive
 * method occupies a single node, regardless of its runtime recursion tree. */
static int call_node_for(rb_jit_call_ir *g, const rb_code *code, unsigned argc) {
    unsigned required = RB_CODE_SEALED | RB_CODE_SIMPLE_PARAMETERS;
    if (!code || (code->h.flags & required) != required || !code->init_regs ||
        (code->flags & C_WORD_MASK) != C_COMPACT || code->handler_count ||
        code->register_count > CALL_REGS || argc > 4 || argc != code->simple_arity) return -1;
    for (unsigned i = 0; i < g->plan.bodies; ++i)
        if (g->nodes[i].code == code) return (int)i;
    unsigned n = (code->word_count - code->seed_pc) >> 2;
    if (!n || n > RB_JIT_INSNS - g->count || g->plan.bodies == CALL_BODIES) return -1;
    unsigned index = g->plan.bodies++;
    g->nodes[index] = (rb_jit_call_node){code, 0, 0, g->count, g->count + n};
    g->count += n;
    return (int)index;
}

static int capture_local(call_plan *p, unsigned depth, unsigned slot, int write, int yielded) {
    for (unsigned i = 0; i < p->locals; ++i) {
        call_local *local = &p->local[i];
        if (local->depth == depth && local->slot == slot && local->yielded == yielded) {
            if (write) local->write = 1;
            return (int)i;
        }
    }
    if (p->locals == CALL_LOCALS) return -1;
    p->local[p->locals] = (call_local){(uint8_t)depth, (uint8_t)slot, (uint8_t)write,
                                       (uint8_t)yielded};
    return p->locals++;
}

static int call_lambda(rb_state *s, rb_jit_call_ir *g, unsigned argc) {
    call_plan *p = &g->plan;
    if (p->lambda) return p->lambda - 1;
    for (unsigned i = 0; i < p->locals; ++i) {
        rb_value v;
        if (!jit_local(s, g->caller, &p->local[i], &v) || !rb_type(v, RB_T_PROC)) continue;
        const rb_proc *proc = (const rb_proc *)rb_header_of(v);
        if (!(proc->flags & RB_PROC_LAMBDA) || !proc->code || !(proc->code->flags & C_PROC) ||
            (proc->code->flags & (C_ARGMAP | C_BLOCK))) continue;
        int node = call_node_for(g, proc->code, argc);
        if (node < 0) return -1;
        p->lambda = (uint8_t)(node + 1);
        p->callback = (uint8_t)(i + 1);
        return node;
    }
    return -1;
}

/* Validate a nested send at its real metadata offset. Only a sealed borrow
 * sequence can forward the root's block, and only back to the same method.
 * A Proc receiver is compared with the guarded capture at the actual send. */
static int call_target(rb_state *s, rb_jit_call_ir *g, unsigned node, uint32_t word,
                       unsigned forward, rb_jit_op *ins, rb_jit_call_insn *info) {
    const rb_code *code = g->nodes[node].code;
    call_plan *p = &g->plan;
    unsigned op = word & 255u, recv = (word >> 16) & 255u;
    unsigned ordinal = op == OP_YIELD ? recv : word >> 24;
    if (ordinal >= code->metadata_bytes / sizeof(rb_site)) return 0;
    const rb_site *sp = &((const rb_site *)code->metadata)[ordinal];
    unsigned argc = sp->argc - (forward != 0);
    if (argc > 4 || sp->args > code->register_count ||
        sp->argc > code->register_count - sp->args) return 0;
    int child;
    if (op == OP_YIELD) {
        if (node || !p->block || sp->flags != RB_META_YIELD) return 0;
        if (p->iterator) {
            const rb_proc *proc = g->yielded;
            if (!proc || !proc->code || proc->cref != proc->code->cref ||
                !(proc->code->flags & C_PROC) || (proc->code->flags & C_ARGMAP)) return 0;
            child = call_node_for(g, proc->code, argc);
            if (child <= 0) return 0;
            p->yielded = (uint8_t)(child + 1);
        } else child = p->block - 1;
    } else if (op == RB_Q_SEND_PROC) {
        if (sp->flags || forward) return 0;
        child = call_lambda(s, g, argc);
        info->receiver = (uint8_t)recv;
    } else {
        if (op != RB_Q_SEND_RUBY || recv + 1 != code->seed_self ||
            (sp->flags & ~1u) != (forward ? 2u : 0u) ||
            (forward && (node || sp->args + argc + 1 != forward)) ||
            code->ic_epoch != s->quick_epoch || ordinal >= code->ic_count ||
            p->edges == CALL_EDGES) return 0;
        const rb_site_ic *ic = &code->ics[ordinal];
        if (ic->klass != g->klass || !ic->target ||
            (forward && ic->target != code) ||
            (!forward && ((ic->target->flags & C_ARGMAP) ||
                          (p->block && ic->target == g->nodes[0].code)))) return 0;
        child = call_node_for(g, ic->target, argc);
        if (child < 0) return 0;
        p->edge[p->edges++] = (call_edge){(uint8_t)node, (uint8_t)ordinal, (uint8_t)child};
    }
    if (child < 0 || argc != g->nodes[child].code->simple_arity) return 0;
    info->child = (uint8_t)child;
    ins->op = (uint8_t)op;
    ins->dst = (uint8_t)(word >> 8);
    ins->left = (uint8_t)sp->args;
    ins->right = (uint8_t)argc;
    return 1;
}

static int call_field(rb_state *s, rb_jit_call_ir *g, rb_value name, rb_jit_op *ins) {
    const rb_table *t = rb_is_heap(g->receiver) ? rb_header_of(g->receiver)->ivars : NULL;
    if (!t || !(t->h.flags & RB_TABLE_SHAPED) || !t->shape) return 0;
    const rb_shape *field = t->shape;
    while (field && field->name != name) field = field->parent;
    if (!field) return 0;
    g->plan.shape = (uint8_t)(1 + (t->shape - s->shapes));
    ins->left = (uint8_t)field->slot;
    return 1;
}

/* Every branch goes forward. A scratch result may remain solely in the
 * accumulator if the next instruction consumes its last use through load_reg.
 * Calls and the enclosing block's OP_PROC always read materialized windows.
 * Ordinary loops cannot use this pass because their exits expose slots. */
static void dead_stores(rb_jit_call_ir *g, const rb_jit_call_node *fn) {
    rb_jit_region *body = &g->body;
    uint32_t live = 0, forwarded = 0;
    for (unsigned k = fn->end; k-- > fn->start;) {
        rb_jit_call_insn *info = &g->info[k];
        if (!info->width) continue;
        const rb_jit_op *ins = &body->ops[k];
        unsigned op = ins->op;
        if (op == OP_FINISH) live = 0;
        if (ins->condition) live |= g->info[ins->target].used;
        if (info->changed && !ins->condition && !((live & ~forwarded) & jit_slot_bit(ins->dst)))
            jit_slot_mark(&body->omit_store, k);
        live &= ~info->changed;
        forwarded = 0;
        if (RB_JIT_REUSE_REGS && !body->label[k] && op != OP_PROC && op != OP_YIELD &&
            op != RB_Q_SEND_RUBY && op != RB_Q_SEND_PROC)
            forwarded = info->used & ~live;
        live |= info->used;
        info->used = live;
    }
}

static int call_analyze(rb_state *s, rb_jit_call_ir *g, unsigned node) {
    rb_jit_call_node *fn = &g->nodes[node];
    const rb_code *code = fn->code;
    const uint32_t *words = code->words + (code->seed_pc >> 2);
    unsigned n = fn->end - fn->start, slots = code->register_count;
    unsigned arity = code->simple_arity;
    uint32_t args = jit_slot_bit(arity) - 1u, assigned = args;
    uint32_t materialized = 0;
    int wrapper = node + 1 == g->plan.wrapper, nested = 0;
    int yielded = node + 1 == g->plan.yielded;
    uint32_t reserved = code->seed_self ? jit_slot_bit(code->seed_self - 1) : 0;
    if (code->flags & C_ARGMAP) reserved |= jit_slot_bit(arity);
    rb_jit_region *body = &g->body;
    if ((words[n - 1] & 255u) != OP_FINISH) return 0;
    for (unsigned i = 0; i < n;) {
        unsigned k = fn->start + i;
        rb_jit_op *ins = &body->ops[k];
        rb_jit_call_insn *info = &g->info[k];
        uint32_t w = words[i];
        unsigned op = w & 255u, a = (w >> 8) & 255u, b = (w >> 16) & 255u, c = w >> 24;
        unsigned left = b, right = c, dst = a, reads = 0, writes = 1;
        uint32_t used = 0, changed = 0;
        info->steps = info->width = 1;
        if (body->label[k]) assigned = args;
        if (op >= RB_Q_FIX_ADD && code->quick_epoch != s->lookup_epoch) return 0;
        if (g->plan.iterator && (op == RB_Q_SEND_PROC || op == OP_ARG_CONVERT ||
            (yielded && op == RB_Q_SEND_RUBY))) return 0;
        if (wrapper && (op == OP_YIELD || op == RB_Q_SEND_PROC || op == RB_Q_SEND_RUBY ||
                        op == OP_ARG_CONVERT || (op == OP_FINISH && i + 1 != n))) return 0;
        switch (op) {
        case OP_GET: case OP_SET:
            if (!b) {
                left = op == OP_GET ? c : a;
                dst = op == OP_GET ? a : c;
                op = OP_MOVE;
                reads = 1;
            } else {
                if ((!wrapper && !yielded && node + 1 != g->plan.block) ||
                    (op == OP_SET && b != 1) || (wrapper && b == 255)) return 0;
                int id = capture_local(&g->plan, b + wrapper, c, op == OP_SET, yielded);
                if (id < 0) return 0;
                if (op == OP_SET) {
                    left = a; right = (unsigned)id;
                    reads = 1; writes = 0;
                } else left = (unsigned)id;
            }
            break;
        case OP_MOVE: reads = 1; break;
        case OP_CONST: case RB_I_AD + OP_CONST:
            if ((w >> 16) >= code->constant_count) return 0;
            ins->literal = code->constants[w >> 16];
            if (rb_is_heap(ins->literal) || rb_is_symbol(ins->literal) ||
                rb_is_sblock(ins->literal) || ins->literal == RB_UNDEF) return 0;
            op = OP_CONST;
            break;
        case OP_IVAR_GET: case RB_I_AD + OP_IVAR_GET:
            if (node || (op == OP_IVAR_GET && c) || (w >> 16) >= code->constant_count ||
                !call_field(s, g, code->constants[w >> 16], ins)) return 0;
            left = ins->left; op = OP_IVAR_GET;
            break;
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL: case RB_Q_FIX_MOD:
            reads = 2;
            break;
        case RB_Q_FIX_MOD_K:
            if (c >= code->metadata_bytes / sizeof(rb_site)) return 0;
            right = ((const rb_site *)code->metadata)[c].args;
            reads = 2;
            break;
        case RB_Q_FIX_DIV_POW2: case RB_Q_FIX_MOD_POW2:
            reads = 1;
            break;
        case RB_Q_FIX_EQ: case RB_Q_FIX_GT: case RB_Q_FIX_LT: case RB_Q_FIX_GE: case RB_Q_FIX_LE:
        case RB_Q_FIX_GT_BF: case RB_Q_FIX_LT_BF: {
            if (wrapper || i + 1 >= n) return 0;
            uint32_t next = words[i + 1];
            unsigned target = (next >> 16) - (code->seed_pc >> 2), branch = next & 255u;
            if (op == RB_Q_FIX_GT_BF || op == RB_Q_FIX_LT_BF) {
                if (branch != OP_BRANCH_FALSE || (next >> 16) != c) return 0;
                left = a; right = b;
                writes = 0;
                ins->condition = op == RB_Q_FIX_GT_BF ? RB_JCC_LE : RB_JCC_GE;
            } else {
                if (((next >> 8) & 255u) != a) return 0;
                ins->predicate = op == RB_Q_FIX_EQ ? RB_JCC_EQ : op == RB_Q_FIX_LT ? RB_JCC_LT :
                                 op == RB_Q_FIX_LE ? RB_JCC_LE : op == RB_Q_FIX_GT ? RB_JCC_GT : RB_JCC_GE;
                op = RB_Q_FIX_LT_BF;
                if (g->plan.iterator && branch == OP_FINISH) {
                    reads = 2;
                    break;
                }
                if (branch >= RB_I_AD) branch -= RB_I_AD;
                if (branch != OP_BRANCH_TRUE && branch != OP_BRANCH_FALSE) return 0;
                ins->condition = (uint8_t)(ins->predicate ^ (branch == OP_BRANCH_FALSE));
            }
            if (target < i + 2 || target >= n) return 0;
            reads = 2;
            info->steps = info->width = 2;
            ins->target = (uint8_t)(fn->start + target);
            body->label[ins->target] = 1;
            break;
        }
        case OP_PROC: {
            if (!wrapper || c || i + 1 >= n || (code->seed_pc >> 2) + i + 1 != g->send_pc ||
                b >= code->constant_count || code->constants[b] !=
                (rb_value)(uintptr_t)g->nodes[g->plan.block - 1].code) return 0;
            unsigned send = words[i + 1];
            const rb_site *sp = &((const rb_site *)code->metadata)[send >> 24];
            if ((send & 255u) != RB_Q_SEND_RUBY || ((send >> 16) & 255u) + 1 != code->seed_self ||
                a != sp->args + g->plan.argc || a >= slots || a < code->local_count) return 0;
            left = sp->args;
            right = g->plan.argc;
            dst = (send >> 8) & 255u;
            for (unsigned j = 0; j < right; ++j) used |= jit_slot_bit(left + j);
            for (unsigned j = 0; j < g->plan.locals; ++j) {
                const call_local *v = &g->plan.local[j];
                if (v->depth != 1) continue;
                if (v->slot >= code->local_count) return 0;
                used |= jit_slot_bit(v->slot);
                if (v->write) changed |= jit_slot_bit(v->slot);
            }
            changed |= jit_slot_bit(a);
            info->steps = info->width = 2;
            nested = 1;
            break;
        }
        case OP_YIELD: case RB_Q_SEND_RUBY: case RB_Q_SEND_PROC: case OP_ARG_CONVERT: {
            unsigned forward = 0;
            if (op == OP_ARG_CONVERT) {
                if (!g->plan.block || node || !(code->flags & C_ARGMAP) || b != arity ||
                    c != 1 || a < code->local_count || a >= slots || i + 2 >= n ||
                    words[i + 1] != w + (OP_ARG_CHECK - OP_ARG_CONVERT) ||
                    (words[i + 2] & 255u) != RB_Q_SEND_RUBY ||
                    code->quick_epoch != s->lookup_epoch) return 0;
                info->width = 3;
                info->steps = 2; /* ARG_CONVERT skips the matching ARG_CHECK. */
                forward = a + 1;
                changed = jit_slot_bit(a);
                w = words[i + 2];
            }
            if (!call_target(s, g, node, w, forward, ins, info)) return 0;
            op = ins->op; left = ins->left; right = ins->right; dst = ins->dst;
            if (op == RB_Q_SEND_PROC) {
                if (info->receiver >= slots) return 0;
                used = jit_slot_bit(info->receiver);
            }
            for (unsigned j = 0; j < right; ++j) used |= jit_slot_bit(left + j);
            break;
        }
        case OP_BRANCH_TRUE: case OP_BRANCH_FALSE: {
            unsigned target = (w >> 16) - (code->seed_pc >> 2);
            if (!g->plan.iterator || node || target <= i || target >= n) return 0;
            ins->condition = op == OP_BRANCH_FALSE ? RB_JCC_EQ : RB_JCC_NE;
            ins->target = (uint8_t)(fn->start + target);
            body->label[ins->target] = 1;
            left = a; reads = 1; writes = 0;
            break;
        }
        case OP_BREAK: case OP_RETURN:
            if (!g->plan.iterator) return 0;
            writes = 0;
            break;
        case OP_FINISH: left = a; reads = 1; writes = 0; break;
        default: return 0;
        }
        if ((reads && left >= slots) || (reads == 2 && right >= slots) ||
            (writes && dst >= slots)) return 0;
        if (reads) used |= jit_slot_bit(left);
        if (reads == 2) used |= jit_slot_bit(right);
        if (writes) changed |= jit_slot_bit(dst);
        if ((used | changed) & reserved) return 0;
        info->used = used;
        info->changed = changed;
        fn->initial |= used & ~assigned;
        /* Immutable right operands encoded as immediates need no frame
         * store unless another use actually loads them from the window. */
        if (reads == 2 && op != RB_Q_FIX_MOD && right != left) {
            rb_value v = code->init_regs[right];
            if (rb_is_fixnum(v) && (rb_value)(int64_t)(int32_t)v == v &&
                (op != RB_Q_FIX_MOD_K || (int32_t)v >= 3)) used &= ~jit_slot_bit(right);
        }
        materialized |= used;
        fn->written |= changed;
        assigned |= changed;
        ins->op = (uint8_t)op;
        ins->left = (uint8_t)left;
        ins->right = (uint8_t)right;
        ins->dst = (uint8_t)dst;
        for (unsigned j = 1; j < info->width; ++j)
            if (body->label[k + j]) return 0;
        i += info->width;
    }
    fn->written |= args | reserved;
    fn->initial &= fn->written | materialized;
    dead_stores(g, fn);
    return !wrapper || nested;
}

/* Include a straight-line enclosing block only when it was itself entered
 * through a borrowed YIELD. Keep a viable inner graph on any rejection. */
static void wrap_block(rb_state *s, rb_jit_call_ir *g) {
    const rb_frame *r = g->caller;
    if (!(r->flags & RB_F_LIVE_OUTER) || !(r->code->flags & C_BLOCK) ||
        (r->code->flags & C_ARGMAP) || r->argc != 1 || r->self != g->receiver ||
        r->previous >= s->current->frame_count ||
        (g->plan.callback && g->plan.local[g->plan.callback - 1].depth == 1) ||
        g->schedule.calls + g->schedule.expanded * g->schedule.count >= CALL_BUDGET ||
        g->schedule.depth + g->schedule.height >= CALL_DEPTH) return;
    const rb_frame *parent = &s->current->frames[r->previous];
    if (!parent->code || (parent->code->flags & C_WORD_MASK) != C_COMPACT ||
        !rb_is_sblock(parent->block) || parent->pc < 4 || (parent->pc & 3u) ||
        parent->pc > parent->code->word_count ||
        (parent->code->words[(parent->pc >> 2) - 1] & 255u) != OP_YIELD) return;
    call_plan saved = g->plan;
    unsigned count = g->count;
    int node = call_node_for(g, r->code, 1);
    if (node < 0 || node != saved.bodies) return;
    g->plan.wrapper = (uint8_t)(node + 1);
    if (!call_analyze(s, g, (unsigned)node)) {
        g->plan = saved;
        g->count = count;
        return;
    }
    ++g->plan.depth;
    g->plan.slots += (uint16_t)r->code->register_count;
    g->schedule.steps += g->count - count;
}

/* Partial evaluation of a pure, constant-argument iterator. The callback
 * stays opaque. A yield produces a distinct token which may be copied and
 * returned, but may never affect a calculation, branch or later argument.
 * Keep the ordinary native graph for all other cases. */
static int schedule_yields(rb_jit_call_ir *g, const rb_site *sp, const rb_value *args) {
    const rb_code *caller = g->caller->code, *code = g->nodes[0].code;
    const call_plan *p = &g->plan;
    if (!p->block || g->nodes[p->block - 1].code->simple_arity != 1 ||
        sp->args < caller->local_count || !p->argc) return 0;
    /* Methods with loop handlers have no pre-seeded frame. Inspect their
     * leading constants too. This is a selection hint, never a proof. */
    unsigned matches = 0;
    for (unsigned i = 0; i < 32 && i < caller->word_count / 4; ++i) {
        uint32_t w = caller->words[i];
        if ((w & 255u) != OP_CONST || (w >> 16) >= caller->constant_count) break;
        unsigned j = ((w >> 8) & 255u) - sp->args;
        if (j < p->argc && caller->constants[w >> 16] == args[j] && rb_is_fixnum(args[j]) &&
            (rb_value)(int64_t)(int32_t)args[j] == args[j]) matches |= jit_slot_bit(j);
    }
    if (matches != jit_slot_bit(p->argc) - 1) return 0;
    rb_jit_yield_schedule *q = &g->schedule;
    unsigned n = code->register_count, frame = 0, k = 0;
    rb_value *regs = q->regs;
    memcpy(regs, code->init_regs, n * sizeof(*regs));
    memcpy(regs, args, p->argc * sizeof(*regs));
    q->calls = q->depth = 1;
    for (;;) {
        const rb_jit_op *ins = &g->body.ops[k];
        const rb_jit_call_insn *info = &g->info[k];
        unsigned op = ins->op;
        q->steps += info->steps;
        /* Only the producer's register operands are stageable. */
        if (op == OP_IVAR_GET || op == RB_Q_SEND_PROC || (op != OP_CONST && ins->left >= n))
            return 0;
        rb_value left = op == OP_CONST ? RB_NIL : regs[ins->left], out;
        if (op == OP_FINISH) {
            if (!frame) return q->count > 1 && left == rb_sblock(0, q->count);
            regs -= n;
            k = q->pc[--frame];
            regs[g->body.ops[k].dst] = left;
            k += g->info[k].width;
            continue;
        }
        if (op == RB_Q_SEND_RUBY) {
            if (info->child || info->width != 3 || frame + 1 >= CALL_DEPTH ||
                (frame + 2) * n > STAGE_REGS || ++q->calls > CALL_BUDGET) return 0;
            rb_value *child = regs + n;
            memcpy(child, code->init_regs, n * sizeof(*regs));
            memcpy(child, regs + ins->left, p->argc * sizeof(*regs));
            regs[ins->left + p->argc] = RB_NIL;
            q->pc[frame++] = k;
            if (q->depth <= frame) q->depth = frame + 1;
            k = 0;
            regs = child;
            continue;
        }
        if (op == OP_YIELD) {
            if (q->count == MAX_YIELDS || !rb_is_fixnum(left)) return 0;
            q->values[q->count++] = left;
            out = rb_sblock(0, q->count);
        } else if (op == OP_CONST) out = ins->literal;
        else if (op == OP_MOVE) out = left;
        else if (op == RB_Q_FIX_DIV_POW2 || op == RB_Q_FIX_MOD_POW2) {
            if (!rb_is_fixnum(left) || (int64_t)left < 0 ||
                (op == RB_Q_FIX_DIV_POW2 && ins->right >= 64)) return 0;
            out = op == RB_Q_FIX_DIV_POW2 ? (left >> ins->right) | 1u : left & ins->right;
        } else {
            if (ins->right >= n) return 0;
            rb_value right = regs[ins->right];
            if (!rb_is_fixnum(left) || !rb_is_fixnum(right)) return 0;
            int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right);
            /* All products of signed 32-bit operands fit in int64_t. */
            if (x != (int32_t)x || y != (int32_t)y) return 0;
            if (ins->condition) {
                unsigned cond = ins->predicate ? ins->predicate : ins->condition ^ 1u;
                int yes = cond == RB_JCC_LT ? x < y : cond == RB_JCC_LE ? x <= y :
                          cond == RB_JCC_GT ? x > y : cond == RB_JCC_GE ? x >= y : x == y;
                if (ins->predicate) regs[ins->dst] = yes ? RB_TRUE : RB_FALSE;
                k = yes == (cond == ins->condition) ? ins->target : k + info->width;
                continue;
            }
            if (op != RB_Q_FIX_ADD && op != RB_Q_FIX_SUB && op != RB_Q_FIX_MUL) return 0;
            int64_t z = op == RB_Q_FIX_ADD ? x + y : op == RB_Q_FIX_SUB ? x - y : x * y;
            if (!rb_fix_fits(z)) return 0;
            out = rb_fixnum(z);
        }
        regs[ins->dst] = out;
        k += info->width;
    }
}

/* Inline an acyclic callback tree with known invocation counts. A branch
 * inside the block is also fine when it cannot change the set of calls.
 * Charge the maximum space the original VM frames could have occupied. */
static int expand_block(rb_jit_call_ir *g, unsigned node, unsigned depth, unsigned slots) {
    const rb_jit_call_node *fn = &g->nodes[node];
    rb_jit_yield_schedule *q = &g->schedule;
    if (depth > CALL_BODIES || ++q->expanded > CALL_BODIES ||
        q->calls + q->count * q->expanded > CALL_BUDGET) return 0;
    slots += fn->code->register_count;
    if (depth > q->height) q->height = depth;
    if (slots > q->slots) q->slots = slots;
    ++q->counts[node];
    for (unsigned i = fn->start; i < fn->end; i += g->info[i].width) {
        const rb_jit_op *ins = &g->body.ops[i];
        q->block_steps += g->info[i].steps;
        if (ins->condition) {
            if (depth > 1) return 0;
            q->branches = 1;
        }
        if (ins->op == OP_FINISH && i + 1 != fn->end && !q->branches) return 0;
        if (ins->op == RB_Q_SEND_RUBY || ins->op == RB_Q_SEND_PROC ||
            (ins->op == OP_YIELD && g->plan.iterator)) {
            /* Every committed iteration must enter the same callees. */
            if (q->branches) return 0;
            if (!expand_block(g, g->info[i].child, depth + 1, slots)) return 0;
        }
    }
    return !q->branches || q->expanded == 1 || g->plan.iterator;
}

/* Only the complete sequence is evidence for a stride or range. Arbitrary
 * order, large Fixnums and reassigned arguments still use checked code. */
static void schedule_facts(rb_state *s, rb_jit_call_ir *g) {
    rb_jit_yield_schedule *q = &g->schedule;
    for (unsigned j = 0; j < 2 && j < g->plan.locals; ++j) {
        rb_value v;
        if (!g->plan.local[j].yielded &&
            jit_local(s, g->caller, &g->plan.local[j], &v) && rb_is_fixnum(v))
            q->fix_captures |= jit_slot_bit(j);
    }
    if (g->plan.iterator) return;
    rb_value first = q->values[0], stride = q->values[1] - first;
    if ((rb_value)(int64_t)(int32_t)first == first)
        q->scale = stride == 2 ? 1 : stride == 4 ? 2 : stride == 8 ? 3 : 0;
    q->small_input = 1;
    for (unsigned i = 0; i < q->count; ++i) {
        if (q->values[i] != first + i * stride) q->scale = 0;
        if (q->values[i] > INT32_MAX) q->small_input = 0;
    }
    const rb_jit_call_node *block = &g->nodes[g->plan.block - 1];
    for (unsigned k = block->start; k < block->end; k += g->info[k].width)
        if (g->info[k].changed & 1u) q->small_input = 0;
}

static int prepare_send(rb_state *s, rb_jit_call_ir *g, const rb_frame *r, uint32_t word) {
    const rb_site_ic *ic = &r->code->ics[word >> 24];
    const rb_site *sp = &((const rb_site *)r->code->metadata)[word >> 24];
    const rb_value *regs = s->current->values + r->base;
    unsigned block = (sp->flags & 2u) != 0;
    unsigned argc = sp->argc - block;
    /* A method reduced to FINISH cannot amortize even the entry guards. */
    if (call_node_for(g, ic->target, argc) != 0 || g->count < 2) return 0;
    g->plan.argc = (uint8_t)argc;
    g->klass = ic->klass;
    g->receiver = regs[(word >> 16) & 255u];
    g->caller = r;
    if (block) {
        rb_value sb = regs[sp->args + argc];
        if (!(sp->flags & RB_CALL_LITERAL) || !(ic->target->h.flags & RB_CODE_BLOCK_BORROW) ||
            !rb_is_sblock(sb) || rb_sblock_frame(sb) != s->current->frame_count - 1 ||
            rb_sblock_const(sb) >= r->code->constant_count) return 0;
        rb_value v = r->code->constants[rb_sblock_const(sb)];
        if (!rb_type(v, RB_T_CODE)) return 0;
        const rb_code *body = (const rb_code *)rb_header_of(v);
        if (!(body->flags & C_BLOCK) || (body->flags & C_ARGMAP) ||
            call_node_for(g, body, body->simple_arity) != 1) return 0;
        g->plan.block = 2;
    } else if (ic->target->flags & C_ARGMAP) return 0;
    for (unsigned i = 0; i < g->plan.bodies; ++i)
        if (!call_analyze(s, g, i)) return 0;

    const rb_value *args = regs + sp->args;
    g->scheduled = schedule_yields(g, sp, args) &&
                   expand_block(g, g->plan.block - 1, 1, 0) &&
                   g->schedule.depth + g->schedule.height <= CALL_DEPTH;
    if (g->scheduled) {
        g->args = args;
        g->plan.depth = (uint8_t)(g->schedule.depth + g->schedule.height);
        g->plan.slots = (uint16_t)(g->schedule.depth * g->nodes[0].code->register_count + g->schedule.slots);
        schedule_facts(s, g);
        wrap_block(s, g);
    }
    return 1;
}

/* The VM already owns a fresh iteration frame. Compile its pure body only.
 * The C runner selects the input sequence and commits a complete batch. */
static int prepare_iterator(rb_state *s, rb_jit_call_ir *g, const rb_frame *r, unsigned kind) {
    const rb_code *code = r->code;
    if (!(code->flags & C_BLOCK) || (code->flags & C_ARGMAP) || call_node_for(g, code, 1) != 0)
        return 0;
    g->caller = &s->current->frames[r->outer_frame];
    g->klass = rb_fast_lookup_class(s, r->self);
    if (rb_type(r->block, RB_T_PROC)) g->yielded = (const rb_proc *)rb_header_of(r->block);
    g->plan.iterator = (uint8_t)kind;
    g->plan.block = g->plan.depth = 1;
    g->schedule.count = RB_JIT_BATCH;
    for (unsigned i = 0; i < g->plan.bodies; ++i)
        if (!call_analyze(s, g, i)) return 0;
    if (g->plan.shape || !expand_block(g, 0, 1, 0) || g->schedule.slots > CALL_REGS) return 0;
    g->plan.depth = (uint8_t)g->schedule.height;
    g->plan.slots = (uint16_t)(g->schedule.slots - code->register_count);
    g->plan.frames_per_item = (uint8_t)g->schedule.expanded;
    schedule_facts(s, g);
    g->scheduled = 1;
    return 1;
}

static RB_NOINLINE void jit_compile_call(rb_state *s, const rb_frame *r, rb_jit_site *site,
                                         rb_jit_loop *loop, uint32_t word) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    uint64_t begin = cpu_ns();
    rb_jit_call_ir g = {0};
    uint8_t page_code[RB_JIT_PAGE];
    rb_jit_emit_stats stats = {0};
    g.send_pc = site->pc >> 2;
    ++cache->attempts;
    loop->retry = UINT32_MAX;
    int ok = site->pc == RB_JIT_ITER || site->pc == RB_JIT_YIELDED
        ? prepare_iterator(s, &g, r, word)
        : prepare_send(s, &g, r, word);
    if (ok && rb_jit_arch_emit_call(&g, page_code, &stats) &&
        stats.size <= RB_JIT_PAGE - sizeof(call_plan)) {
        int keyed = 1;
        for (unsigned i = 0; i < g.plan.bodies; ++i)
            if (!jit_key(s, g.nodes[i].code, &g.plan.keys[i])) { keyed = 0; break; }
        if (keyed) {
            loop->weight = (uint8_t)g.count;
            if (!make_room(s, loop, site->hits) ||
                !publish(s, loop, page_code, stats.size, 0, &g.plan, sizeof(g.plan))) {
                ++cache->denied;
            } else {
                if (!g.plan.iterator) ++cache->call_compiled;
                if (g.plan.shape) cache->shapes |= UINT64_C(1) << (g.plan.shape - 1);
                if (g.plan.wrapper) {
                    uint16_t *hint = &cache->blocks[block_hash(r->code)];
                    if (!*hint) ++cache->block_hints;
                    *hint = (uint16_t)(1 + (site - s->jit->sites));
                }
                if (loop->versions) ++cache->recompiled;
                ++loop->versions;
                loop->misses = 0;
                cache->guard_tests += stats.guard_tests;
                cache->forwarded += stats.forwarded;
            }
        }
    }
    uint64_t finish = cpu_ns();
    if (finish >= begin && begin) {
        uint64_t ns = finish - begin;
        cache->compile_ns += ns;
        loop->cost_us = ns / 1000 >= UINT8_MAX ? UINT8_MAX : (uint8_t)(ns / 1000 + 1);
    }
}

/* ============================================================================
 * 4. Runtime transaction runners (loops, calls, yielded blocks, iterators)
 * ============================================================================ */

/* Match the idle VM poll. A native leaf cannot allocate, call out or change
 * the current frame. A pending collection or epoch change requires the VM. */
static inline int can_run(const rb_state *s, const rb_code *code) {
    return !rb_gc_observed && s->gc.phase == RB_GC_IDLE && s->gc.debt < s->gc.threshold &&
        !(s->flags & (RB_STRESS | RB_BOOT)) && code->quick_epoch == s->lookup_epoch &&
        s->active_quick_epoch == s->lookup_epoch && s->lookup_epoch != UINT64_MAX &&
        s->next_identity <= UINT64_MAX - 512;
}

/* Recheck every nested dispatch against the current weak IC, including
 * those refreshed after a collection. Only self sends are admitted. */
static int nested_guards(const rb_state *s, const call_plan *p, const rb_class *klass) {
    for (unsigned i = 0; i < p->edges; ++i) {
        const call_edge *e = &p->edge[i];
        const rb_code *parent = call_code(s, p, e->parent);
        if (parent->ic_epoch != s->quick_epoch) return 0;
        const rb_site_ic *child = &parent->ics[e->ordinal];
        if (child->klass != klass || child->target != call_code(s, p, e->child)) return 0;
    }
    return 1;
}

static int call_guards(const rb_state *s, const rb_frame *r, const rb_site_ic *ic,
                       const call_plan *p, rb_value recv, rb_value block, call_work *w) {
    if (ic->target != call_code(s, p, 0)) return 0;
    if (p->shape) {
        const rb_table *t = rb_is_heap(recv) ? rb_header_of(recv)->ivars : NULL;
        if (!t || !(t->h.flags & RB_TABLE_SHAPED) ||
            t->shape != &s->shapes[p->shape - 1]) return 0;
        w->ivars = t;
    }
    if (p->block) {
        const rb_code *code = call_code(s, p, p->block - 1);
        if (!p->wrapper && (!rb_is_sblock(block) ||
            rb_sblock_frame(block) != s->current->frame_count - 1 ||
            rb_sblock_const(block) >= r->code->constant_count ||
            r->code->constants[rb_sblock_const(block)] != (rb_value)(uintptr_t)code)) return 0;
        if ((code->quick_epoch == s->lookup_epoch && r->cref != code->cref) ||
            (code->seed_self && r->self != recv)) return 0;
        for (unsigned i = 0; i < p->locals; ++i) {
            call_local local = p->local[i];
            if (p->wrapper && !--local.depth) continue; /* internal to the enclosing block */
            if (!jit_local(s, r, &local, &w->local[i])) return 0;
        }
    }
    if (p->lambda) {
        rb_value value = w->local[p->callback - 1];
        if (!rb_type(value, RB_T_PROC)) return 0;
        const rb_proc *proc = (const rb_proc *)rb_header_of(value);
        if (!(proc->flags & RB_PROC_LAMBDA) ||
            proc->h.klass != (rb_class *)rb_header_of(s->core[RB_CORE_PROC]) ||
            proc->code != call_code(s, p, p->lambda - 1) ||
            proc->cref != proc->code->cref || (proc->code->seed_self && proc->self != recv)) return 0;
        w->callback = value;
    }
    return nested_guards(s, p, ic->klass);
}

static void call_miss(rb_jit_cache *cache, const rb_jit_site *site, rb_jit_loop *loop) {
    if (loop->misses < MAX_MISSES) ++loop->misses;
    if (loop->misses >= MISS_LIMIT) {
        ++cache->backoffs;
        loop->retry = after(site->hits, CALL_HEAT << (loop->misses - MISS_LIMIT));
    }
}

typedef rb_value (*native_call)(rb_value *, call_work *, rb_value *, unsigned);
static native_call call_entry(const rb_jit_loop *loop) {
    native_call run;
    _Static_assert(sizeof(run) == sizeof(loop->page), "native entry address size");
    memcpy(&run, &loop->page, sizeof(run));
    return run;
}

/* Speculate only into dead capacity above value_count. Every native call
 * checks the same frame and register space it would consume in the VM.
 * No helper, allocation, poll or Ruby callback runs before commit. */
static uint32_t execute_call(rb_state *s, const rb_frame *r, rb_jit_site *site,
                             rb_jit_loop *loop, const rb_site_ic *ic, rb_value recv,
                             rb_value *args, rb_value *dst) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    const call_plan *p = call_info(loop);
    rb_fiber *f = s->current;
    unsigned left = f->frame_capacity - f->frame_count;
    if (!left || f->value_capacity - f->value_count < ic->target->register_count + 3u) return 0;

    call_work work;
    if (!call_guards(s, r, ic, p, recv,
                     p->block && !p->wrapper ? args[p->argc] : RB_NIL, &work)) goto miss;
    if (p->depth && (left < p->depth || f->value_capacity - f->value_count < p->slots + 3u))
        return 0;
    rb_value *frame = f->values + f->value_count;
    unsigned argc = p->wrapper ? 1 : p->argc;
    for (unsigned i = 0; i < argc; ++i) {
        if (rb_is_sblock(args[i])) goto miss;
        frame[i] = args[i];
    }
    if (!p->depth) memset(work.counts, 0, sizeof(work.counts));
    native_call run = call_entry(loop);
    rb_value result = run(frame, &work, f->values + f->value_capacity - 3,
                          left < CALL_DEPTH ? left : CALL_DEPTH);
    if (result == RB_UNDEF) goto miss;

    unsigned frames = 0;
    for (unsigned i = 0; i < p->bodies; ++i) {
        unsigned count = work.counts[i];
        frames += count;
        if (s->jit_enabled && i + 1 != p->block && i + 1 != p->lambda && i + 1 != p->wrapper) {
            rb_jit_site *key = &s->jit->sites[p->keys[i]];
            key->hits = after(key->hits, count);
        }
    }
    s->next_identity += frames + (p->lambda ? work.counts[p->lambda - 1] : 0);
    for (unsigned i = 0; i < p->locals; ++i)
        if (p->local[i].write && (!p->wrapper || p->local[i].depth == 2))
            f->values[r->base + p->local[i].slot] = work.local[i];
    if (p->wrapper) {
        ++cache->wrapped;
        site->hits = after(site->hits, 1);
    } else if (p->block) args[p->argc] = RB_NIL;
    if (p->depth) ++cache->scheduled;
    *dst = result;
    ++cache->call_hits;
    cache->call_frames += frames;
    cache->call_steps += work.steps;
    loop->last_use = cache->clock;
    loop->misses = 0;
    return work.steps;

miss:
    ++cache->call_exits;
    call_miss(cache, site, loop);
    return 0;
}

RB_NOINLINE uint32_t rb_jit_call(rb_state *s, const rb_frame *r, uint32_t pc, uint32_t word) {
    const rb_code *caller = r->code;
    rb_jit_site *site = probe(s, caller, pc | RB_JIT_CALL, 1);
    if (!site || site->hits < CALL_HEAT) return 0;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    rb_jit_loop *loop = &cache->loops[site - cache->profile.sites];
    if (loop->retry == UINT32_MAX || site->hits < loop->retry ||
        !s->fast_alloc || !can_run(s, caller) || !rb_direct_local(r) || r->cref != caller->cref)
        return 0;
    ++cache->clock;
    if (!loop->page) {
        if (loop->versions >= RB_JIT_VERSIONS) return 0;
        jit_compile_call(s, r, site, loop, word);
        if (!loop->page) return 0;
    }
    if (call_info(loop)->wrapper) return 0; /* This transaction starts at YIELD. */
    const rb_site *sp = &((const rb_site *)caller->metadata)[word >> 24];
    rb_value *regs = s->current->values + r->base;
    return execute_call(s, r, site, loop, &caller->ics[word >> 24], regs[(word >> 16) & 255u],
                        regs + sp->args, regs + ((word >> 8) & 255u));
}

/* A borrowed block may itself contain one constant-argument iterator.
 * Enter before pushing that block. A miss leaves its original YIELD intact. */
RB_NOINLINE uint32_t rb_jit_yield(rb_state *s, const rb_frame *r, uint32_t arg, uint32_t dst) {
    rb_fiber *f = s->current;
    const rb_frame *owner = f->frames + rb_sblock_frame(r->block);
    const rb_code *code = (const rb_code *)rb_header_of(owner->code->constants[rb_sblock_const(r->block)]);
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    unsigned slot = cache->blocks[block_hash(code)];
    if (!slot) return 0;
    rb_jit_site *site = &s->jit->sites[slot - 1];
    rb_jit_loop *loop = &cache->loops[slot - 1];
    if (site->code != code || !(site->pc & RB_JIT_CALL) || !loop->page ||
        !call_info(loop)->wrapper || loop->retry > site->hits || !s->fast_alloc ||
        !can_run(s, code) || !rb_direct_local(owner) || code->cref != owner->cref ||
        code->ic_epoch != s->quick_epoch || f->frame_count >= 0xffffffu) return 0;
    unsigned word = code->words[site->pc >> 2];
    if ((word & 255u) != RB_Q_SEND_RUBY) return 0;
    const rb_site_ic *ic = &code->ics[word >> 24];
    if (!ic->target || !ic->klass || ic->klass != rb_fast_lookup_class(s, owner->self)) return 0;
    ++cache->clock;
    return execute_call(s, owner, site, loop, ic, owner->self, f->values + arg, f->values + dst);
}

/* vm_iter_step has already entered the next block in its physical frame.
 * Leave at least one item for that frame so exhaustion, break and ordinary
 * returns always use the interpreter. On failure neither the cursor, the
 * captured slots nor an Array#map result have been touched by the batch. */
RB_NOINLINE uint32_t rb_jit_iter(rb_state *s, rb_frame *r, rb_cont *cont) {
    enum { N = RB_JIT_BATCH };
    _Static_assert(!(N & (N - 1)) && N <= 64, "iterator sampling and poll interval");
    const rb_code *code = r->code;
    const rb_frame *caller = r - 1;
    rb_fiber *f = s->current;
    unsigned id = caller->method->builtin_id, kind;
    const rb_array *arr = NULL;
    rb_array *res = NULL;
    uint64_t remaining;
    if (r->argc != 1 || !s->fast_alloc) return 0;
    /* Library methods can forward a Proc to many iterations. Key by that
     * body when it is hot, and validate both bodies on every entry. */
    const rb_proc *yielded = rb_type(r->block, RB_T_PROC)
        ? (const rb_proc *)rb_header_of(r->block) : NULL;
    if (yielded && yielded->code && yielded->code->quick_epoch == s->lookup_epoch)
        code = yielded->code;
    if (r->code->quick_epoch == s->lookup_epoch && r->cref != r->code->cref) return 0;
    if (!can_run(s, code)) return 0;
    if (id == B_EACH || id == B_ARRAY_MAP) {
        arr = (const rb_array *)rb_header_of(caller->self);
        if (cont->cursor >= arr->length) return 0;
        remaining = arr->length - cont->cursor - 1;
        kind = id == B_ARRAY_MAP ? ITER_MAP : ITER_ITEMS;
        if (kind == ITER_MAP) {
            res = (rb_array *)rb_header_of(f->values[caller->base + 2]);
            if (res == arr) return 0;
        }
    } else if (id == B_TIMES) {
        if (cont->flags != 1 || !s->fast_epoch || s->fast_epoch != s->lookup_epoch ||
            !(s->fast_flags & RB_FAST_INT_LT) || cont->cursor >= cont->limit) return 0;
        remaining = cont->limit - cont->cursor - 1;
        kind = ITER_INDEX;
    } else if (id == B_RANGE_EACH) {
        if ((cont->flags & 6u) || (int64_t)cont->cursor >= (int64_t)cont->limit) return 0;
        remaining = cont->limit - cont->cursor - (cont->flags & 1u);
        kind = ITER_INDEX;
    } else return 0;
    if (remaining < N) return 0;
    const rb_frame *owner = &f->frames[r->outer_frame];
    rb_jit_site *site = probe(s, code, code == r->code ? RB_JIT_ITER : RB_JIT_YIELDED, 1);
    if (!site) return 0;
    site->hits = after(site->hits, N - 1);
    if (site->hits < CALL_HEAT) return 0;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    rb_jit_loop *loop = &cache->loops[site - cache->profile.sites];
    if (loop->retry == UINT32_MAX || site->hits < loop->retry) return 0;
    cache->clock += N;
    if (!loop->page) {
        if (loop->versions >= RB_JIT_VERSIONS) return 0;
        jit_compile_call(s, r, site, loop, kind);
        if (!loop->page) return 0;
    }
    const call_plan *p = call_info(loop);
    if (p->iterator != kind || call_code(s, p, 0) != r->code ||
        (p->yielded && (!yielded || yielded->code != call_code(s, p, p->yielded - 1) ||
            yielded->cref != yielded->code->cref)) ||
        (p->edges && !nested_guards(s, p, rb_fast_lookup_class(s, r->self)))) return 0;
    if (p->depth > 1 && (p->depth - 1u > f->frame_capacity - f->frame_count ||
        p->slots + 3u > f->value_capacity - f->value_count)) return 0;
    call_work work;
    rb_value scratch[CALL_REGS], output[N], *slots[CALL_LOCALS];
    for (unsigned i = 0; i < p->locals; ++i) {
        const call_local *local = &p->local[i];
        if (local->yielded) {
            if (!yielded) return 0;
            slots[i] = cell_slot(yielded->env, local->depth - 1u, local->slot);
        } else slots[i] = local_slot(s, owner, local);
        if (!slots[i] || rb_is_sblock(*slots[i]) || *slots[i] == RB_UNDEF) return 0;
        /* A forwarded closure might refer to a cell already captured by
         * its wrapper. Two speculative copies must never diverge. */
        for (unsigned j = 0; j < i; ++j)
            if (slots[i] == slots[j] && (local->write || p->local[j].write)) return 0;
        work.local[i] = *slots[i];
    }
    native_call run = call_entry(loop);
    unsigned steps = 0;
    for (unsigned batch = 0; batch < MAX_SLICES && remaining >= N; ++batch, remaining -= N) {
        if (batch && !can_run(s, code)) break;
        if (arr) work.items = arr->items + cont->cursor;
        else work.first = rb_fixnum((int64_t)cont->cursor);
        if (res) {
            if (res->capacity - res->length < N || res->mutation > UINT64_MAX - N) break;
            work.output = output;
        }
        if (run(scratch, &work, NULL, 0) == RB_UNDEF) {
            ++cache->iter_exits;
            call_miss(cache, site, loop);
            break;
        }
        if (res) {
            memcpy(res->items + res->length, output, sizeof(output));
            res->length += N;
            res->mutation += N;
        }
        for (unsigned i = 0; i < p->locals; ++i)
            if (p->local[i].write) *slots[i] = work.local[i];
        if (s->jit_enabled && p->edges) {
            for (unsigned i = 1; i < p->bodies; ++i) {
                if (i + 1 == p->yielded) continue;
                rb_jit_site *key = &s->jit->sites[p->keys[i]];
                key->hits = after(key->hits, work.counts[i]);
            }
        }
        cont->cursor += N;
        rb_value next = arr ? arr->items[cont->cursor] : rb_fixnum((int64_t)cont->cursor);
        f->values[caller->base] = f->values[r->base] = next;
        s->next_identity += N * p->frames_per_item;
        r->invocation = s->next_identity;
        ++cache->iter_batches;
        steps += work.steps;
        if (batch) {
            site->hits = after(site->hits, N);
            cache->clock += N;
        }
        loop->last_use = cache->clock;
        loop->misses = 0;
    }
    cache->iter_steps += steps;
    return steps;
}

static int prepare_objects(rb_state *s, const rb_frame *r, uint32_t header,
                           const rb_jit_objects *o, loop_inputs *in) {
    const rb_code *code = r->code;
    if (o->array) in->array = (const rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]);
    if (o->capture) {
        call_local c = {2, o->slot, 0, 0};
        if (!jit_local(s, r, &c, &in->capture)) return 0;
    }
    if (o->shape) {
        if (!rb_type(r->self, RB_T_OBJECT)) return 0;
        rb_header *h = rb_header_of(r->self);
        rb_table *t = h->ivars;
        if (!t || !(t->h.flags & RB_TABLE_SHAPED) || t->shape != &s->shapes[o->shape - 1] ||
            (o->write && (h->flags & RB_OBJ_FROZEN))) return 0;
        in->ivars = t;
    }
    unsigned group = 0;
    const rb_fiber *f = s->current;
    for (unsigned i = 0; i < o->count; ++i) {
        const rb_jit_dispatch *d = &o->sends[i];
        uint32_t pc = header + 4 * d->relative;
        const rb_code *target = s->jit->sites[d->key].code;
        const rb_method *method;
        rb_ancestor *origin;
        in->counts[i] = 0;
        if (!d->cache_slot) {
            if (code->ic_epoch != s->quick_epoch ||
                (code->words[pc >> 2] & 255u) != RB_Q_SEND_RUBY) return 0;
            const rb_site_ic *ic = &code->ics[d->ordinal];
            if (!ic->klass || ic->target != target) return 0;
            in->klass[i] = ic->klass;
            in->shape[group++] = &s->shapes[d->shape - 1];
            method = ic->body;
            origin = ic->origin;
        } else {
            const rb_call_cache *v = &s->call_cache[d->cache_slot - 1];
            const rb_site *sp = &((const rb_site *)code->metadata)[d->ordinal];
            in->klass[i] = NULL;
            if (v->epoch != s->lookup_epoch || v->call_flags != (RB_CACHE_SITE | sp->flags) ||
                v->code != code || v->pc != pc || v->cref != r->cref ||
                v->selector != code->constants[sp->selector] || !v->entry || v->entry->visibility ||
                !v->body || v->body->code != target) continue;
            in->klass[i] = v->klass;
            method = v->body;
            origin = v->origin;
        }
        unsigned slots = target->register_count + 3u;
        if (d->super_key) {
            const rb_code *parent = rb_jit_super_code(method, origin);
            if (!parent || parent != s->jit->sites[d->super_key - 1].code) return 0;
            slots += parent->register_count;
        }
        if (f->frame_capacity - f->frame_count < 1u + !!d->super_key ||
            f->value_capacity - f->value_count < slots) return 0;
    }
    return 1;
}

/* Enter at a taken JUMP or a warm LOOP_ENTER. The VM counts that instruction.
 * Return packed steps and the next directory index, or zero to interpret. */
RB_NOINLINE uint64_t rb_jit_run(rb_state *s, const rb_frame *r, uint32_t header, int backedge) {
    const rb_code *code = r->code;
    rb_jit_site *site = probe(s, code, header, backedge);
    s->jit_trace = NULL;
    if (!site || site->hits < RB_JIT_HOT - RB_JIT_RECORD) return 0;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    rb_jit_loop *loop = &cache->loops[site - cache->profile.sites];
    cache->clock += (unsigned)backedge;
    if (loop->retry == UINT32_MAX) return 0;
    int candidate = !loop->page || loop->misses == REBUILD;
    uint32_t threshold = loop->retry ? loop->retry : RB_JIT_HOT;
    if (site->hits < threshold && (backedge || !loop->page || loop->misses >= MISS_LIMIT)) {
        if (candidate && threshold - site->hits <= RB_JIT_RECORD) {
            if (cache->recorded != site) {
                cache->recorded = site;
                cache->paths = (rb_jit_paths){0};
                if (loop->page)
                    memcpy(&cache->paths, (uint8_t *)loop->page + RB_JIT_PATH_OFFSET, sizeof(cache->paths));
            }
            cache->trace_fuel = RB_JIT_INSNS;
            s->jit_trace = site;
        }
        return 0;
    }
    if (!s->fast_alloc || !rb_direct_local(r) || r->cref != code->cref ||
        !can_run(s, code)) return 0;

    if (RB_UNLIKELY(candidate)) {
        if (!backedge || loop->versions >= RB_JIT_VERSIONS) return 0;
        jit_compile_loop(s, r, site, loop);
        if (!loop->page) return 0;
        loop->misses = 0;
    }
    if (r->handler != loop->handler || r->nslot < code->register_count) return 0;

    const rb_jit_objects *objects = loop_info(loop);
    loop_inputs inputs;
    if ((objects->shapes || objects->capture || objects->array) &&
        !prepare_objects(s, r, header, objects, &inputs)) return 0;
    /* No reference into the VM survives the invocation. */
    typedef uint64_t (*native_loop)(rb_value *, loop_inputs *);
    native_loop run;
    _Static_assert(sizeof(run) == sizeof(loop->page), "native entry address size");
    memcpy(&run, &loop->page, sizeof(run));
    /* Every 64 backedges the leaf commits the register window and returns
     * here for a poll. An idle poll can reenter the same page immediately.
     * Bound the batch and widen the 16-bit per-slice counts before adding. */
    rb_value *values = s->current->values + r->base;
    unsigned slices = 0, trips = 0, steps = 0, reason;
    uint64_t result;
    do {
        result = run(values, &inputs);
        for (unsigned i = 0; i < objects->count; ++i) {
            unsigned count = inputs.counts[i];
            const rb_jit_dispatch *d = &objects->sends[i];
            unsigned frames = d->super_key ? count * 2 : count;
            s->next_identity += frames;
            cache->inlined += frames;
            if (s->jit_enabled) {
                rb_jit_site *key = &s->jit->sites[d->key];
                key->hits = after(key->hits, count);
                if (d->super_key) {
                    key = &s->jit->sites[d->super_key - 1];
                    key->hits = after(key->hits, count);
                }
            }
            inputs.counts[i] = 0;
        }
        ++slices;
        trips += (unsigned)(result >> 48);
        steps += (unsigned)(result >> 32) & 0xffffu;
        reason = (unsigned)(result >> 16) & 0xffffu;
        if (reason != RB_JIT_POLL) break;
        ++cache->yields;
        if (!can_run(s, code)) break;
        s->gc.metrics.last_step = 0;
    } while (slices < MAX_SLICES);
    unsigned relative = (unsigned)result & 0xffffu;
    cache->entries += slices;
    cache->iterations += trips;
    cache->steps += steps;
    cache->clock += trips;
    if (trips) loop->last_use = cache->clock;
    if (reason == RB_JIT_GUARD) ++cache->guards;
    if (reason == RB_JIT_OVERFLOW) ++cache->overflows;
    site->hits = after(site->hits, trips);
    loop->retry = 0;
    if (trips || reason == RB_JIT_DONE) loop->misses = 0;
    if (reason == RB_JIT_MISMATCH) ++cache->mismatches;
    if (reason == RB_JIT_SIDE) ++cache->side_exits;
    if (reason != RB_JIT_DONE && reason != RB_JIT_POLL) {
        /* Isolated cold arms need no delay. Re-record a changed path once.
         * Persistent side exits or type misses stay in the interpreter for
         * progressively longer intervals, even across short invocations. */
        if (loop->misses < MAX_MISSES) ++loop->misses;
        if (loop->versions < RB_JIT_VERSIONS && (reason == RB_JIT_MISMATCH ||
                (reason == RB_JIT_SIDE && loop->misses >= MISS_LIMIT))) {
            loop->misses = REBUILD;
            loop->retry = after(site->hits, RB_JIT_RECORD);
        } else if (loop->misses >= MISS_LIMIT) {
            ++cache->backoffs;
            loop->retry = after(site->hits, RB_JIT_HOT << (loop->misses - MISS_LIMIT));
        } else if (reason != RB_JIT_SIDE) loop->retry = after(site->hits, RB_JIT_HOT);
    }
    return (uint64_t)steps << 32 | ((header >> 2) + relative);
}
#endif
#endif
