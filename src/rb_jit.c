#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define RB_JIT_INTERNAL
#include "rb_internal.h"

#if RB_ENABLE_JIT
#if RB_JIT_X64
#include <time.h>
/* Keep analysis and publication small without changing the optimization
 * policy for helpers executed on every native entry or method call. */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#define RB_JIT_COMPILER RB_NOINLINE __attribute__((cold, optimize("Oz")))
#elif defined(__GNUC__) && !defined(__clang__)
#define RB_JIT_COMPILER RB_NOINLINE __attribute__((cold, optimize("Os")))
#elif defined(__clang__)
#define RB_JIT_COMPILER RB_NOINLINE __attribute__((cold, minsize))
#else
#define RB_JIT_COMPILER RB_NOINLINE
#endif
enum { T2_FRESH = 0, T2_TIER1 = 1, T2_PENDING = 2, T2_DONE = 3 };
#ifndef RB_JIT_LOOP_FEEDBACK
#define RB_JIT_LOOP_FEEDBACK 1
#endif
/* Generic SF_OP_LEAF -> rb_leaf_call helper (default on via RB_JIT_LEAF_OPS in rb_jit.h). */
#endif

/* Clang 18+ UBSan enables -fsanitize=function, which reads 8 bytes before an
 * indirect call target. JIT RX pages are page-aligned with no prefix header. */
#if defined(__clang__)
#define RB_NO_UBSAN_FN __attribute__((no_sanitize("function")))
#else
#define RB_NO_UBSAN_FN
#endif

_Static_assert(sizeof(rb_jit_profile) <= 32768, "JIT profile budget");
_Static_assert(sizeof(rb_jit_cache) <= 65536, "JIT metadata budget");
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
#if RB_JIT_X64 && defined(RB_JIT_DIAG)
    if (s->jit_mode) ((rb_jit_cache *)profile)->diag = (rb_jit_diag *)calloc(1, sizeof(rb_jit_diag));
#endif
    s->jit = profile;
    return profile;
}

#if RB_JIT_X64 && defined(RB_JIT_DIAG)
const rb_jit_diag *rb_jit_diagnostics(const rb_state *s) {
    if (!s || !s->jit || !s->jit_mode) return NULL;
    return ((const rb_jit_cache *)s->jit)->diag;
}

const char *rb_jit_reject_name(uint32_t reason) {
    switch (reason) {
    case RB_JIT_REJ_NONE: return "none";
    case RB_JIT_REJ_TOO_SHORT: return "too_short";
    case RB_JIT_REJ_TOO_LONG: return "too_long";
    case RB_JIT_REJ_WIDE: return "wide";
    case RB_JIT_REJ_HANDLERS: return "handlers";
    case RB_JIT_REJ_UNSUPPORTED: return "unsupported";
    case RB_JIT_REJ_RETRY_SEND: return "retry_send";
    case RB_JIT_REJ_NO_FINISH: return "no_finish";
    case RB_JIT_REJ_LOW_WORK: return "low_work";
    case RB_JIT_REJ_NO_PROGRESS: return "no_progress";
    case RB_JIT_REJ_EMIT: return "emit";
    case RB_JIT_REJ_DENIED: return "denied";
    default: return "unknown";
    }
}

const char *rb_jit_opcode_name(uint32_t raw_op) {
    if (raw_op >= RB_I_AD && raw_op < RB_I_PAIR) raw_op -= RB_I_AD;
    switch (raw_op) {
    case OP_CONST: return "CONST";
    case OP_MOVE: return "MOVE";
    case OP_GET: return "GET";
    case OP_SET: return "SET";
    case OP_CELL_GET: return "CELL_GET";
    case OP_CELL_SET: return "CELL_SET";
    case OP_SEND: return "SEND";
    case OP_PROC: return "PROC";
    case OP_NAMED: return "NAMED";
    case OP_ARRAY: return "ARRAY";
    case OP_RETURN: return "RETURN";
    case OP_FINISH: return "FINISH";
    case OP_ENTER: return "ENTER";
    case OP_LEAVE: return "LEAVE";
    case OP_END_ENSURE: return "END_ENSURE";
    case OP_DEF: return "DEF";
    case OP_CLASS: return "CLASS";
    case OP_SELF: return "SELF";
    case OP_CONSTANT: return "CONSTANT";
    case OP_CLASS_EXT: return "CLASS_EXT";
    case OP_BREAK: return "BREAK";
    case OP_NEXT: return "NEXT";
    case OP_YIELD: return "YIELD";
    case OP_JUMP: return "JUMP";
    case OP_BRANCH_FALSE: return "BRANCH_FALSE";
    case OP_BRANCH_TRUE: return "BRANCH_TRUE";
    case OP_HASH: return "HASH";
    case OP_SUPER: return "SUPER";
    case OP_DEFAULT: return "DEFAULT";
    case OP_ARG_CONVERT: return "ARG_CONVERT";
    case OP_ARG_CHECK: return "ARG_CHECK";
    case OP_ARG_APPEND: return "ARG_APPEND";
    case OP_FORWARD: return "FORWARD";
    case OP_KEY_DEFAULT: return "KEY_DEFAULT";
    case OP_KEY_MERGE: return "KEY_MERGE";
    case OP_KEY_FORWARD: return "KEY_FORWARD";
    case OP_KEY_INIT: return "KEY_INIT";
    case OP_LOOP_ENTER: return "LOOP_ENTER";
    case OP_LOOP_LEAVE: return "LOOP_LEAVE";
    case OP_LOOP_CONTROL: return "LOOP_CONTROL";
    case OP_STRINGIFY: return "STRINGIFY";
    case OP_TEXT_JOIN: return "TEXT_JOIN";
    case OP_INTERN_TEXT: return "INTERN_TEXT";
    case OP_RANGE: return "RANGE";
    case OP_IVAR_GET: return "IVAR_GET";
    case OP_IVAR_SET: return "IVAR_SET";
    case RB_Q_FIX_ADD: return "Q_FIX_ADD";
    case RB_Q_FIX_SUB: return "Q_FIX_SUB";
    case RB_Q_FIX_MUL: return "Q_FIX_MUL";
    case RB_Q_FIX_DIV: return "Q_FIX_DIV";
    case RB_Q_FIX_MOD: return "Q_FIX_MOD";
    case RB_Q_FIX_AND: return "Q_FIX_AND";
    case RB_Q_FIX_OR: return "Q_FIX_OR";
    case RB_Q_FIX_XOR: return "Q_FIX_XOR";
    case RB_Q_FIX_EQ: return "Q_FIX_EQ";
    case RB_Q_FIX_LT: return "Q_FIX_LT";
    case RB_Q_FIX_LE: return "Q_FIX_LE";
    case RB_Q_FIX_GT: return "Q_FIX_GT";
    case RB_Q_FIX_GE: return "Q_FIX_GE";
    case RB_Q_SEND_RUBY: return "Q_SEND_RUBY";
    case RB_Q_SEND_PROC: return "Q_SEND_PROC";
    case RB_Q_ARR_AT: return "Q_ARR_AT";
    case RB_Q_ARR_SET: return "Q_ARR_SET";
    case RB_Q_ARR_LEN: return "Q_ARR_LEN";
    case RB_Q_ARR_EMPTY: return "Q_ARR_EMPTY";
    case RB_Q_ARR_POP: return "Q_ARR_POP";
    case RB_Q_ARR_PUSH: return "Q_ARR_PUSH";
    case RB_Q_STR_BYTESIZE: return "Q_STR_BYTESIZE";
    case RB_Q_STR_EQ: return "Q_STR_EQ";
    case RB_Q_STR_ADD: return "Q_STR_ADD";
    case RB_Q_RNG_BEGIN: return "Q_RNG_BEGIN";
    case RB_Q_RNG_END: return "Q_RNG_END";
    case RB_Q_RNG_EXCL: return "Q_RNG_EXCL";
    case RB_Q_HASH_LEN: return "Q_HASH_LEN";
    case RB_Q_HASH_KEY: return "Q_HASH_KEY";
    case RB_Q_HASH_GET: return "Q_HASH_GET";
    case RB_Q_HASH_SET: return "Q_HASH_SET";
    case RB_Q_INT_TOF: return "Q_INT_TOF";
    case RB_Q_FLT_ADD: return "Q_FLT_ADD";
    case RB_Q_FLT_SUB: return "Q_FLT_SUB";
    case RB_Q_FLT_MUL: return "Q_FLT_MUL";
    case RB_Q_FLT_ABS: return "Q_FLT_ABS";
    case RB_Q_FLT_TOI: return "Q_FLT_TOI";
    case RB_Q_OBJ_EQ: return "Q_OBJ_EQ";
    case RB_Q_OBJ_NEQ: return "Q_OBJ_NEQ";
    case RB_Q_CLASS_NEW: return "Q_CLASS_NEW";
    case RB_Q_HASH_DELETE: return "Q_HASH_DELETE";
    case RB_Q_FIX_LT_BF: return "Q_FIX_LT_BF";
    case RB_Q_FIX_GT_BF: return "Q_FIX_GT_BF";
    case RB_Q_FIX_MOD_POW2: return "Q_FIX_MOD_POW2";
    case RB_Q_FIX_DIV_POW2: return "Q_FIX_DIV_POW2";
    case RB_Q_FIX_MOD_K: return "Q_FIX_MOD_K";
    case RB_I_WIDE16: return "WIDE16";
    case RB_I_WIDE32: return "WIDE32";
    default: return raw_op >= RB_I_PAIR && raw_op < RB_Q_FIX_ADD ? "PAIR" : "OTHER";
    }
}
#endif

#if RB_JIT_X64
static inline void sf_edges_clear(rb_jit_cache *cache) {
    if (RB_UNLIKELY(cache->sf_edges_used)) {
        memset(cache->sf_edges, 0, sizeof(rb_jit_sf_edge) * RB_JIT_SF_EDGES);
        cache->sf_edges_used = 0;
    }
}

static RB_NOINLINE void sf_edges_drop_slot(rb_jit_cache *cache, uint16_t slot) {
    if (!cache->sf_edges_used) return;
    for (unsigned i = 0; i < RB_JIT_SF_EDGES; ++i)
        if (cache->sf_edges[i].slot == slot) cache->sf_edges[i].caller = NULL;
}

static inline int sf_hdr_dead(const rb_header *h, uint8_t epoch, int minor) {
    return (!minor || !(h->color & RB_GEN_OLD)) && h->epoch != epoch;
}

static void jit_unmap(rb_state *s, rb_jit_loop *loop) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    unsigned index = (unsigned)(loop - cache->loops);
    const rb_jit_site *site = &s->jit->sites[index];
    if (loop->kind == RB_JIT_K_CALL) {
        uint16_t *hint = &cache->blocks[block_hash(site->code)];
        if (*hint == index + 1) {
            *hint = 0;
            --cache->block_hints;
        }
        if (loop->meta && call_info(loop)->shape && cache->shapes) --cache->shapes;
    } else if (loop->kind == RB_JIT_K_LOOP) {
        if (loop->meta && loop_info(loop)->has_shapes && cache->shapes) --cache->shapes;
    } else if (loop->meta) {
        if (sf_info(loop)->self_shape) --cache->shapes;
        if (sf_info(loop)->reader_shape) --cache->shapes;
    }
    if (loop->meta) {
        rb_mem(s, loop->meta, loop->meta_bytes, 0);
        cache->meta_bytes -= loop->meta_bytes;
        loop->meta = NULL;
        loop->meta_bytes = 0;
    }
    rb_jit_arena_page *pg = &cache->pages[loop->page_index];
    cache->used -= loop->size;
    loop->entry = NULL;
    loop->size = 0;
    ++cache->retired;
    sf_edges_clear(cache);
    if (pg->live && !--pg->live && pg->base) {
        if (cache->in_jit) {
            cache->deferred_unmap = 1;
        } else {
            rb_jit_arch_unmap(pg->base);
            pg->base = NULL;
            pg->used = 0;
            s->gc.allocated_bytes -= RB_JIT_PAGE;
            cache->committed -= RB_JIT_PAGE;
        }
    }
}

static void jit_flush_unmap(rb_state *s) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    cache->deferred_unmap = 0;
    for (unsigned pi = 0; pi < RB_JIT_MAX_PAGES; ++pi) {
        rb_jit_arena_page *pg = &cache->pages[pi];
        if (pg->base && !pg->live) {
            rb_jit_arch_unmap(pg->base);
            pg->base = NULL;
            pg->used = 0;
            s->gc.allocated_bytes -= RB_JIT_PAGE;
            cache->committed -= RB_JIT_PAGE;
        }
    }
}
#endif

/* Safepoint helpers cannot reenter Ruby. Defer unmapping an active
 * page until its native return address is off the stack. */
static void retire(rb_state *s, unsigned i) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (s->jit_trace == &s->jit->sites[i]) s->jit_trace = NULL;
    if (cache->recorded == &s->jit->sites[i]) cache->recorded = NULL;
    rb_jit_loop *loop = &cache->loops[i];
#if RB_JIT_X64
    if (loop->entry) jit_unmap(s, loop);
    if (cache->t2_ics) {
        unsigned lim = cache->t2_ic_high;
        for (unsigned k = 0; k < lim; ++k)
            if (cache->t2_ics[k].owner_slot == i) cache->t2_ics[k].klass = NULL;
    }
#endif
    *loop = (rb_jit_loop){0};
}

void rb_jit_invalidate(rb_state *s) {
#if RB_JIT_X64
    if (s->jit_mode) {
        rb_jit_cache *cache = (rb_jit_cache *)s->jit;
        sf_edges_clear(cache);
        if (cache->t2_ics) {
            memset(cache->t2_ics, 0, sizeof(rb_jit_t2_ic) * T2_IC_CAP);
            cache->t2_ic_next = 0;
            cache->t2_ic_high = 0;
            cache->t2_stale_mask = 0;
        }
#ifdef RB_JIT_DIAG
        if (cache->diag) ++cache->diag->invalidations;
#endif
    }
#endif
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_site *site = &s->jit->sites[i];
        if (!site->code || site->pc == RB_JIT_ENTRY) continue;
        retire(s, i);
        site->hits = 0;
        /* These hints live on the VM-owned code, just like quickened
         * words. Clear them before the weak site or its cache can go away. */
        rb_code *code = (rb_code *)site->code;
        if (site->pc == RB_JIT_BODY) {
            code->jit_slot = i + 1;
            ((rb_jit_cache *)s->jit)->loops[i].retry = RB_JIT_HOT;
        } else if ((site->pc & 3u) == RB_JIT_CALL) {
            code->jit_rejected = 0;
#if RB_JIT_X64
            if (code->ic_count>RB_JIT_SEND_HINTS)
                memset(rb_jit_call_tail(code),0,rb_jit_call_tail_size(code->ic_count));
#endif
        }
    }
}

void rb_jit_release(rb_state *s) {
    rb_jit_profile *profile = s->jit;
    if (profile && s->jit_mode) {
        rb_jit_invalidate(s);
#if RB_JIT_X64
        rb_jit_cache *cache = (rb_jit_cache *)profile;
        if (cache->sf_edges) {
            size_t ebytes = sizeof(rb_jit_sf_edge) * RB_JIT_SF_EDGES;
            rb_mem(s, cache->sf_edges, ebytes, 0);
            cache->sf_edges = NULL;
            cache->meta_bytes -= (uint32_t)ebytes;
        }
        if (cache->t2_ics) {
            size_t ibytes = sizeof(rb_jit_t2_ic) * T2_IC_CAP;
            rb_mem(s, cache->t2_ics, ibytes, 0);
            cache->t2_ics = NULL;
            cache->meta_bytes -= (uint32_t)ibytes;
            cache->t2_ic_next = 0;
            cache->t2_ic_high = 0;
            cache->t2_stale_mask = 0;
        }
#ifdef RB_JIT_DIAG
        if (cache->diag) {
            free(cache->diag);
            cache->diag = NULL;
        }
#endif
#endif
    }
    size_t bytes = rb_jit_bytes(s);
    s->jit_enabled = s->jit_mode = 0;
    s->jit = NULL;
    if (profile) rb_mem(s, profile, bytes, 0);
}

void rb_jit_prune(rb_state *s, uint8_t epoch, int minor) {
    int pruned = 0;
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_site *site = &s->jit->sites[i];
        if (site->code && (!minor || !(site->code->h.color & RB_GEN_OLD)) &&
            site->code->h.epoch != epoch) {
            if (s->jit_mode) retire(s, i);
            pruned |= site->pc == RB_JIT_ENTRY;
            site->code = NULL;
        }
    }
#if RB_JIT_X64
    if (s->jit_mode) {
        rb_jit_cache *cache = (rb_jit_cache *)s->jit;
        if (cache->sf_edges_used) {
            if (!minor) {
                sf_edges_clear(cache);
            } else {
                for (unsigned i = 0; i < RB_JIT_SF_EDGES; ++i) {
                    rb_jit_sf_edge *e = &cache->sf_edges[i];
                    if (e->caller &&
                        (sf_hdr_dead(&e->caller->h, epoch, 1) ||
                         (e->target && sf_hdr_dead(&e->target->h, epoch, 1)) ||
                         sf_hdr_dead(&e->klass->h, epoch, 1) ||
                         (e->body && sf_hdr_dead(&e->body->h, epoch, 1)) ||
                         (e->origin && sf_hdr_dead(&e->origin->h, epoch, 1)) ||
                         (e->caller_origin && sf_hdr_dead(&e->caller_origin->h, epoch, 1))))
                        e->caller = NULL;
                }
            }
        }
        if (cache->t2_ics) {
            unsigned lim = cache->t2_ic_high;
            for (unsigned i = 0; i < lim; ++i) {
                rb_jit_t2_ic *ic = &cache->t2_ics[i];
                if (ic->klass &&
                    (sf_hdr_dead(&ic->klass->h, epoch, minor) ||
                     (ic->target && sf_hdr_dead(&ic->target->h, epoch, minor))))
                    ic->klass = NULL;
            }
        }
    }
    if (pruned && s->jit_mode) {
        rb_jit_cache *cache = (rb_jit_cache *)s->jit;
        for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
            rb_jit_site *site = &cache->profile.sites[i];
            if (!cache->loops[i].entry) continue;
            int dead = 0;
            if (cache->loops[i].kind == RB_JIT_K_CALL) {
                const call_plan *p = call_info(&cache->loops[i]);
                for (unsigned j = 0; j < p->bodies; ++j) dead |= !call_code(s, p, j);
            } else if (cache->loops[i].kind == RB_JIT_K_LOOP) {
                const rb_jit_objects *o = loop_info(&cache->loops[i]);
                for (unsigned j = 0; j < o->count; ++j) {
                    const rb_jit_dispatch *d = &o->sends[j];
                    dead |= !s->jit->sites[d->key].code;
                    if (d->super_key) dead |= !s->jit->sites[d->super_key - 1].code;
                }
            } else {
                const rb_jit_sf_meta *m = sf_info(&cache->loops[i]);
                dead = m->reader_shape && !s->jit->sites[m->reader_key].code;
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
    if (empty) {
        *empty = (rb_jit_site){code, pc, 1};
#if RB_JIT_X64 && defined(RB_JIT_DIAG)
        if (s->jit_mode) {
            rb_jit_cache *cache = (rb_jit_cache *)profile;
            if (cache->diag) {
                rb_jit_diag_site *ds = &cache->diag->sites[empty - profile->sites];
                memset(ds, 0, sizeof(*ds));
                ds->start_pc = pc == RB_JIT_BODY ? code->seed_pc :
                    (pc == RB_JIT_ENTRY || pc == RB_JIT_ITER || pc == RB_JIT_YIELDED ? 0u : (pc & ~3u));
            }
        }
#endif
    } else if (profile->dropped != UINT64_MAX) ++profile->dropped;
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

static int jit_key(rb_state *s, const rb_code *code, uint16_t *key) {
    rb_jit_site *site = probe(s, code, RB_JIT_ENTRY, 0);
    if (!site) {
        site = probe(s, code, RB_JIT_ENTRY, 1);
        if (!site) return 0;
        site->hits = 0;
    }
    *key = (uint16_t)(site - s->jit->sites);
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

static int loop_uses_shape(const rb_jit_objects *o, uint16_t id) {
    if (!o->has_shapes) return 0;
    if (o->shape == id) return 1;
    for (unsigned i = 0; i < o->count; ++i)
        if (o->sends[i].shape == id) return 1;
    return 0;
}

/* Drop just the users of the dying shape before its slot can be recycled.
 * Unrelated collections must not turn healthy pages into permanent misses.
 * Keep the existing version budget even for repeatedly recreated shapes. */
void rb_jit_forget_shape(rb_state *s, const rb_shape *shape) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    uint16_t id = shape->id;
    sf_edges_clear(cache);
    if (cache->t2_ics) {
        unsigned lim = cache->t2_ic_high;
        for (unsigned k = 0; k < lim; ++k) {
            rb_jit_t2_ic *tic = &cache->t2_ics[k];
            if (tic->shape == shape) {
                tic->shape = NULL;
                if (tic->nfields & 0x80u) {
                    /* Virtual-only IC: fast path never checks ic->shape. */
                } else if (tic->nfields && tic->klass) {
                    cache->t2_stale_mask |= UINT32_C(1) << (tic->klass->cache_id & 31u);
                } else {
                    tic->klass = NULL;
                }
            }
        }
    }
    if (!cache->shapes) return;
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_loop *loop = &cache->loops[i];
        if (!loop->entry) continue;
        rb_jit_site *site = &cache->profile.sites[i];
        if (loop->kind == RB_JIT_K_CALL) {
            if (call_info(loop)->shape != id) continue;
        } else if (loop->kind == RB_JIT_K_LOOP) {
            if (!loop_uses_shape(loop_info(loop), id)) continue;
        } else {
            rb_jit_sf_meta *sm = (rb_jit_sf_meta *)loop->meta;
            if (sm->reader_shape != id) {
                if (sm->self_shape == id) {
                    sm->self_shape = 0;
                    --cache->shapes;
                }
                continue;
            }
            /* A helper can release the last owner. No native code may
             * observe this slot after reuse, even before the next poll. */
            if (cache->in_jit && cache->sf_ctx.reader_shape == shape)
                cache->sf_ctx.reader_class = NULL;
        }
        jit_unmap(s, loop);
        loop->misses = 0;
        loop->retry = loop->versions < RB_JIT_VERSIONS ? after(site->hits, RB_JIT_HOT) : UINT32_MAX;
    }
}

enum { HIT_HISTORY = 16384 };

/* Estimate two ns saved per reached bytecode, less the measured build cost.
 * Cap history and halve the resident's weight every 4096 other backedges.
 * The wrapping clock is only a ranking hint, never an execution guard. */
static int64_t benefit(const rb_jit_cache *cache, const rb_jit_loop *loop) {
    uint32_t hits = cache->profile.sites[loop - cache->loops].hits;
    if (hits > HIT_HISTORY) hits = HIT_HISTORY;
    if (loop->entry) {
        uint32_t age = (cache->clock - loop->last_use) >> 12;
        hits >>= age > 14 ? 14 : age;
    }
    return (int64_t)hits * loop->weight * 2 - 1000 * (int64_t)loop->cost_us;
}

static uint32_t reconsider(uint32_t hits) {
    return hits > UINT32_MAX / 4 ? UINT32_MAX : hits * 4;
}

static unsigned align16(unsigned size) {
    return (size + 15u) & ~15u;
}

/* Find an active arena page with room for `aligned` bytes, or a free slot
 * within jit_limit. Sets *is_new to 1 when a fresh mmap page is required. */
static int arena_find_page(const rb_state *s, unsigned aligned, int *is_new) {
    const rb_jit_cache *cache = (const rb_jit_cache *)s->jit;
    int empty = -1;
    for (unsigned i = 0; i < RB_JIT_MAX_PAGES; ++i) {
        const rb_jit_arena_page *pg = &cache->pages[i];
        if (pg->base) {
            if (aligned <= (unsigned)(RB_JIT_PAGE - pg->used)) {
                *is_new = 0;
                return (int)i;
            }
        } else if (empty < 0) empty = (int)i;
    }
    if (empty >= 0 && cache->committed + RB_JIT_PAGE <= s->jit_limit) {
        *is_new = 1;
        return empty;
    }
    return -1;
}

static void arena_evict_page(rb_state *s, unsigned page_index, int count_evict) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_loop *p = &cache->loops[i];
        if (p->entry && p->page_index == page_index) {
            if (count_evict) {
                uint32_t old = cache->profile.sites[i].hits;
                p->retry = p->versions < RB_JIT_VERSIONS ? reconsider(old) : UINT32_MAX;
                ++cache->evicted;
            }
            jit_unmap(s, p);
        }
    }
}

static int make_room(rb_state *s, rb_jit_loop *loop, unsigned size, uint32_t hits) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    unsigned aligned = align16(size);
    int is_new = 0;
    if (aligned > RB_JIT_PAGE) return 0;
    if (loop->entry) jit_unmap(s, loop);
    if (arena_find_page(s, aligned, &is_new) >= 0) return 1;
    if (hits >= RB_JIT_HOT * 4) {
        int victim = -1;
        int64_t victim_score = 0;
        ++cache->ranked;
        for (unsigned pi = 0; pi < RB_JIT_MAX_PAGES; ++pi) {
            if (!cache->pages[pi].base) continue;
            int64_t best = INT64_MIN;
            for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
                const rb_jit_loop *p = &cache->loops[i];
                if (p->entry && p->page_index == pi) {
                    int64_t b = benefit(cache, p);
                    if (b > best) best = b;
                }
            }
            if (victim < 0 || best < victim_score) {
                victim = (int)pi;
                victim_score = best;
            }
        }
        int64_t gain = benefit(cache, loop);
        if (victim >= 0 && gain > 0 && gain * 4 > victim_score * 5) {
            arena_evict_page(s, (unsigned)victim, 1);
            return 1;
        }
    }
    loop->retry = reconsider(hits);
    return 0;
}

static void mark_shape_used(rb_state *s, uint16_t id) {
    rb_shape *sh = rb_shape_by_id(s, id);
    if (sh) sh->flags |= RB_SHAPE_JIT_USED;
}

/* No code bytes are ever simultaneously writable and executable. Regions are
 * packed on 16-byte boundaries inside 4 KiB RX arena pages; cold metadata is
 * kept outside executable memory. */
static int publish(rb_state *s, rb_jit_loop *loop, const uint8_t *code, unsigned size,
                   unsigned handler, const void *meta_src, size_t meta_bytes) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    unsigned aligned = align16(size);
    int is_new = 0;
    if (aligned > RB_JIT_PAGE || !meta_bytes || meta_bytes > UINT16_MAX) return 0;
    int pi = arena_find_page(s, aligned, &is_new);
    if (pi < 0) return 0;
    size_t needed = meta_bytes + (is_new ? RB_JIT_PAGE : 0u);
    if (s->heap_limit < needed || s->gc.allocated_bytes > s->heap_limit - needed)
        return 0;
    rb_value pending = s->pending_error;
    uint64_t debt = s->gc.debt;
    void *meta = rb_mem(s, NULL, 0, meta_bytes);
    if (!meta) {
        rb_root_store(s, &s->pending_error, pending);
        return 0;
    }
    s->gc.debt = debt;
    memcpy(meta, meta_src, meta_bytes);

    rb_jit_arena_page *pg = &cache->pages[pi];
    void *entry = NULL;
    if (is_new) {
        void *base = rb_jit_arch_alloc_page();
        if (!base) {
            rb_mem(s, meta, meta_bytes, 0);
            return 0;
        }
        memcpy(base, code, size);
        if (!rb_jit_arch_seal_page(base, 0)) {
            rb_jit_arch_unmap(base);
            rb_mem(s, meta, meta_bytes, 0);
            return 0;
        }
        pg->base = base;
        pg->used = (uint16_t)aligned;
        pg->live = 1;
        entry = base;
        s->gc.allocated_bytes += RB_JIT_PAGE;
        cache->committed += RB_JIT_PAGE;
        if (cache->peak < cache->committed) cache->peak = cache->committed;
    } else {
        if (!rb_jit_arch_seal_page(pg->base, 1)) {
            rb_mem(s, meta, meta_bytes, 0);
            return 0;
        }
        entry = (uint8_t *)pg->base + pg->used;
        memcpy(entry, code, size);
        if (!rb_jit_arch_seal_page(pg->base, 0)) {
            /* Never leave a mapped page writable; retire its prior occupants. */
            arena_evict_page(s, (unsigned)pi, 0);
            rb_mem(s, meta, meta_bytes, 0);
            return 0;
        }
        pg->used = (uint16_t)(pg->used + aligned);
        ++pg->live;
    }
    if (s->peak_bytes < s->gc.allocated_bytes) s->peak_bytes = s->gc.allocated_bytes;
    cache->meta_bytes += (uint32_t)meta_bytes;
    cache->used += size;
    ++cache->compiled;
    loop->retry = 0;
    loop->sf_samples = loop->sf_work = loop->sf_penalty = 0;
    loop->size = (uint16_t)size;
    loop->handler = (uint16_t)handler;
    loop->page_index = (uint16_t)pi;
    loop->meta_bytes = (uint16_t)meta_bytes;
    loop->meta = meta;
    loop->last_use = cache->clock;
    loop->entry = entry;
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
        uint16_t key;
        if (!jit_key(s, parent, &key)) return 0;
        d.super_key = (uint16_t)(key + 1);
    }
    d.ordinal = (uint8_t)ordinal;
    d.relative = (uint8_t)relative;
    d.shape = shape->id;
    d.cache_slot = (uint16_t)cache_slot;
    m.group = o->groups;
    body->methods[o->count] = m;
    o->sends[o->count++] = d;
    o->has_shapes = 1;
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
        o->shape = shape->id;
        o->has_shapes = 1;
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
static RB_JIT_COMPILER int analyze_loop(rb_state *s, rb_jit_region *body, rb_jit_slots *incoming,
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
        case OP_SEND: {
#if RB_JIT_LEAF_OPS && RB_CALL_CACHE_SIZE
            /* Symbol sends and native leaves with no quick opcode need
             * safepoints. Waiting for arithmetic quickening here would
             * keep a warm literal send in the interpreter indefinitely. */
            if (s->jit_mode == RB_JIT_DIRECT && right < code->metadata_bytes / sizeof(rb_site)) {
                const rb_site *sp = &((const rb_site *)code->metadata)[right];
                uint32_t send_pc = (start + i) << 2;
                uint32_t lflags = (sp->flags & ~(RB_ARGS_TEXT | RB_TEXT_CHAIN | RB_ARGS_PACKED)) | RB_CACHE_SITE;
                uint32_t base_idx = (code->site_base + right) & (RB_CALL_CACHE_SIZE - 1);
                for (uint32_t ci = 0; ci < RB_CALL_CACHE_SIZE; ++ci) {
                    const rb_call_cache *cc = &s->call_cache[(base_idx + ci) & (RB_CALL_CACHE_SIZE - 1)];
                    uint8_t eff = 0, ret = 0;
                    if (cc->epoch == s->lookup_epoch && cc->code == code && cc->pc == send_pc &&
                        cc->call_flags == lflags && cc->cref == code->cref &&
                        cc->body && !cc->body->code &&
                        (cc->body->builtin_id == B_SEND || cc->body->builtin_id == B_PUBLIC_SEND ||
                         (rb_leaf_meta(s, cc->body->builtin_id, sp->argc, sp->flags, &eff, &ret) &&
                          !(eff & RB_LEAF_HAS_QUICKEN))))
                        return ANALYZE_UNSUPPORTED;
                }
            }
#endif
            return ANALYZE_RETRY; /* A cold arm can gain a specialization later. */
        }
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
    if (body->objects.has_shapes || body->objects.capture || body->objects.array) body->divisor = 0;
    if (RB_JIT_MERGE_GUARDS) prologue_constants(body, code);
    return ANALYZE_READY;
}

static RB_JIT_COMPILER void jit_compile_safepoint(rb_state *s, const rb_frame *r, rb_jit_site *site,
                                              rb_jit_loop *loop, int is_loop);

static RB_JIT_COMPILER void jit_compile_loop(rb_state *s, const rb_frame *r, rb_jit_site *site,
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
        align16(stats.size) <= RB_JIT_PAGE) {
        paths.objects = body.objects;
        loop->weight = (uint8_t)(body.length - body.skipped);
        if (!make_room(s, loop, stats.size, site->hits) ||
            !publish(s, loop, scratch.code, stats.size, r->handler, &paths, sizeof(paths))) {
            ++cache->denied;
        } else {
            loop->kind = RB_JIT_K_LOOP;
            if (loop->versions) ++cache->recompiled;
            ++loop->versions;
            loop->misses = 0;
            cache->skipped += body.skipped;
            if (paths.objects.has_shapes) {
                ++cache->shapes;
                if (paths.objects.shape) mark_shape_used(s, paths.objects.shape);
                for (unsigned j = 0; j < paths.objects.count; ++j)
                    mark_shape_used(s, paths.objects.sends[j].shape);
            }
            cache->guard_tests += stats.guard_tests;
            cache->combined += stats.combined;
            cache->forwarded += stats.forwarded;
        }
    } else if (loop->entry) {
        /* The cold arm needs the interpreter. Retain the original path and
         * spend the second version budget so it cannot trigger another build. */
        loop->versions = RB_JIT_VERSIONS;
        loop->retry = 0;
    } else if (status == ANALYZE_RETRY && site->hits <= UINT32_MAX / 2) {
        loop->retry = site->hits * 2;
    } else if (status == ANALYZE_UNSUPPORTED && s->jit_mode == RB_JIT_DIRECT) {
        /* Fall back to safepoint compilation for loops with heap/object ops. */
        --cache->attempts;
        jit_compile_safepoint(s, r, site, loop, 1);
        return;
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

static int jit_local(const rb_state *s, const rb_frame *r, const rb_env *env,
                     const call_local *local, rb_value *out) {
    rb_value *value = r ? local_slot(s, r, local) : cell_slot(env, local->depth - 1u, local->slot);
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
        if (!jit_local(s, g->caller, g->caller_env, &p->local[i], &v) || !rb_type(v, RB_T_PROC)) continue;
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
    (void)s;
    const rb_table *t = rb_is_heap(g->receiver) ? rb_header_of(g->receiver)->ivars : NULL;
    if (!t || !(t->h.flags & RB_TABLE_SHAPED) || !t->shape) return 0;
    const rb_shape *field = t->shape;
    while (field && field->name != name) field = field->parent;
    if (!field) return 0;
    g->plan.shape = t->shape->id;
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

static RB_JIT_COMPILER int call_analyze(rb_state *s, rb_jit_call_ir *g, unsigned node) {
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
            jit_local(s, g->caller, g->caller_env, &g->plan.local[j], &v) && rb_is_fixnum(v))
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
    if (!(code->flags & (C_BLOCK | C_PROC)) || (code->flags & C_ARGMAP) || call_node_for(g, code, 1) != 0)
        return 0;
    if (r->flags & RB_F_LIVE_OUTER) {
        g->caller = &s->current->frames[r->outer_frame];
    } else {
        g->caller = NULL;
        g->caller_env = r->env;
    }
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

static RB_JIT_COMPILER void jit_compile_call(rb_state *s, const rb_frame *r, rb_jit_site *site,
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
        align16(stats.size) <= RB_JIT_PAGE) {
        int keyed = 1;
        for (unsigned i = 0; i < g.plan.bodies; ++i)
            if (!jit_key(s, g.nodes[i].code, &g.plan.keys[i])) { keyed = 0; break; }
        if (keyed) {
            loop->weight = (uint8_t)g.count;
            if (!make_room(s, loop, stats.size, site->hits) ||
                !publish(s, loop, page_code, stats.size, 0, &g.plan, sizeof(g.plan))) {
                ++cache->denied;
            } else {
                loop->kind = RB_JIT_K_CALL;
                if (!g.plan.iterator) ++cache->call_compiled;
                if (g.plan.shape) {
                    ++cache->shapes;
                    mark_shape_used(s, g.plan.shape);
                }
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

/* Only idle polls may be crossed. Entering on a marking backedge would
 * merge its poll with the next allocation. A body could likewise cross the
 * caller's remaining instruction budget before returning to the VM. */
static inline int native_ready(const rb_state *s) {
    return !rb_gc_observed && s->gc.phase == RB_GC_IDLE && s->gc.debt < s->gc.threshold &&
        !(s->flags & (RB_STRESS | RB_BOOT)) && !rb_thread_has_interrupt(s) &&
        s->active_quick_epoch == s->lookup_epoch && s->lookup_epoch != UINT64_MAX &&
        s->next_identity <= UINT64_MAX - 512;
}

static inline int can_run(const rb_state *s, const rb_code *code) {
    return native_ready(s) && code->quick_epoch == s->lookup_epoch;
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
            t->shape != rb_shape_by_id(s, p->shape)) return 0;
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
            if (!jit_local(s, r, NULL, &local, &w->local[i])) return 0;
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
    _Static_assert(sizeof(run) == sizeof(loop->entry), "native entry address size");
    memcpy(&run, &loop->entry, sizeof(run));
    return run;
}

/* Speculate only into dead capacity above value_count. Every native call
 * checks the same frame and register space it would consume in the VM.
 * No helper, allocation, poll or Ruby callback runs before commit. */
static RB_NO_UBSAN_FN uint32_t execute_call(rb_state *s, const rb_frame *r, rb_jit_site *site,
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
    if (!loop->entry) {
        if (loop->versions >= RB_JIT_VERSIONS) return 0;
        jit_compile_call(s, r, site, loop, word);
        if (!loop->entry) {
            unsigned ordinal = word >> 24;
            if (loop->retry == UINT32_MAX && !s->jit_enabled) {
                if (ordinal<RB_JIT_SEND_HINTS) r->code->jit_rejected |= 1u<<ordinal;
                else if (ordinal<caller->ic_count) {
                    unsigned bit=ordinal-RB_JIT_SEND_HINTS;
                    rb_jit_call_tail(caller)[bit>>3] |= (uint8_t)(1u<<(bit&7u));
                }
            }
            return 0;
        }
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
    if (site->code != code || !(site->pc & RB_JIT_CALL) || !loop->entry ||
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
RB_NOINLINE RB_NO_UBSAN_FN uint32_t rb_jit_iter(rb_state *s, rb_frame *r, rb_cont *cont) {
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
    if (id == B_EACH || id == B_ARRAY_MAP || id == B_ENUM_FIND) {
        if (id == B_ENUM_FIND && cont->flags != 1) return 0;
        arr = (const rb_array *)rb_header_of(caller->self);
        if (cont->cursor >= arr->length) return 0;
        remaining = arr->length - cont->cursor - 1;
        kind = id == B_ARRAY_MAP ? ITER_MAP : id == B_ENUM_FIND ? ITER_FIND : ITER_ITEMS;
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
    const rb_frame *owner = (r->flags & RB_F_LIVE_OUTER) ? &f->frames[r->outer_frame] : NULL;
    rb_jit_site *site = probe(s, code, code == r->code ? RB_JIT_ITER : RB_JIT_YIELDED, 1);
    if (!site) return 0;
    site->hits = after(site->hits, N - 1);
    if (site->hits < CALL_HEAT) return 0;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    rb_jit_loop *loop = &cache->loops[site - cache->profile.sites];
    if (loop->retry == UINT32_MAX || site->hits < loop->retry) return 0;
    cache->clock += N;
    if (!loop->entry) {
        if (loop->versions >= RB_JIT_VERSIONS) return 0;
        jit_compile_call(s, r, site, loop, kind);
        if (!loop->entry) return 0;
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
        } else if (owner) slots[i] = local_slot(s, owner, local);
        else slots[i] = cell_slot(r->env, local->depth - 1u, local->slot);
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
        f->values[id == B_ENUM_FIND ? caller->base + caller->argc + 1u : caller->base] = f->values[r->base] = next;
        s->next_identity += N * p->frames_per_item;
        r->invocation = s->next_identity;
        if (r->flags & RB_F_LAMBDA)
            r->return_home.invocation = r->break_home.invocation = r->invocation;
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
        if (!jit_local(s, r, NULL, &c, &in->capture)) return 0;
    }
    if (o->shape) {
        if (!rb_type(r->self, RB_T_OBJECT)) return 0;
        rb_header *h = rb_header_of(r->self);
        rb_table *t = h->ivars;
        if (!t || !(t->h.flags & RB_TABLE_SHAPED) || t->shape != rb_shape_by_id(s, o->shape) ||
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
            in->shape[group++] = rb_shape_by_id(s, d->shape);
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

static inline int can_run_sf(const rb_state *s, const rb_code *code) {
    return native_ready(s) && (!code->quick_epoch || code->quick_epoch == s->lookup_epoch);
}

static RB_NO_UBSAN_FN uint64_t execute_safepoint(rb_state *s, const rb_frame *r, rb_jit_site *site,
                                  rb_jit_loop *loop, uint32_t start_ip);

/* Enter at a taken JUMP or a warm LOOP_ENTER. The VM counts that instruction.
 * Return packed steps and the next directory index, or zero to interpret. */
RB_NOINLINE RB_NO_UBSAN_FN uint64_t rb_jit_run(rb_state *s, const rb_frame *r, uint32_t header, int backedge) {
    const rb_code *code = r->code;
    rb_jit_site *site = probe(s, code, header, backedge);
    s->jit_trace = NULL;
    if (!site || site->hits < RB_JIT_HOT - RB_JIT_RECORD) return 0;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    rb_jit_loop *loop = &cache->loops[site - cache->profile.sites];
    cache->clock += (unsigned)backedge;
    if (loop->retry == UINT32_MAX) return 0;
    int candidate = !loop->entry || loop->misses == REBUILD;
    uint32_t threshold = loop->retry ? loop->retry : RB_JIT_HOT;
    if (site->hits < threshold && (backedge || !loop->entry || loop->misses >= MISS_LIMIT ||
                                  loop->kind == RB_JIT_K_SF_LOOP)) {
        if (candidate && threshold - site->hits <= RB_JIT_RECORD) {
            if (cache->recorded != site) {
                cache->recorded = site;
                cache->paths = (rb_jit_paths){0};
                if (loop->entry && loop->kind == RB_JIT_K_LOOP)
                    memcpy(&cache->paths, loop->meta, sizeof(cache->paths));
            }
            cache->trace_fuel = RB_JIT_INSNS;
            s->jit_trace = site;
        }
        return 0;
    }
    int is_sf = loop->entry && loop->kind == RB_JIT_K_SF_LOOP;
    if (!s->fast_alloc || !rb_direct_local(r) || r->cref != code->cref ||
        !(is_sf ? can_run_sf(s, code) : can_run(s, code))) return 0;

    if (RB_UNLIKELY(candidate)) {
        unsigned max_ver = loop->t2_state == T2_PENDING ? (RB_JIT_VERSIONS + 1u) : RB_JIT_VERSIONS;
        if (!backedge || loop->versions >= max_ver) return 0;
        if (is_sf) jit_compile_safepoint(s, r, site, loop, 1);
        else jit_compile_loop(s, r, site, loop);
        if (!loop->entry) return 0;
        loop->misses = 0;
    }
    if (r->handler != loop->handler || r->nslot < code->register_count) return 0;
    if (loop->kind == RB_JIT_K_SF_LOOP)
        return execute_safepoint(s, r, site, loop, header >> 2);

    const rb_jit_objects *objects = loop_info(loop);
    loop_inputs inputs;
    if ((objects->has_shapes || objects->capture || objects->array) &&
        !prepare_objects(s, r, header, objects, &inputs)) return 0;
    /* No reference into the VM survives the invocation. */
    typedef uint64_t (*native_loop)(rb_value *, loop_inputs *);
    native_loop run;
    _Static_assert(sizeof(run) == sizeof(loop->entry), "native entry address size");
    memcpy(&run, &loop->entry, sizeof(run));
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
#ifdef RB_JIT_DIAG
    if (cache->diag) {
        rb_jit_diag_site *ds = &cache->diag->sites[site - cache->profile.sites];
        ds->start_pc = header;
        ds->entries += slices;
        ds->trips += trips;
        ds->steps += steps;
        if (reason == RB_JIT_DONE) ++ds->finishes;
        else if (reason == RB_JIT_SIDE) { ++ds->side_exits; if (!trips) ++ds->zero_trip_exits; }
        else if (reason == RB_JIT_GUARD || reason == RB_JIT_MISMATCH || reason == RB_JIT_OVERFLOW) {
            ++ds->guard_exits;
            if (!trips) ++ds->zero_trip_exits;
        } else if (reason == RB_JIT_POLL) ++ds->poll_exits;
        if (reason != RB_JIT_DONE && reason != RB_JIT_POLL) {
            uint32_t eip = (header >> 2) + relative;
            ds->last_exit_pc = eip << 2;
            ds->last_exit_op = eip < (code->word_count >> 2) ? ((code->words[eip] & 255u) + 1u) : (OP_COUNT + 1u);
        }
    }
#endif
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
    return ((uint64_t)steps << 32) | ((header >> 2) + relative) |
           (reason == RB_JIT_POLL && rb_thread_has_interrupt(s) ? RB_JIT_RET_POLL : 0u);
}

/* ============================================================================
 * 5. Unified safepoint C helpers, analyzer, compiler and runtime runner
 * ============================================================================ */

static inline int sf_oom_or_defer(rb_jit_sf_ctx *ctx, rb_value saved_err) {
    rb_state *s = ctx->s;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (cache && cache->deferred_release) {
        rb_root_store(s, &s->pending_error, saved_err);
        return 0;
    }
    return -1;
}

static inline int sf_alloc_status(rb_state *s) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (RB_UNLIKELY(s->gc.phase != RB_GC_IDLE || s->gc.debt >= s->gc.threshold ||
                    (cache && cache->deferred_unmap) || rb_thread_has_interrupt(s)))
        return 2;
    return 1;
}

static int sf_const_str(rb_jit_sf_ctx *ctx, uint32_t kidx, rb_value *dst) {
    rb_state *s = ctx->s;
    rb_value saved = s->pending_error;
    ++ctx->helper_calls;
    rb_value v = rb_string_copy(s, (const rb_string *)rb_header_of(ctx->constants[kidx]));
    if (RB_UNLIKELY(v == RB_UNDEF)) return sf_oom_or_defer(ctx, saved);
    *dst = v;
    return sf_alloc_status(s);
}

static rb_value *sf_outer_slot(const rb_state *s, const rb_frame *r, uint32_t depth, uint32_t slot,
                               rb_upvalue **out_uv) {
    const rb_fiber *f = s->current;
    *out_uv = NULL;
    if (r->flags & RB_F_LIVE_OUTER) {
        const rb_frame *owner = (r->flags & RB_F_LIVE_OUTER) ? &f->frames[r->outer_frame] : NULL;
        uint32_t d = depth - 1u;
        while (d && (owner->flags & RB_F_LIVE_OUTER)) {
            owner = &f->frames[owner->outer_frame];
            --d;
        }
        if (!d) {
            if (rb_direct_local(owner)) return f->values + owner->base + slot;
            if (!owner->env || slot >= owner->env->nlocal || !owner->env->cells) return NULL;
            rb_upvalue *u = owner->env->cells[slot];
            if (!u) return f->values + owner->base + slot;
            *out_uv = u;
            return u->state == RB_UV_CLOSED ? &u->closed : &u->owner->values[u->slot];
        }
        rb_env *e = owner->env;
        if (owner->flags & RB_F_LAZY_ENV) --d;
        while (d-- && e) e = e->outer;
        if (!e || slot >= e->nlocal || !e->cells || !e->cells[slot]) return NULL;
        *out_uv = e->cells[slot];
        return (*out_uv)->state == RB_UV_CLOSED ? &(*out_uv)->closed
                                                : &(*out_uv)->owner->values[(*out_uv)->slot];
    }
    rb_env *e = r->env;
    uint32_t d = (r->flags & RB_F_LAZY_ENV) ? depth - 1u : depth;
    while (d-- && e) e = e->outer;
    if (!e || slot >= e->nlocal || !e->cells || !e->cells[slot]) return NULL;
    *out_uv = e->cells[slot];
    return (*out_uv)->state == RB_UV_CLOSED ? &(*out_uv)->closed
                                            : &(*out_uv)->owner->values[(*out_uv)->slot];
}

static int sf_get_outer(rb_jit_sf_ctx *ctx, uint32_t depth, uint32_t slot, rb_value *dst) {
    rb_upvalue *uv = NULL;
    ++ctx->helper_calls;
    rb_value *p = sf_outer_slot(ctx->s, ctx->r, depth, slot, &uv);
    if (RB_UNLIKELY(!p)) return 0;
    *dst = *p;
    return 1;
}

static int sf_set_outer(rb_jit_sf_ctx *ctx, uint32_t depth, uint32_t slot, rb_value val) {
    rb_state *s = ctx->s;
    rb_upvalue *uv = NULL;
    ++ctx->helper_calls;
    rb_value *p = sf_outer_slot(s, ctx->r, depth, slot, &uv);
    if (RB_UNLIKELY(!p)) return 0;
    if (uv && uv->state == RB_UV_CLOSED) {
        rb_gc_store_fast(s, &uv->h, &uv->closed, val);
    } else {
        *p = val;
        if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(val) || rb_is_symbol(val))))
            rb_gc_shade_value(s, val);
    }
    return 1;
}

static int sf_ivar_get(rb_jit_sf_ctx *ctx, uint32_t kidx, uint32_t check, rb_value *dst) {
    rb_state *s = ctx->s;
    const rb_code *code = ctx->code;
    rb_value self = ctx->self, name = ctx->constants[kidx], value;
    rb_table *table = rb_is_heap(self) ? rb_header_of(self)->ivars : NULL;
    ++ctx->helper_calls;
    if (RB_LIKELY(table && (table->h.flags & RB_TABLE_SHAPED))) {
        const rb_shape *shape = table->shape;
        if (RB_LIKELY(shape != NULL)) {
            rb_ivar_cache *ic = &s->ivar_cache[(code->site_base + kidx) & (RB_IVAR_CACHE_SIZE - 1)];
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
    *dst = check ? (value == RB_UNDEF ? RB_FALSE : RB_TRUE) : (value == RB_UNDEF ? RB_NIL : value);
    return 1;
}

static int sf_ivar_set(rb_jit_sf_ctx *ctx, uint32_t kidx, rb_value val) {
    rb_state *s = ctx->s;
#if RB_IVAR_SHAPES
    const rb_code *code = ctx->code;
#endif
    rb_value self = ctx->self, name = ctx->constants[kidx];
    ++ctx->helper_calls;
    if (RB_UNLIKELY(!rb_is_heap(self))) return 0;
    rb_header *owner = rb_header_of(self);
    if (RB_UNLIKELY((owner->flags & RB_OBJ_FROZEN) ||
                    owner->type == RB_T_BIGINT || owner->type == RB_T_FLOAT))
        return 0;
    rb_table *table = owner->ivars;
    if (table && (table->h.flags & RB_TABLE_PAIRS)) {
        rb_value *slot = rb_ivar_pair_hit(s, table, name);
        if (slot) {
            rb_gc_store_fast(s, &table->h, slot, val);
            ++table->mutation;
            return 1;
        }
    }
#if RB_IVAR_SHAPES
    if (RB_LIKELY(table && (table->h.flags & RB_TABLE_SHAPED))) {
        rb_shape *cur = table->shape;
        rb_ivar_set_cache *ic = &s->ivar_set_cache[(code->site_base + kidx) & (RB_IVAR_CACHE_SIZE - 1)];
        if (RB_LIKELY(ic->epoch == s->shape_epoch && ic->old_shape == cur && ic->name == name)) {
            rb_shape *ns = ic->new_shape;
            if (RB_UNLIKELY(ns != cur)) {
                if (RB_UNLIKELY(!rb_shape_fits(table, ic->slot))) goto slow_set;
                ++ns->references;
                if (cur) --cur->references;
                table->shape = ns;
                ctx->self_ivars = NULL;
                ++ctx->shape_writes;
                rb_gc_barrier_value_fast(s, &table->h, name);
            }
            rb_gc_store_fast(s, &table->h, rb_shape_slot(table, ic->slot), val);
            return 1;
        }
    }
slow_set:
#endif
    {
        rb_value saved = s->pending_error;
        uint64_t debt = s->gc.debt;
        rb_shape *old_shape = (table && (table->h.flags & RB_TABLE_SHAPED)) ? table->shape : NULL;
        rb_status st = rb_ivar_set(s, self, name, val);
        if (RB_UNLIKELY(st != RB_OK)) {
            if (st == RB_OOM) return sf_oom_or_defer(ctx, saved);
            rb_root_store(s, &s->pending_error, saved);
            return 0;
        }
        rb_table *after_tab = owner->ivars;
        if (!after_tab || !(after_tab->h.flags & RB_TABLE_SHAPED) || after_tab->shape != old_shape) {
            ctx->self_ivars = NULL;
            ++ctx->shape_writes;
        }
#if RB_IVAR_SHAPES
        if (table && after_tab == table && (table->h.flags & RB_TABLE_SHAPED) && table->shape) {
            rb_shape *ns = table->shape;
            uint32_t slot;
            if (ns != old_shape) slot = ns->slot;
            else {
                const rb_shape *cur = ns;
                while (cur && cur->name != name) cur = cur->parent;
                slot = cur ? cur->slot : RB_INLINE_FIELDS;
            }
            if (slot < RB_INLINE_FIELDS) {
                rb_ivar_set_cache *ic = &s->ivar_set_cache[(code->site_base + kidx) & (RB_IVAR_CACHE_SIZE - 1)];
                ic->old_shape = old_shape;
                ic->new_shape = ns;
                ic->name = name;
                ic->epoch = s->shape_epoch;
                ic->slot = slot;
            }
        }
#endif
        return s->gc.debt != debt ? sf_alloc_status(s) : 1;
    }
}

static rb_value sf_cached_constant(const rb_state *s, const rb_cref *cref, rb_value name) {
    uint32_t idx = (rb_symbol_index(name) ^ (uint32_t)((uintptr_t)cref >> 5)) &
                   (RB_CONST_CACHE_SIZE - 1);
    const rb_const_cache *cc = &s->const_cache[idx];
    if (s->gc.phase == RB_GC_SWEEP || cc->epoch != s->lookup_epoch ||
        cc->cref != cref || cc->name != name) return RB_UNDEF;
    return cc->value;
}

static int sf_const_get(rb_jit_sf_ctx *ctx, uint32_t kidx, rb_value *dst) {
    ++ctx->helper_calls;
    rb_value name = ctx->constants[kidx];
    rb_cref *cref = ctx->code->cref;
    rb_value value = sf_cached_constant(ctx->s, cref, name);
    if (RB_UNLIKELY(value == RB_UNDEF)) {
        /* Nested scopes can evict each other's direct-mapped entries on
         * every trip. The unqualified table walk cannot allocate or run
         * Ruby. Leave exceptions and autoload at the original VM PC. */
        if (ctx->s->gc.phase != RB_GC_IDLE) return 0;
        value = rb_lookup_constant(ctx->s, cref, name);
        if (value == RB_UNDEF || rb_type(value, RB_T_AUTOLOAD)) return 0;
    }
    *dst = value;
    return 1;
}

/* OP_KEY_DEFAULT tests presence. A caller can explicitly supply nil or
 * false and a previous default expression may have changed the local. */
static int sf_key_given(rb_jit_sf_ctx *ctx, uint32_t local) {
    rb_value kw = ctx->keywords;
    ++ctx->helper_calls;
    return rb_type(kw, RB_T_HASH) &&
        rb_hash_symbol_get((const rb_hash *)rb_header_of(kw), ctx->code->local_names[local]) != RB_UNDEF;
}

/* For disjoint classes immediately below Object a single walk answers
 * every arm of a case, including subclass and singleton-class instances.
 * Class objects use a different lookup rule in the interpreter. */
static const rb_class *sf_case_class(rb_jit_sf_ctx *ctx, rb_value value) {
    ++ctx->helper_calls;
    if (rb_type(value, RB_T_CLASS)) return NULL;
    const rb_class *root = (const rb_class *)rb_header_of(ctx->s->core[RB_CORE_OBJECT]);
    const rb_class *actual = rb_fast_lookup_class(ctx->s, value);
    while (actual && actual->superclass && actual->superclass != root)
        actual = actual->superclass;
    return actual;
}

static int sf_hash_new(rb_jit_sf_ctx *ctx, rb_value *dst) {
    rb_state *s = ctx->s;
    rb_value saved = s->pending_error;
    ++ctx->helper_calls;
    rb_value v = rb_hash_new(s);
    if (RB_UNLIKELY(v == RB_UNDEF)) return sf_oom_or_defer(ctx, saved);
    *dst = v;
    return sf_alloc_status(s);
}

static int sf_array_new(rb_jit_sf_ctx *ctx, const rb_value *src, uint32_t count, rb_value *dst) {
    rb_state *s = ctx->s;
    rb_value saved = s->pending_error;
    ++ctx->helper_calls;
    rb_array *v = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*v), RB_CORE_ARRAY);
    if (RB_UNLIKELY(!v)) return sf_oom_or_defer(ctx, saved);
    if (count) {
        v->items = rb_mem(s, NULL, 0, (size_t)count * sizeof(rb_value));
        if (RB_UNLIKELY(!v->items)) return sf_oom_or_defer(ctx, saved);
        v->capacity = v->length = count;
        for (uint32_t i = 0; i < count; ++i)
            rb_gc_store_fast(s, &v->h, &v->items[i], src[i]);
    }
    *dst = rb_heap_value(v);
    return sf_alloc_status(s);
}

static int sf_str_add(rb_jit_sf_ctx *ctx, rb_value recv, rb_value arg, uint32_t ordinal,
                      rb_value *dst) {
    rb_state *s = ctx->s;
    ++ctx->helper_calls;
    if (rb_is_fixnum(recv) && rb_is_fixnum(arg) && (rb_fast_flags(s) & RB_FAST_INT_ADD)) {
        int64_t sum;
        if (RB_LIKELY(!__builtin_add_overflow((int64_t)recv, (int64_t)arg - 1, &sum))) {
            *dst = (rb_value)sum;
            return 1;
        }
        return 0;
    }
    if (RB_UNLIKELY(!rb_is_heap(recv) || rb_header_of(recv)->klass != ctx->cls_string)) return 0;
    const rb_site *sp = &((const rb_site *)ctx->code->metadata)[ordinal];
    rb_value saved = s->pending_error;
    int ok = rb_string_add_quick(s, recv, arg, sp->flags, dst);
    if (RB_UNLIKELY(ok < 0)) return sf_oom_or_defer(ctx, saved);
    if (RB_UNLIKELY(!ok)) return 0;
    return ok == 2 ? sf_alloc_status(s) : 1;
}

static int sf_str_eq(rb_jit_sf_ctx *ctx, rb_value recv, rb_value other, rb_value *dst) {
    ++ctx->helper_calls;
    if (other == RB_NIL && (rb_fast_flags(ctx->s) & RB_FAST_NIL_CMP)) {
        *dst = (recv == RB_NIL) ? RB_TRUE : RB_FALSE;
        return 1;
    }
    if (RB_UNLIKELY(!rb_is_heap(recv) || rb_header_of(recv)->klass != ctx->cls_string ||
                    !rb_type(other, RB_T_STRING))) return 0;
    const rb_string *ls = (const rb_string *)rb_header_of(recv);
    const rb_string *rs = (const rb_string *)rb_header_of(other);
    if (RB_UNLIKELY(ls->length > 256u || rs->length > 256u)) return 0;
    *dst = rb_eql_string_fast(ls, rs) ? RB_TRUE : RB_FALSE;
    return 1;
}

static int sf_hash_get(rb_jit_sf_ctx *ctx, rb_value recv, rb_value key, rb_value *dst) {
    ++ctx->helper_calls;
    if (RB_UNLIKELY(!rb_is_heap(recv) || rb_header_of(recv)->klass != ctx->cls_hash)) return 0;
    return rb_hash_get_quick(ctx->s, (rb_hash *)rb_header_of(recv), key, dst) > 0 ? 1 : 0;
}

static int sf_hash_set(rb_jit_sf_ctx *ctx, rb_value recv, rb_value key, rb_value val,
                       rb_value *dst) {
    rb_state *s = ctx->s;
    ++ctx->helper_calls;
    if (RB_UNLIKELY(!rb_is_heap(recv) || rb_header_of(recv)->klass != ctx->cls_hash)) return 0;
    rb_value saved = s->pending_error;
    int ok = rb_hash_set_quick(s, (rb_hash *)rb_header_of(recv), key, val);
    if (RB_UNLIKELY(ok < 0)) return sf_oom_or_defer(ctx, saved);
    if (RB_UNLIKELY(!ok)) return 0;
    *dst = val;
    return ok == 2 ? sf_alloc_status(s) : 1;
}

static int sf_hash_key(rb_jit_sf_ctx *ctx, rb_value recv, rb_value key, rb_value *dst) {
    ++ctx->helper_calls;
    if (RB_UNLIKELY(!rb_is_heap(recv) || rb_header_of(recv)->klass != ctx->cls_hash)) return 0;
    rb_value found = RB_UNDEF;
    int ok = rb_hash_probe_quick(ctx->s, (rb_hash *)rb_header_of(recv), key, &found);
    if (RB_UNLIKELY(ok < 0)) return 0;
    if (ok) ctx->hash_cached_val = found;
    *dst = ok ? RB_TRUE : RB_FALSE;
    return 1;
}

static int sf_arr_set(rb_jit_sf_ctx *ctx, rb_value recv, rb_value idx, rb_value val,
                      rb_value *dst) {
    rb_state *s = ctx->s;
    ++ctx->helper_calls;
    if (RB_UNLIKELY(!rb_is_heap(recv))) return 0;
    rb_array *arr = (rb_array *)rb_header_of(recv);
    if (RB_UNLIKELY(arr->h.klass != ctx->cls_array || !rb_is_fixnum(idx) ||
                    (arr->h.flags & RB_OBJ_FROZEN) || arr->mutation == UINT64_MAX)) return 0;
    int64_t n = rb_fixnum_get(idx);
    if (RB_UNLIKELY((uint64_t)n >= arr->length)) {
        if (n >= 0 || n < -INT64_C(0x3fffffff)) return 0;
        n += arr->length;
        if ((uint64_t)n >= arr->length) return 0;
    }
    rb_gc_store_fast(s, &arr->h, &arr->items[n], val);
    ++arr->mutation;
    *dst = val;
    return 1;
}

static int sf_arr_push(rb_jit_sf_ctx *ctx, rb_value recv, const rb_value *args, uint32_t argc,
                       rb_value *dst) {
    rb_state *s = ctx->s;
    ++ctx->helper_calls;
    if (RB_UNLIKELY(!rb_is_heap(recv))) return 0;
    rb_array *arr = (rb_array *)rb_header_of(recv);
    if (RB_UNLIKELY(arr->h.klass != ctx->cls_array || (arr->h.flags & RB_OBJ_FROZEN) ||
                    arr->mutation == UINT64_MAX)) return 0;
    int grew = 0;
    if (RB_UNLIKELY(argc > arr->capacity - arr->length)) {
        if (RB_UNLIKELY(argc > UINT32_MAX - arr->length ||
                        s->next_identity + ctx->identities >= UINT64_MAX))
            return 0;
        rb_value saved = s->pending_error;
        rb_status st = rb_array_reserve(s, arr, arr->length + argc);
        if (RB_UNLIKELY(st != RB_OK)) {
            if (st == RB_OOM) return sf_oom_or_defer(ctx, saved);
            rb_root_store(s, &s->pending_error, saved);
            return 0;
        }
        /* Match L_q_arr_push fallback -> finish_leaf, which consumes 1 serial. */
        ++ctx->identities;
        grew = 1;
    }
    for (uint32_t i = 0; i < argc; ++i)
        rb_gc_store_fast(s, &arr->h, &arr->items[arr->length + i], args[i]);
    arr->length += argc;
    ++arr->mutation;
    *dst = recv;
    return grew ? sf_alloc_status(s) : 1;
}

static int sf_arr_pop(rb_jit_sf_ctx *ctx, rb_value recv, rb_value *dst) {
    ++ctx->helper_calls;
    if (RB_UNLIKELY(!rb_is_heap(recv))) return 0;
    rb_array *arr = (rb_array *)rb_header_of(recv);
    if (RB_UNLIKELY(arr->h.klass != ctx->cls_array || (arr->h.flags & RB_OBJ_FROZEN) ||
                    arr->mutation == UINT64_MAX)) return 0;
    rb_value val = RB_NIL;
    if (RB_LIKELY(arr->length != 0)) {
        val = arr->items[--arr->length];
        arr->items[arr->length] = RB_NIL;
        ++arr->mutation;
    }
    *dst = val;
    return 1;
}

static inline int sf_shape_has_prefix(const rb_shape *sh, const rb_shape *need) {
    if (!sh || !need) return 0;
    if (sh == need) return 1;
    if (sh->slot <= need->slot) return 0;
    do { sh = sh->parent; } while (sh && sh->slot > need->slot);
    return sh == need;
}

static int sf_call_ruby(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t packed, rb_value *dst);

static int sf_class_new(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t packed, rb_value *dst) {
    rb_state *s = ctx->s;
    const rb_code *ccode = ctx->code;
    rb_fiber *f = s->current;
    uint32_t ordinal = packed & 255u;
    ++ctx->helper_calls;
    if (RB_UNLIKELY(s->gc.phase != RB_GC_IDLE || ccode->ic_epoch != s->quick_epoch ||
                    ordinal >= ccode->ic_count)) return 0;
    const rb_site_ic *ic = &ccode->ics[ordinal];
    if (RB_UNLIKELY(!ic->klass || recv != rb_heap_value(ic->klass))) goto try_native_new;
    const rb_site *sp = &((const rb_site *)ccode->metadata)[ordinal];
    rb_code *target = ic->target;
    if (RB_UNLIKELY(!target || !target->init_regs || target->handler_count ||
                    (target->flags & C_WORD_MASK) != C_COMPACT ||
                    !(target->h.flags & RB_CODE_SEALED) ||
                    !(target->h.flags & RB_CODE_SIMPLE_PARAMETERS) ||
                    target->simple_arity != sp->argc || sp->argc > 8 ||
                    target->register_count > 24)) goto try_native_new;
    if (RB_UNLIKELY(s->next_identity + ctx->identities > UINT64_MAX - 2 ||
                    f->frame_count >= f->frame_capacity ||
                    target->register_count + 3u > f->value_capacity - f->value_count))
        return 0;
    uint32_t start = target->seed_count ? (target->seed_pc >> 2) : 0u;
    uint32_t end = target->word_count >> 2, dsteps = 0;
    if (!(target->flags & C_DECOMPOSE)) {
        while (start < end && (target->words[start] & 255u) == OP_DEFAULT) {
            uint32_t next_ip = (target->words[start] >> 16) & 255u;
            if (next_ip <= start || next_ip >= end) return 0;
            start = next_ip;
            ++dsteps;
        }
    }
    uint32_t n = end - start;
    uint32_t nreg = target->register_count;
    uint8_t slots[32];
    if (RB_UNLIKELY(!n || n > sizeof(slots))) goto try_native_new;

    /* The VM polls between allocation and initialize, and after each
     * allocating instruction inside it. Prove the complete allocation cost
     * before creating anything. A missing transition may allocate a shape
     * chunk or grow an ivar table, so leave the whole send to the VM. */
    int in_place = (target->h.flags & RB_CODE_INITIAL_IVAR) && s->shape_chunk_count;
    size_t bytes = in_place ? target->instance_bytes : sizeof(rb_header);
    rb_shape *shape = NULL;
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t w = target->words[start + k], op = w & 255u;
        uint32_t a, b, c;
        if (op >= RB_I_PAIR) goto try_native_new;
        if (op >= RB_I_AD) { op -= RB_I_AD; a = (w >> 8) & 255u; b = w >> 16; c = 0; }
        else { a = (w >> 8) & 255u; b = (w >> 16) & 255u; c = w >> 24; }
        switch (op) {
        case OP_GET: if (b || a >= nreg || c >= nreg) goto try_native_new; break;
        case OP_MOVE: if (a >= nreg || b >= nreg) goto try_native_new; break;
        case OP_SELF: if (a >= nreg) goto try_native_new; break;
        case OP_CONST:
            if (a >= nreg || b >= target->constant_count) goto try_native_new;
            if (rb_type(target->constants[b], RB_T_STRING) &&
                !(rb_header_of(target->constants[b])->flags & RB_OBJ_FROZEN)) goto try_native_new;
            break;
        case OP_HASH:
            if (a >= nreg || b || c) goto try_native_new;
            bytes += sizeof(rb_hash);
            break;
        case OP_IVAR_SET: {
            if (!in_place || a >= nreg || b >= target->constant_count) goto try_native_new;
            const rb_ivar_set_cache *set =
                &s->ivar_set_cache[(target->site_base + b) & (RB_IVAR_CACHE_SIZE - 1)];
            if (set->epoch != s->shape_epoch || set->old_shape != shape ||
                set->name != target->constants[b] || !set->new_shape ||
                set->slot >= RB_INLINE_FIELDS || target->instance_bytes <
                offsetof(rb_table, shaped_values) + (set->slot + 1u) * sizeof(rb_value))
                goto try_native_new;
            slots[k] = (uint8_t)set->slot;
            shape = set->new_shape;
            break;
        }
        case OP_FINISH: if (k + 1 != n) goto try_native_new; break;
        default: goto try_native_new;
        }
    }
    if (RB_UNLIKELY(bytes >= s->gc.threshold - s->gc.debt ||
                    bytes > s->heap_limit || s->gc.allocated_bytes > s->heap_limit - bytes))
        return 0;
    rb_value saved = s->pending_error;
    rb_header *object;
    if (in_place) {
        rb_table *table = (rb_table *)rb_object_alloc(s, RB_T_OBJECT, target->instance_bytes,
                                                      sizeof(rb_header), RB_CORE_COUNT);
        if (RB_UNLIKELY(!table)) return sf_oom_or_defer(ctx, saved);
        table->shape = NULL;
        object = &table->h;
        object->flags |= RB_TABLE_SHAPED;
        object->ivars = table;
    } else {
        object = rb_object_new(s, RB_T_OBJECT, sizeof(*object), RB_CORE_COUNT);
        if (RB_UNLIKELY(!object)) return sf_oom_or_defer(ctx, saved);
    }
    rb_gc_link_fast(s, object, &ic->klass->h);
    object->klass = ic->klass;
    rb_value obj_val = rb_heap_value(object);
    rb_value lr[24];
    const rb_value *caller_args = ctx->regs + sp->args;
    for (uint32_t j = 0; j < sp->argc; ++j) lr[j] = caller_args[j];
    for (uint32_t j = sp->argc; j < nreg; ++j) lr[j] = target->init_regs[j];
    if (target->seed_count && target->seed_self) lr[target->seed_self - 1] = obj_val;
    for (uint32_t k = 0; k + 1 < n; ++k) {
        uint32_t w = target->words[start + k], op = w & 255u;
        uint32_t a, b, c;
        if (op >= RB_I_AD) { op -= RB_I_AD; a = (w >> 8) & 255u; b = w >> 16; c = 0; }
        else { a = (w >> 8) & 255u; b = (w >> 16) & 255u; c = w >> 24; }
        switch (op) {
        case OP_GET: lr[a] = lr[c]; break;
        case OP_MOVE: lr[a] = lr[b]; break;
        case OP_SELF: lr[a] = obj_val; break;
        case OP_CONST: lr[a] = target->constants[b]; break;
        case OP_HASH: {
            rb_value hv = rb_hash_new(s);
            if (RB_UNLIKELY(hv == RB_UNDEF)) return sf_oom_or_defer(ctx, saved);
            lr[a] = hv;
            break;
        }
        case OP_IVAR_SET:
            rb_gc_store_fast(s, object, rb_shape_slot(object->ivars, slots[k]), lr[a]);
            break;
        }
    }
    /* The object cannot escape or be scanned during initialization. Only
     * its final shape acquires an owner, even for repeated writes. */
    if (shape) {
        ++shape->references;
        object->ivars->shape = shape;
    }
    *dst = obj_val;
    ctx->identities += 2;
    ctx->extra_steps += n + dsteps;
    if (s->jit_enabled) rb_jit_record(s, target, RB_JIT_ENTRY);
    return sf_alloc_status(s);
try_native_new:
#if RB_JIT_ORM_OPS
    if (rb_type(recv, RB_T_CLASS)) {
        --ctx->helper_calls;
        return sf_call_ruby(ctx, recv, (packed & 0xffffffu) | ((uint32_t)SF_CALL_NEW << 24), dst);
    }
#endif
    return 0;
}

static int sf_flt_op(rb_jit_sf_ctx *ctx, uint32_t op, rb_value left, rb_value right,
                     rb_value *dst) {
    ++ctx->helper_calls;
    if (op == RB_Q_INT_TOF) {
        if (RB_UNLIKELY(!rb_is_fixnum(left))) return 0;
        int64_t n = rb_fixnum_get(left);
        if (RB_UNLIKELY(n < -INT64_C(9007199254740992) || n > INT64_C(9007199254740992))) return 0;
        double d = (double)n;
        uint64_t bits; rb_value val;
        memcpy(&bits, &d, 8);
        if (RB_UNLIKELY(!rb_try_flonum_bits(bits, &val))) return 0;
        *dst = val;
        return 1;
    }
    if (RB_UNLIKELY(!rb_is_flonum(left))) return 0;
    if (op == RB_Q_FLT_ABS) {
        uint64_t bits = rb_flonum_bits(left) & ~RB_SIGN;
        rb_value val;
        if (RB_UNLIKELY(!rb_try_flonum_bits(bits, &val))) return 0;
        *dst = val;
        return 1;
    }
    if (op == RB_Q_FLT_TOI) {
        uint64_t bits = rb_flonum_bits(left);
        if (RB_UNLIKELY(((bits >> 52) & 0x7ffu) >= 1023u + 62u)) return 0;
        double d;
        memcpy(&d, &bits, 8);
        *dst = rb_fixnum((int64_t)d);
        return 1;
    }
    uint64_t xb = rb_flonum_bits(left), zb;
    double x, y, z; rb_value val;
    memcpy(&x, &xb, 8);
    if (rb_is_flonum(right)) {
        uint64_t yb = rb_flonum_bits(right);
        memcpy(&y, &yb, 8);
    } else {
        if (!rb_is_fixnum(right)) return 0;
        int64_t n = rb_fixnum_get(right);
        if (n < -INT64_C(9007199254740992) || n > INT64_C(9007199254740992)) return 0;
        y = (double)n;
    }
    z = op == RB_Q_FLT_ADD ? x + y : op == RB_Q_FLT_SUB ? x - y : x * y;
    memcpy(&zb, &z, 8);
    if (RB_UNLIKELY(!rb_try_flonum_bits(zb, &val))) return 0;
    /* The mixed case takes the ordinary builtin send in the VM. */
    if (rb_is_fixnum(right)) ++ctx->builtin_sends;
    *dst = val;
    return 1;
}

static inline uint32_t sf_tail_budget(const rb_state *s, const rb_fiber *f,
                                      const rb_jit_sf_ctx *ctx, uint32_t nslot) {
    if (ctx->tail_depth || s->heap_limit != SIZE_MAX || rb_gc_observed || (s->flags & RB_STRESS))
        return 0;
    uint32_t rf = f->frame_capacity > f->frame_count + ctx->depth + 1u
        ? f->frame_capacity - (f->frame_count + ctx->depth + 1u) : 0;
    uint32_t avail = f->value_capacity > f->value_count ? f->value_capacity - f->value_count : 0;
    uint32_t rv = avail >= (nslot << 4) ? RB_JIT_SF_MAX_TAIL : (nslot ? avail / nslot : 0);
    uint32_t ru = RB_JIT_SF_MAX_DEPTH > ctx->depth + 1u
        ? RB_JIT_SF_MAX_DEPTH - (ctx->depth + 1u) : 0;
    uint32_t m = rf < rv ? rf : rv;
    if (ru < m) m = ru;
    return m < RB_JIT_SF_MAX_TAIL ? m : RB_JIT_SF_MAX_TAIL;
}

static void sf_fill_tail_regs(rb_value *dst, const rb_code *code, const rb_jit_sf_tail *t, uint32_t argc) {
    uint32_t nslot = code->register_count;
    memcpy(dst, code->init_regs, (size_t)nslot * sizeof(rb_value));
    if (argc >= 1) dst[0] = t->arg0;
    if (argc >= 2) dst[1] = t->arg1;
    if (code->seed_self) dst[code->seed_self - 1u] = t->self;
}

/* Materialize in-place self-tail hops onto ctx->unwind[] in exact chronological order.
 * Returns the outer (hop-0) relative PC after the tail call for frame 0. */
static RB_NOINLINE uint32_t sf_unwind_tail(rb_jit_sf_ctx *ctx, rb_code *code, rb_method *body,
                                           rb_ancestor *origin, uint32_t base, uint32_t crel,
                                           uint32_t creason, uint64_t id_base, uint64_t outer_inv,
                                           uint32_t caller_dst, uint16_t call_flags,
                                           rb_value final_self, int is_top) {
    rb_fiber *f = ctx->f;
    uint32_t td = ctx->tail_depth;
    ctx->tail_depth = 0;
    uint32_t ti = ctx->tail_info & 255u;
    uint32_t tdst = (ctx->tail_info >> 8) & 255u;
    uint32_t targc = (ctx->tail_info >> 16) & 255u;
    assert(!ctx->unwind_len);
    uint32_t cstart = code->seed_pc >> 2;
    uint32_t nslot = code->register_count;
    uint32_t stack_start = f->value_count;
    f->value_count = stack_start + td * nslot;
    uint32_t inner_base = stack_start + (td - 1u) * nslot;
    memcpy(f->values + inner_base, f->values + base, (size_t)nslot * sizeof(rb_value));
    if (!ctx->unwind_len) ctx->unwind_reason = (uint16_t)creason;

    /* Push innermost frame first (execute_safepoint pops ctx->unwind[] in reverse),
     * while assigning strictly increasing register bases from outer to inner. */
    rb_jit_sf_unwind *u = &ctx->unwind[ctx->unwind_len++];
    *u = (rb_jit_sf_unwind){
        code, body, origin, final_self, RB_UNDEF, inner_base, (cstart + crel) << 2,
        tdst, (uint16_t)targc, 0, 0, 0, id_base + ctx->tail[td - 1u].inv
    };
    for (uint32_t k = td - 1u; k > 0; --k) {
        uint32_t mid_base = stack_start + (k - 1u) * nslot;
        sf_fill_tail_regs(f->values + mid_base, code, &ctx->tail[k], targc);
        u = &ctx->unwind[ctx->unwind_len++];
        *u = (rb_jit_sf_unwind){
            code, body, origin, ctx->tail[k].self, RB_UNDEF, mid_base, (cstart + ti + 1u) << 2,
            tdst, (uint16_t)targc, 0, 0, 0, id_base + ctx->tail[k - 1u].inv
        };
    }
    sf_fill_tail_regs(f->values + base, code, &ctx->tail[0], targc);
    if (!is_top) {
        u = &ctx->unwind[ctx->unwind_len++];
        *u = (rb_jit_sf_unwind){
            code, body, origin, ctx->tail[0].self, RB_UNDEF, base, (cstart + ti + 1u) << 2,
            caller_dst, (uint16_t)targc, call_flags, 0, 0, outer_inv
        };
    }
    return ti + 1u;
}

/* Cold unwind recorder for nested native-to-native calls that exit early. */
static RB_NOINLINE int sf_call_unwind(rb_jit_sf_ctx *ctx, rb_code *target,
                                      rb_method *body, rb_ancestor *origin,
                                      rb_value recv, rb_value final_self, rb_value kw_val,
                                      rb_value *dst, rb_value *saved_regs, uint32_t callee_base,
                                      uint16_t argc, uint16_t call_flags, uint16_t frame_flags,
                                      uint64_t inv, uint64_t res) {
    rb_jit_cache *cache = (rb_jit_cache *)ctx->s->jit;
    uint32_t csteps = (uint32_t)(res >> 32) & 0xffffu;
    uint32_t creason = (uint32_t)(res >> 16) & 0xffffu;
    uint32_t crel = (uint32_t)res & 0xffffu;
    ctx->call_steps += csteps;
    if (!ctx->unwind_len) {
        ctx->unwind_reason = (uint16_t)creason;
        ++cache->body_hits;
        if (creason == RB_JIT_SIDE) { ++cache->body_side_exits; ++cache->side_exits; }
        else if (creason == RB_JIT_POLL) ++cache->body_polls;
        else if (creason == RB_JIT_GUARD) ++cache->guards;
    }
    if (RB_UNLIKELY(ctx->tail_depth)) {
        uint64_t id_base = ctx->s->next_identity + ctx->reader_hits + ctx->builtin_sends;
        sf_unwind_tail(ctx, target, body, origin, callee_base, crel, creason, id_base, inv,
                       (uint32_t)(dst - saved_regs), call_flags, final_self, 0);
        return 2;
    }
    rb_jit_sf_unwind *u = &ctx->unwind[ctx->unwind_len++];
    u->code = target;
    u->body = body;
    u->origin = origin;
    u->self = recv;
    u->keywords = kw_val;
    u->base = callee_base;
    u->pc = ((uint32_t)(target->seed_pc >> 2) + crel) << 2;
    u->caller_dst = (uint32_t)(dst - saved_regs);
    u->argc = argc;
    u->call_flags = call_flags;
    u->frame_flags = frame_flags;
    u->pad = 0;
    u->invocation = inv;
    return 2;
}

static inline uint32_t sf_edge_set(const rb_code *caller, const rb_class *klass, uint32_t packed) {
    uint32_t h = (uint32_t)((uintptr_t)caller >> 5) ^ packed ^ (klass->cache_id * 37u);
    h = (h ^ (h >> 9)) * 0x9e3779b1u;
    return (h >> 22) & (RB_JIT_SF_EDGES - 2u);
}

static inline int sf_bind_kw(rb_code *target, rb_value *callee_regs,
                             rb_value kw_val, uint32_t pos_argc) {
    uint16_t desc = target->simple_arity;
    uint32_t pre = desc & 15u, kw_count = (desc >> 4) & 15u, keyreq = (desc >> 8) & 15u;
    if (RB_UNLIKELY(!(desc & RB_SIMPLE_KW_FLAG) || ((desc >> 12) & 1u) ||
                    pos_argc != pre || kw_count > 4u))
        return 0;
    const rb_hash *kw = NULL;
    if (kw_val != RB_UNDEF && kw_val != RB_NIL) {
        if (RB_UNLIKELY(!rb_type(kw_val, RB_T_HASH))) return 0;
        kw = (const rb_hash *)rb_header_of(kw_val);
    }
    uint32_t live = kw ? rb_hash_live(kw) : 0u, found = 0u;
    uint32_t kw_locals[4];
    rb_value kw_vals[4];
    for (uint32_t i = 0; i < kw_count; ++i) {
        rb_parameter p = rb_parameter_at(target, pre + i);
        rb_value v = rb_hash_symbol_get(kw, target->local_names[p.local]);
        if (RB_UNLIKELY(v == RB_UNDEF && i < keyreq)) return 0;
        kw_vals[i] = v;
        kw_locals[i] = p.local;
        if (v != RB_UNDEF) ++found;
    }
    if (RB_UNLIKELY(live != found)) return 0;
    for (uint32_t i = 0; i < kw_count; ++i)
        if (kw_vals[i] != RB_UNDEF) callee_regs[kw_locals[i]] = kw_vals[i];
    return 1;
}

static RB_NOINLINE int sf_edges_alloc(rb_state *s, rb_jit_cache *cache) {
    size_t ebytes = sizeof(rb_jit_sf_edge) * RB_JIT_SF_EDGES;
    rb_value saved = s->pending_error;
    uint64_t debt = s->gc.debt;
    rb_jit_sf_edge *mem = (rb_jit_sf_edge *)rb_mem(s, NULL, 0, ebytes);
    s->gc.debt = debt;
    if (RB_UNLIKELY(!mem)) {
        rb_root_store(s, &s->pending_error, saved);
        return 0;
    }
    memset(mem, 0, ebytes);
    cache->sf_edges = mem;
    cache->sf_ctx.sf_edges = mem;
    cache->meta_bytes += (uint32_t)ebytes;
    return 1;
}

static uint32_t sf_edge_pick(rb_jit_cache *cache, uint32_t set) {
    if (!cache->sf_edges[set].caller) return set;
    if (!cache->sf_edges[set + 1u].caller) return set + 1u;
    return set + ((++cache->clock) & 1u);
}

/* Cold edge-cache fill, polymorphic lookup (plain, keywords, super, Class#new),
 * 1-ivar/constant fast getters, and callee promotion. Returns 0 on decline,
 * 1 when an sf_edges slot was populated, or 2 when completed inline. */
static RB_NOINLINE int sf_call_slow(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t packed,
                                    rb_value *dst, uint32_t eset, uint32_t *out_idx,
                                    const rb_call_cache *dynamic) {
    rb_state *s = ctx->s;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    const rb_code *ccode = ctx->code;
    if (RB_UNLIKELY(s->heap_limit != SIZE_MAX || rb_gc_observed ||
                    s->gc.phase != RB_GC_IDLE || s->gc.debt >= s->gc.threshold))
        return 0;
    uint32_t ordinal = packed & 255u;
    uint32_t send_ip = (packed >> 8) & 0xffffu;
    uint32_t call_kind = packed >> 24;
    uint32_t nmeta = ccode->metadata_bytes / (uint32_t)sizeof(rb_site);
    if (RB_UNLIKELY(ordinal >= nmeta)) return 0;
    const rb_site *sp = &((const rb_site *)ccode->metadata)[ordinal];
    rb_header *rh = rb_header_of(recv);
    int is_cls = rh->type == RB_T_CLASS;
    rb_class *klass = is_cls ? (rb_class *)rh : rh->klass;
    int has_kw = (sp->flags & RB_ARGS_KEYWORDS) != 0;
    uint32_t pos_argc = sp->argc - (uint32_t)has_kw;
    rb_method *body = NULL;
    rb_ancestor *origin = NULL;
    const rb_ancestor *caller_origin = NULL;
    uint8_t unwind_flags = (uint8_t)(sp->flags & 0x7fu);
    uint8_t edge_kind = SF_EDGE_PLAIN;
    int is_new = (call_kind == SF_CALL_NEW) || (call_kind == SF_CALL_KW && is_cls);

    if (dynamic) {
        body = dynamic->body;
        origin = dynamic->origin;
        pos_argc = body->code->simple_arity;
        unwind_flags = 4u;
    } else if (is_new) {
#if !RB_JIT_ORM_OPS
        return 0;
#else
        if (!is_cls || !(klass->flags & RB_PLAIN_INSTANCES) ||
            (sp->flags & ~(1u | RB_ARGS_KEYWORDS | RB_CALL_LITERAL)) ||
            sp->argc > 5 || sp->args > 255u || sp->selector >= ccode->constant_count)
            return 0;
        rb_class *mcls = rb_lookup_class(s, recv);
        rb_ancestor *norg = mcls ? mcls->lookup_head : NULL;
        rb_method *nentry = norg ? rb_lookup_chain(&norg, ccode->constants[sp->selector]) : NULL;
        rb_method *nbody = rb_method_body(nentry, &norg);
        if (!nbody || nbody->code || nbody->builtin_id != B_NEW ||
            (nentry->visibility && !(nentry->visibility == 1 && (sp->flags & 1u))))
            return 0;
        rb_init_cache *init = &s->init_cache[klass->cache_id & (RB_INIT_CACHE_SIZE - 1)];
        if (init->epoch == s->lookup_epoch && init->klass == klass) {
            body = init->method;
            origin = init->origin;
        } else {
            rb_value sel = s->core[RB_CORE_INITIALIZE_SELECTOR];
            if (!rb_is_symbol(sel)) return 0;
            origin = klass->lookup_head;
            rb_method *ientry = rb_lookup_chain(&origin, sel);
            body = rb_method_body(ientry, &origin);
            klass->flags |= RB_CLASS_CACHED;
            init->klass = klass;
            init->method = body;
            init->origin = origin;
            init->epoch = s->lookup_epoch;
        }
        if (!body) return 0;
        if (!body->code) {
            if (body->builtin_id != B_INITIALIZE || sp->argc || has_kw) return 0;
            if (RB_UNLIKELY(!cache->sf_edges && !sf_edges_alloc(s, cache))) return 0;
            uint32_t eidx = sf_edge_pick(cache, eset);
            rb_jit_sf_edge *e = &cache->sf_edges[eidx];
            *out_idx = eidx;
            *e = (rb_jit_sf_edge){0};
            e->caller = ccode;
            e->klass = klass;
            e->body = body;
            e->origin = origin;
            e->packed = packed;
            e->edge_kind = SF_EDGE_NEW_EMPTY;
            cache->sf_edges_used = 1;
            return 1;
        }
        edge_kind = SF_EDGE_NEW_NATIVE;
        unwind_flags = 4u;
#endif
    } else if (call_kind == SF_CALL_SUPER) {
#if !RB_JIT_ORM_OPS
        return 0;
#else
        if (is_cls || !ctx->cur_method || !ctx->cur_origin ||
            (sp->flags & ~RB_ARGS_KEYWORDS) != RB_META_SUPER ||
            sp->argc > 5 || sp->args > 255u)
            return 0;
        rb_request q = {0};
        rb_method *entry = NULL;
        q.selector = ctx->cur_method->selector;
        q.lookup_origin = ctx->cur_origin;
        q.call_flags = RB_CALL_SUPER | 4u;
        body = rb_call_lookup(s, klass, &q, &entry, &origin);
        if (!body || !body->code) return 0;
        caller_origin = ctx->cur_origin;
        unwind_flags = (uint8_t)(RB_CALL_SUPER | 4u);
#endif
    } else {
        if (is_cls || sp->argc > 5 || sp->args > 255u) return 0;
        if (call_kind == SF_CALL_PLAIN) {
            if (RB_UNLIKELY(ccode->ic_epoch != s->quick_epoch || ordinal >= ccode->ic_count)) return 0;
            const rb_site_ic *ic = &ccode->ics[ordinal];
            if (RB_LIKELY(ic->klass == klass)) {
                body = ic->body;
                origin = ic->origin;
            }
        }
        if (!body) {
            uint32_t send_pc = send_ip << 2;
            uint32_t lflags = (sp->flags & ~RB_ARGS_KEYWORDS) | RB_CACHE_SITE;
            uint32_t index = rb_receiver_index(s, ccode, send_pc, ordinal, klass);
            const rb_call_cache *cc = &s->call_cache[index];
            if (cc->epoch != s->lookup_epoch || cc->klass != klass || cc->code != ccode ||
                cc->pc != send_pc || cc->call_flags != lflags || cc->cref != ccode->cref) {
#if RB_CALL_CACHE_SIZE > 1
                cc = &s->call_cache[index ^ RB_CACHE_OTHER];
                if (cc->epoch != s->lookup_epoch || cc->klass != klass || cc->code != ccode ||
                    cc->pc != send_pc || cc->call_flags != lflags || cc->cref != ccode->cref)
                    cc = NULL;
#else
                cc = NULL;
#endif
            }
            if (cc) {
                if (!cc->body || !cc->body->code ||
                    (cc->entry->visibility && !(cc->entry->visibility == 1 && (sp->flags & 1u))))
                    return 0;
                body = cc->body;
                origin = cc->origin;
            } else {
#if RB_JIT_ORM_OPS
                if (sp->selector >= ccode->constant_count) return 0;
                origin = klass->lookup_head;
                rb_method *entry = origin ? rb_lookup_chain(&origin, ccode->constants[sp->selector]) : NULL;
                body = rb_method_body(entry, &origin);
                if (!body || !body->code ||
                    (entry->visibility && !(entry->visibility == 1 && (sp->flags & 1u))))
                    return 0;
#else
                return 0;
#endif
            }
        }
    }

    rb_code *target = body->code;
    if (RB_UNLIKELY(!target || !(target->flags & C_METHOD)))
        return 0;
    int kw_target = 0;
    if (target->h.flags & RB_CODE_SIMPLE_PARAMETERS) {
        if ((target->flags & C_ARGMAP) || has_kw || call_kind == SF_CALL_KW ||
            target->simple_arity != pos_argc || pos_argc > 4u)
            return 0;
    } else {
#if RB_JIT_ORM_OPS
        uint16_t desc = target->simple_arity;
        if (!(desc & RB_SIMPLE_KW_FLAG) || ((desc >> 12) & 1u) ||
            pos_argc != (desc & 15u) || pos_argc > 4u || ((desc >> 4) & 15u) > 4u)
            return 0;
        kw_target = 1;
#else
        return 0;
#endif
    }
    uint32_t nslot = target->register_count;
    rb_fiber *f = s->current;
    if (RB_UNLIKELY(f->frame_count + ctx->depth + 1u >= f->frame_capacity ||
                    nslot + 4u > f->value_capacity - f->value_count))
        return 0;

    const rb_shape *reader_shape = NULL;
    uint8_t reader_slot = 0;
    /* Seeding can leave only FINISH. Read the same initialized temporary
     * as a fresh simple frame, never an argument or a captured local. */
    if (!is_new && !kw_target && target->init_regs &&
        target->word_count == (uint32_t)target->seed_pc + 4u &&
        (target->flags & C_WORD_MASK) == C_COMPACT && (target->h.flags & RB_CODE_SEALED)) {
        uint32_t word = target->words[target->seed_pc >> 2], slot = word >> 8;
        if ((word & 255u) == OP_FINISH && slot >= target->local_count && slot < nslot) {
            reader_slot = (uint8_t)slot;
            edge_kind = SF_EDGE_SEED;
            *dst = slot + 1u == target->seed_self ? recv : target->init_regs[slot];
        }
    }
    /* Fast paths for 2-word plain methods: 1-ivar getter and constant return (e.g. singleton bonus). */
    if (!is_new && !kw_target && target->word_count == (uint32_t)target->seed_pc + 8u &&
        (target->flags & C_WORD_MASK) == C_COMPACT && (target->h.flags & RB_CODE_SEALED)) {
        uint32_t ip0 = target->seed_pc >> 2;
        uint32_t w0 = target->words[ip0], w1 = target->words[ip0 + 1];
        uint32_t op0 = w0 & 255u;
        if (op0 == OP_IVAR_GET && !(w0 >> 24) &&
            (w1 & 255u) == OP_FINISH && ((w0 >> 8) & 255u) == ((w1 >> 8) & 255u)) {
            rb_table *tab = rh->ivars;
            if (RB_LIKELY(tab && (tab->h.flags & RB_TABLE_SHAPED) && tab->shape)) {
                uint32_t kidx = (w0 >> 16) & 255u;
                rb_value name = target->constants[kidx];
                const rb_shape *shape = tab->shape;
                const rb_shape *cur = shape;
                while (cur && cur->name != name) cur = cur->parent;
                if (cur && cur->slot < RB_INLINE_FIELDS) {
                    reader_slot = (uint8_t)cur->slot;
                    reader_shape = shape;
                    edge_kind = SF_EDGE_GETTER;
                    *dst = *rb_shape_slot(tab, cur->slot);
                }
            }
        }
#if RB_JIT_ORM_OPS
        if ((op0 == OP_CONST || op0 == RB_I_AD + OP_CONST) &&
            (w1 & 255u) == OP_FINISH && ((w0 >> 8) & 255u) == ((w1 >> 8) & 255u)) {
            uint32_t kidx = op0 >= RB_I_AD ? (w0 >> 16) : ((w0 >> 16) & 255u);
            if (kidx < target->constant_count) {
                rb_value cval = target->constants[kidx];
                if (!rb_type(cval, RB_T_STRING) || (rb_header_of(cval)->flags & RB_OBJ_FROZEN)) {
                    ++ctx->identities;
                    ctx->call_steps += 2u;
                    ++ctx->nested_inlined;
                    if (RB_UNLIKELY(s->jit_enabled)) rb_jit_record(s, target, RB_JIT_ENTRY);
                    *dst = cval;
                    return 2;
                }
            }
        }
#endif
    }

    if (edge_kind == SF_EDGE_GETTER || edge_kind == SF_EDGE_SEED) {
        ++ctx->identities;
        ctx->call_steps += edge_kind == SF_EDGE_SEED ? 1u : 2u;
        ++ctx->nested_inlined;
        if (RB_UNLIKELY(s->jit_enabled)) rb_jit_record(s, target, RB_JIT_ENTRY);
        /* A seeded return alone must not allocate a full edge cache. */
        if (klass->attached != RB_NIL ||
            (!cache->sf_edges && (!reader_shape || !sf_edges_alloc(s, cache)))) return 2;
        uint32_t eidx = sf_edge_pick(cache, eset);
        rb_jit_sf_edge *e = &cache->sf_edges[eidx];
        *e = (rb_jit_sf_edge){0};
        e->caller = ccode;
        e->klass = klass;
        e->shape = reader_shape;
        e->target = target;
        e->body = body;
        e->origin = origin;
        e->caller_origin = caller_origin;
        e->packed = packed;
        e->reader_slot = reader_slot;
        e->edge_kind = edge_kind;
        cache->sf_edges_used = 1;
        if (reader_shape) mark_shape_used(s, reader_shape->id);
        return 2;
    }

    /* Never cache one-shot singleton classes in sf_edges: avoids evicting shared
     * classes and preserves zero-invalidation RB_CLASS_SINGLETON_LEAF semantics. */
    if (RB_UNLIKELY(klass->flags & RB_CLASS_SINGLETON_LEAF)) return 0;

    uint16_t slot = target->jit_slot;
    if (RB_UNLIKELY(slot == RB_JIT_REJECTED_CALLEE)) return 0;
    if (RB_UNLIKELY(slot == 0 || slot == RB_JIT_REJECTED_BODY)) {
        uint32_t words = (target->word_count >> 2) - (uint32_t)(target->seed_pc >> 2);
#if RB_JIT_ORM_OPS
        /* A conditional send in an already hot loop can stay below the
         * standalone body threshold for the lifetime of the loop. Apply
         * the same four-visit gate as for constructors and keyword calls.
         * Only loop regions admit handlers in the safepoint compiler. */
        int promote = is_new || dynamic || call_kind == SF_CALL_SUPER || call_kind == SF_CALL_KW ||
                      kw_target || (ccode->handler_count && target->jit_hits >= 4u);
        if (slot == 0 && words > RB_JIT_SF_MIN_WORK && (!promote || target->jit_hits < 4u))
            return 0;
#else
        if (slot == 0 && words > RB_JIT_SF_MIN_WORK) return 0;
#endif
        if (!target->handler_count && (target->flags & C_WORD_MASK) == C_COMPACT &&
            (target->h.flags & RB_CODE_SEALED) && target->init_regs &&
            nslot <= RB_JIT_MAX_SLOTS && words >= 2u && words <= RB_JIT_SF_INSNS) {
            target->jit_slot = RB_JIT_WANT_CALLEE;
#if RB_JIT_ORM_OPS
            if (promote && target->jit_hits < RB_JIT_HOT) target->jit_hits = RB_JIT_HOT;
#endif
            ctx->promoting = 1;
        } else {
            target->jit_slot = RB_JIT_REJECTED_CALLEE;
        }
        return 0;
    }
    if (RB_UNLIKELY(slot > RB_JIT_CAPACITY)) return 0;
    const rb_jit_site *csite = &cache->profile.sites[slot - 1];
    rb_jit_loop *cloop = &cache->loops[slot - 1];
    if (RB_UNLIKELY(csite->code != target || csite->pc != RB_JIT_BODY)) return 0;
    if (RB_UNLIKELY(!cloop->entry)) {
        if (cloop->versions < RB_JIT_VERSIONS) {
            uint32_t rs = cloop->retry_send;
            int quickened = rs && (target->words[(target->seed_pc >> 2) + rs - 1u] & 255u) != OP_SEND;
            if (cloop->retry == UINT32_MAX || quickened || (!rs && csite->hits >= cloop->retry)) {
                if (quickened) cloop->retry_send = 0;
                target->jit_slot = RB_JIT_WANT_CALLEE;
                ctx->promoting = 1;
            }
        }
        return 0;
    }
    if (RB_UNLIKELY((cloop->kind != RB_JIT_K_SF_BODY && cloop->kind != RB_JIT_K_SF_CALLEE) ||
#if RB_JIT_ORM_OPS
                    cloop->retry == UINT32_MAX
#else
                    (cloop->retry && (cloop->retry == UINT32_MAX || csite->hits < cloop->retry))
#endif
                    ))
        return 0;
    const rb_jit_sf_meta *cmeta = sf_info(cloop);
    if (RB_UNLIKELY((cmeta->flags & SF_META_OUTER) || cmeta->reader_shape || !target->init_regs))
        return 0;

    uint32_t cstart = target->seed_pc >> 2, cend = target->word_count >> 2;
    int freg = -1;
    for (uint32_t p = cstart; p < cend; ++p) {
        uint32_t w = target->words[p];
        uint32_t wop = w & 255u;
        if (wop == OP_FINISH || wop == OP_RETURN) {
            int r0 = (int)((w >> 8) & 255u);
            if (freg < 0) freg = r0;
            else if (freg != r0) { freg = 255; break; }
        }
    }
    if (freg < 0) freg = 255;
    if (RB_UNLIKELY(!cache->sf_edges && !sf_edges_alloc(s, cache))) return 0;
    uint32_t eidx = sf_edge_pick(cache, eset);
    const rb_shape *shape = NULL;
    if (!is_new && cmeta->self_shape) {
        const rb_shape *need = rb_shape_by_id(s, cmeta->self_shape);
#if RB_JIT_ORM_OPS
        rb_table *rt = rh->ivars;
        if (rt && (rt->h.flags & RB_TABLE_SHAPED) && sf_shape_has_prefix(rt->shape, need)) {
            shape = rt->shape;
            mark_shape_used(s, shape->id);
        } else {
            shape = need;
        }
#else
        shape = need;
#endif
    }
    rb_jit_sf_edge *e = &cache->sf_edges[eidx];
    *out_idx = eidx;
    e->caller = ccode;
    e->klass = klass;
    e->shape = shape;
    e->entry = cloop->entry;
    e->target = target;
    e->init_regs = target->init_regs;
    e->body = body;
    e->origin = origin;
    e->caller_origin = caller_origin;
    e->packed = packed;
    e->nslot = (uint16_t)nslot;
    e->slot = slot;
    e->args_off = (uint8_t)sp->args;
    e->argc = (uint8_t)(pos_argc + (uint32_t)has_kw);
    e->seed_self = target->seed_self;
    e->finish_reg = (uint8_t)freg;
    e->reader_slot = 0;
    e->call_flags = unwind_flags;
    e->edge_kind = edge_kind;
    e->kw_mode = (uint8_t)((has_kw ? SF_KW_CALLER : 0u) | (kw_target ? SF_KW_TARGET : 0u) |
                           ((cmeta->flags & SF_META_TAIL) ? SF_KW_TAIL : 0u));
    cache->sf_edges_used = 1;
    return 1;
}

enum { SF_SLOW_PROFILE = 1u, SF_SLOW_EVICT = 2u };

static int sf_enter_edge(rb_jit_sf_ctx *, rb_value, const rb_value *, rb_value *, const rb_jit_sf_edge *);

/* Hot native-to-native call dispatcher backed by a 2-way 512-entry edge cache.
 * Handles plain positional sends, simple keywords, OP_SUPER, and polymorphic Class#new. */
static RB_JIT_COMPILER void sf_t2_rebind_shapes(rb_state *s, const rb_class *klass,
                                                const rb_shape *nshp) {
    rb_jit_cache *tcache = (rb_jit_cache *)s->jit;
    uint32_t new_mask = 0;
    if (tcache->t2_ics) {
        unsigned lim = tcache->t2_ic_high;
        for (unsigned k = 0; k < lim; ++k) {
            rb_jit_t2_ic *tic = &tcache->t2_ics[k];
            uint8_t nf = tic->nfields & 0x7fu;
            if (!tic->klass || tic->shape || !nf || (tic->nfields & 0x80u)) continue;
            if (tic->klass == klass && tic->target) {
                int match = 1;
                uint64_t sig = tic->shape_sig;
                for (unsigned fi = 0; fi < nf; ++fi) {
                    unsigned kidx = (unsigned)((sig >> (fi * 16u + 4u)) & 0xfffu);
                    unsigned fslot = (unsigned)((sig >> (fi * 16u)) & 0xfu);
                    if (kidx >= tic->target->constant_count ||
                        object_field(nshp, tic->target->constants[kidx]) != (int)fslot) {
                        match = 0;
                        break;
                    }
                }
                if (match) {
                    mark_shape_used(s, nshp->id);
                    tic->shape = nshp;
                    continue;
                }
            }
            new_mask |= UINT32_C(1) << (tic->klass->cache_id & 31u);
        }
    }
    tcache->t2_stale_mask = new_mask;
}

static RB_NO_UBSAN_FN int sf_call_ruby(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t packed, rb_value *dst) {
    if (RB_UNLIKELY(!rb_is_heap(recv))) return 0;
    rb_header *rh = rb_header_of(recv);
    rb_state *s = ctx->s;
    uint32_t call_kind = (packed >> 24) & 3u;
    int is_cls = rh->type == RB_T_CLASS;
    if (RB_UNLIKELY((is_cls && (call_kind == SF_CALL_PLAIN || call_kind == SF_CALL_SUPER)) ||
                    (!is_cls && call_kind == SF_CALL_NEW) ||
                    (call_kind == SF_CALL_SUPER && (!ctx->cur_method || !ctx->cur_origin)) ||
                    ctx->depth >= RB_JIT_SF_MAX_DEPTH ||
                    ctx->identities >= 32768u || s->next_identity > UINT64_MAX - 65536u ||
                    s->gc.debt >= s->gc.threshold))
        return 0;
    assert(s->gc.phase == RB_GC_IDLE);
    const rb_code *ccode = ctx->code;
    if (RB_UNLIKELY(call_kind == SF_CALL_KW &&
                    (ccode->words[(packed >> 8) & 0xffffu] & 255u) != OP_SEND)) {
        if (!ctx->depth) ctx->promoting = 2;
        return 0;
    }
    const rb_class *klass = is_cls ? (const rb_class *)rh : rh->klass;
    if (RB_UNLIKELY(((rb_jit_cache *)s->jit)->t2_stale_mask &&
                    !is_cls && rh->type == RB_T_OBJECT && rh->ivars &&
                    (rh->ivars->h.flags & RB_TABLE_SHAPED) &&
                    (((rb_jit_cache *)s->jit)->t2_stale_mask &
                     (UINT32_C(1) << (klass->cache_id & 31u)))))
        sf_t2_rebind_shapes(s, klass, rh->ivars->shape);
    const rb_ancestor *corg = (call_kind == SF_CALL_SUPER) ? ctx->cur_origin : NULL;
    uint32_t eset = sf_edge_set(ccode, klass, packed);
    rb_jit_sf_edge *edges = ctx->sf_edges;
    const rb_jit_sf_edge *e = NULL;
    if (RB_LIKELY(edges != NULL)) {
        const rb_jit_sf_edge *e0 = &edges[eset];
        if (e0->caller == ccode && e0->klass == klass && e0->packed == packed &&
            e0->caller_origin == corg)
            e = e0;
        else if (e0[1].caller == ccode && e0[1].klass == klass && e0[1].packed == packed &&
                 e0[1].caller_origin == corg)
            e = &e0[1];
    }
    if (RB_UNLIKELY(!e)) {
#ifdef RB_JIT_DIAG
        if (((rb_jit_cache *)s->jit)->diag) ++((rb_jit_cache *)s->jit)->diag->edge_misses;
#endif
        uint32_t eidx = eset;
        int slow = sf_call_slow(ctx, recv, packed, dst, eset, &eidx, NULL);
        if (!slow) return 0;
        if (slow == 2) return 1; /* Completed inline. */
        e = &ctx->sf_edges[eidx];
    }
#ifdef RB_JIT_DIAG
    else if (((rb_jit_cache *)s->jit)->diag) ++((rb_jit_cache *)s->jit)->diag->edge_hits;
#endif
    return sf_enter_edge(ctx, recv, ctx->regs + e->args_off, dst, e);
}

static RB_NO_UBSAN_FN int sf_enter_edge(rb_jit_sf_ctx *ctx, rb_value recv, const rb_value *src_args,
                                        rb_value *dst, const rb_jit_sf_edge *e) {
    rb_state *s = ctx->s;
    rb_header *rh = rb_header_of(recv);
    const rb_class *klass = e->klass;
    uint8_t ekind = e->edge_kind;
    if (ekind == SF_EDGE_GETTER || ekind == SF_EDGE_SEED) {
        if (ekind == SF_EDGE_SEED) {
            unsigned slot = e->reader_slot;
            *dst = slot + 1u == e->target->seed_self ? recv : e->target->init_regs[slot];
            ++ctx->call_steps;
        } else {
            rb_table *tab = rh->ivars;
            if (RB_UNLIKELY(!tab || !(tab->h.flags & RB_TABLE_SHAPED) || tab->shape != e->shape))
                return 0;
            *dst = *rb_shape_slot(tab, e->reader_slot);
            ctx->call_steps += 2u;
        }
        ++ctx->identities;
        ++ctx->nested_inlined;
#ifdef RB_JIT_DIAG
        if (((rb_jit_cache *)s->jit)->diag) ++((rb_jit_cache *)s->jit)->diag->edge_inlined;
#endif
        if (RB_UNLIKELY(ctx->slow_flags & SF_SLOW_PROFILE)) rb_jit_record(s, e->target, RB_JIT_ENTRY);
        return 1;
    }
    if (RB_UNLIKELY(ekind == SF_EDGE_NEW_EMPTY)) {
        if (RB_UNLIKELY(sizeof(rb_header) >= s->gc.threshold - s->gc.debt)) return 0;
        rb_value saved = s->pending_error;
        rb_header *object = rb_object_new(s, RB_T_OBJECT, sizeof(*object), RB_CORE_COUNT);
        if (RB_UNLIKELY(!object)) return sf_oom_or_defer(ctx, saved);
        rb_gc_link_fast(s, object, &((rb_class *)klass)->h);
        object->klass = (rb_class *)klass;
        *dst = rb_heap_value(object);
        ctx->identities += 2u;
        return sf_alloc_status(s);
    }

    rb_fiber *f = ctx->f;
    uint32_t nslot = e->nslot;
#ifdef RB_JIT_DIAG
    if (((rb_jit_cache *)s->jit)->diag) {
        ++((rb_jit_cache *)s->jit)->diag->call_entries;
        ((rb_jit_cache *)s->jit)->diag->call_regs_copied += nslot;
    }
#endif
    uint32_t callee_base = f->value_count;
    if (RB_UNLIKELY(f->frame_count + ctx->depth + 1u >= f->frame_capacity ||
                    nslot + 4u > f->value_capacity - callee_base))
        return 0;
    rb_value *callee_regs = f->values + callee_base;
    {
        const rb_value * restrict init = e->init_regs;
        if (RB_LIKELY(nslot <= 16u)) {
            if (RB_LIKELY(nslot)) {
                memcpy(callee_regs, init, 32);
                if (nslot > 4u) {
                    memcpy(callee_regs + 4, init + 4, 32);
                    if (nslot > 8u) {
                        memcpy(callee_regs + 8, init + 8, 32);
                        if (nslot > 12u) memcpy(callee_regs + 12, init + 12, 32);
                    }
                }
            }
        } else {
            for (uint32_t k = 0; k < nslot; k += 4u) memcpy(callee_regs + k, init + k, 32);
        }
    }
    uint8_t kwm = e->kw_mode;
    uint32_t pos_argc = (kwm & SF_KW_CALLER) ? (uint32_t)(e->argc - 1u) : (uint32_t)e->argc;
    if (pos_argc) {
        callee_regs[0] = src_args[0];
        if (pos_argc > 1) {
            callee_regs[1] = src_args[1];
            if (pos_argc > 2) {
                callee_regs[2] = src_args[2];
                if (pos_argc > 3) callee_regs[3] = src_args[3];
            }
        }
    }
    rb_value kw_val = (kwm & SF_KW_CALLER) ? src_args[pos_argc] : RB_UNDEF;
    rb_code *target = e->target;
    if (RB_UNLIKELY(kwm & SF_KW_TARGET)) {
        if (RB_UNLIKELY(!sf_bind_kw(target, callee_regs, kw_val, pos_argc))) return 0;
    }

    int is_new = ekind == SF_EDGE_NEW_NATIVE;
    if (RB_UNLIKELY(is_new)) {
        int in_place = (target->h.flags & RB_CODE_INITIAL_IVAR) && s->shape_chunk_count;
        size_t abytes = in_place ? target->instance_bytes : sizeof(rb_header);
        if (RB_UNLIKELY(abytes >= s->gc.threshold - s->gc.debt)) return 0;
        rb_value saved = s->pending_error;
        rb_header *object;
        if (in_place) {
            rb_table *table = (rb_table *)rb_object_alloc(s, RB_T_OBJECT, target->instance_bytes,
                                                          sizeof(rb_header), RB_CORE_COUNT);
            if (RB_UNLIKELY(!table)) return sf_oom_or_defer(ctx, saved);
            table->shape = NULL;
            object = &table->h;
            object->flags |= RB_TABLE_SHAPED;
            object->ivars = table;
        } else {
            object = rb_object_new(s, RB_T_OBJECT, sizeof(*object), RB_CORE_COUNT);
            if (RB_UNLIKELY(!object)) return sf_oom_or_defer(ctx, saved);
        }
        rb_gc_link_fast(s, object, &((rb_class *)klass)->h);
        object->klass = (rb_class *)klass;
        ++ctx->identities; /* Serial #1: Class#new. */
        recv = rb_heap_value(object);
        rh = object;
    }
    f->value_count = callee_base + nslot;
    if (e->seed_self) callee_regs[e->seed_self - 1u] = recv;

    rb_method *callee_body = e->body;
    rb_ancestor *callee_origin = e->origin;
    uint8_t callee_cflags = e->call_flags;
    uint32_t meta = (uint32_t)e->finish_reg | ((uint32_t)e->slot << 8) |
                    ((uint32_t)(kwm & SF_KW_TAIL) << 24);
    const rb_code *saved_code = ctx->code;
    rb_value *saved_regs = ctx->regs;
    rb_table *saved_ivars = ctx->self_ivars;
    rb_value saved_self = ctx->self;
    rb_value saved_kw = ctx->keywords;
    rb_method *saved_method = ctx->cur_method;
    rb_ancestor *saved_origin = ctx->cur_origin;
    uint32_t saved_sw = ctx->shape_writes;
    uint32_t saved_tmax = ctx->tail_max;
    uint32_t id_delta = (uint32_t)(++ctx->identities);
    uint32_t prev_nested = RB_UNLIKELY(ctx->slow_flags & SF_SLOW_PROFILE) ? ctx->nested_hits : 0u;

    ctx->code = target;
    ctx->constants = target->constants;
    ctx->regs = callee_regs;
    ctx->self = recv;
    ctx->keywords = kw_val;
    ctx->cur_method = callee_body;
    ctx->cur_origin = callee_origin;
    rb_table *t = rh->ivars;
    ctx->self_ivars = (e->shape && t && (t->h.flags & RB_TABLE_SHAPED) && t->shape == e->shape)
        ? t : NULL;
    ctx->tail_max = RB_UNLIKELY(meta & ((uint32_t)SF_KW_TAIL << 24)) ? sf_tail_budget(s, f, ctx, nslot) : 0u;
    ++ctx->depth;

    typedef uint64_t (*native_sf)(rb_value *, rb_jit_sf_ctx *);
    native_sf fn;
    memcpy(&fn, &e->entry, sizeof(fn));
    uint64_t res = fn(callee_regs, ctx);

    --ctx->depth;
    rb_value final_self = ctx->self;
    ctx->tail_max = saved_tmax;
    ctx->code = saved_code;
    ctx->constants = saved_code->constants;
    ctx->regs = saved_regs;
    ctx->self = saved_self;
    ctx->keywords = saved_kw;
    ctx->cur_method = saved_method;
    ctx->cur_origin = saved_origin;
    ctx->self_ivars = RB_LIKELY(ctx->shape_writes == saved_sw) ? saved_ivars : NULL;

    uint32_t creason = (uint32_t)(res >> 16) & 0xffffu;
    if (RB_LIKELY(creason == RB_JIT_DONE && !ctx->unwind_len && !ctx->tail_depth)) {
        if (RB_UNLIKELY(is_new)) {
            if (RB_UNLIKELY((target->h.flags & RB_CODE_INITIAL_IVAR) && s->shape_chunk_count &&
                            (!rh->ivars || !(rh->ivars->h.flags & RB_TABLE_SHAPED)))) {
                uint16_t full = (uint16_t)(sizeof(rb_inline_object) +
                    (RB_INLINE_FIELDS - RB_SHAPE_FIELDS) * sizeof(rb_value));
                if (target->instance_bytes < full) target->instance_bytes = full;
            }
            *dst = recv;
        } else {
            uint32_t fin_reg = meta & 255u;
            if (RB_UNLIKELY(fin_reg == 255u)) {
                uint32_t crel = (uint32_t)res & 0xffffu;
                fin_reg = (target->words[(target->seed_pc >> 2) + crel] >> 8) & 255u;
            }
            *dst = callee_regs[fin_reg];
        }
        ctx->f->value_count = callee_base;
        ctx->call_steps += ((uint32_t)(res >> 32) & 0xffffu) + 1u;
        ++ctx->nested_hits;
        if (RB_UNLIKELY(ctx->slow_flags)) {
            rb_state *rs = ctx->s;
            if (ctx->slow_flags & SF_SLOW_EVICT) {
                rb_jit_cache *cache = (rb_jit_cache *)rs->jit;
                cache->loops[((meta >> 8) & 0xffffu) - 1u].last_use = ++cache->clock;
            }
            if (ctx->slow_flags & SF_SLOW_PROFILE) {
                uint64_t hops = (meta & ((uint32_t)SF_KW_TAIL << 24))
                    ? (uint64_t)(ctx->nested_hits - prev_nested) : 1u;
                for (uint64_t k = 0; k < hops; ++k) rb_jit_record(rs, target, RB_JIT_ENTRY);
            }
        }
        return is_new ? sf_alloc_status(ctx->s) : 1;
    }
    uint64_t inv = ctx->s->next_identity + id_delta + ctx->reader_hits + ctx->builtin_sends;
    return sf_call_unwind(ctx, target, callee_body, callee_origin, recv, final_self, kw_val,
                          dst, saved_regs, callee_base, (uint16_t)pos_argc, callee_cflags,
                          is_new ? (uint16_t)RB_F_CONSTRUCT : 0u, inv, res);
}

/* A dynamic send has two method resolutions, two serials and an observable
 * builtin frame. Use the interpreter's weak caches for both lookups. Reserve
 * its values before entering native code, publishing the continuation only
 * if the target exits early. No Ruby callback while an RX return PC is live. */
static int sf_symbol_send(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t packed, rb_value *dst) {
    rb_state *s = ctx->s;
    rb_fiber *f = ctx->f;
    const rb_code *code = ctx->code;
    uint32_t ordinal = packed & 255u, ip = (packed >> 8) & 0xffffu;
    const rb_site *sp = &((const rb_site *)code->metadata)[ordinal];
    if (!rb_is_heap(recv) || rb_type(recv, RB_T_CLASS) || s->heap_limit != SIZE_MAX ||
        ctx->depth + 2u > RB_JIT_SF_MAX_DEPTH || f->cont_count + ctx->depth >= f->cont_capacity ||
        f->frame_count + ctx->depth + 2u > f->frame_capacity ||
        ctx->identities >= 32768u || s->next_identity > UINT64_MAX - 65536u ||
        s->gc.debt >= s->gc.threshold || (code->words[ip] & 255u) != OP_SEND)
        return 0;
    rb_class *klass = rb_header_of(recv)->klass;
    const rb_call_cache *outer = rb_call_site_probe(s, code, code->cref, ip << 2, ordinal, klass,
                                                   sp->flags & 1u, code->constants[sp->selector]);
    if (!outer || !outer->body || outer->body->code ||
        (outer->entry->visibility && !(outer->entry->visibility == 1 && (sp->flags & 1u))))
        return 0;
    rb_method *method = outer->body;
    rb_ancestor *origin = outer->origin;
    if (method->builtin_id != B_SEND && method->builtin_id != B_PUBLIC_SEND) return 0;
    uint32_t flags = method->builtin_id == B_SEND ? 4u : RB_CALL_PUBLIC;
    uint32_t argc = sp->argc;
    const rb_value *argv = ctx->regs + sp->args;
    if (sp->flags & RB_ARGS_PACKED) {
        if (!rb_type(*argv, RB_T_ARRAY)) return 0;
        const rb_array *a = (const rb_array *)rb_header_of(*argv);
        argc = a->length;
        argv = a->items;
    }
    if (!argc || argc > 5 || !rb_is_symbol(argv[0]) || argc + 1u > f->value_capacity - f->value_count)
        return 0;
    const rb_call_cache *hit = rb_send_target(s, klass, argv[0], flags);
    if (!hit || !hit->body->code || !(hit->body->code->h.flags & RB_CODE_SIMPLE_PARAMETERS) ||
        hit->body->code->simple_arity != argc - 1u)
        return 0;

    uint32_t set = sf_edge_set(code, klass, packed ^ rb_symbol_index(argv[0]));
    const rb_jit_sf_edge *edge = NULL;
    if (ctx->sf_edges) {
        for (uint32_t i = set; i < set + 2u; ++i) {
            const rb_jit_sf_edge *p = &ctx->sf_edges[i];
            if (p->caller == code && p->klass == klass && p->packed == packed &&
                p->body == hit->body && p->origin == hit->origin) { edge = p; break; }
        }
    }
    if (!edge) {
        uint32_t slot;
        int slow = sf_call_slow(ctx, recv, packed, dst, set, &slot, hit);
        if (!slow) return 0;
        if (slow == 2) {
            ++ctx->identities;
            ctx->call_steps += 2u;
            return 1;
        }
        edge = &ctx->sf_edges[slot];
    }
    if (edge->edge_kind == SF_EDGE_SEED || edge->edge_kind == SF_EDGE_GETTER) {
        if (!sf_enter_edge(ctx, recv, NULL, dst, edge)) return 0;
        ++ctx->identities;
        ctx->call_steps += 2u;
        return 1;
    }
    /* The target can mutate or reallocate the splatted Array. Keep the
     * original arguments, including the selector, in the reserved window. */
    uint32_t base = f->value_count;
    memcpy(f->values + base, argv, argc * sizeof(rb_value));
    f->values[base + argc] = RB_NIL;
    f->value_count += argc + 1u;
    ++ctx->depth;
    uint64_t inv = s->next_identity + ctx->reader_hits + ctx->builtin_sends + ++ctx->identities;
    int result = sf_enter_edge(ctx, recv, f->values + base + 1u, dst, edge);
    --ctx->depth;
    if (result == 2) {
        assert(ctx->unwind_len && ctx->unwind_len < RB_JIT_SF_MAX_DEPTH);
        rb_jit_sf_unwind *child = &ctx->unwind[ctx->unwind_len - 1u];
        child->caller_dst = argc;
        child->call_flags = (uint16_t)flags;
        ctx->unwind[ctx->unwind_len++] = (rb_jit_sf_unwind){
            NULL, method, origin, recv, RB_UNDEF, base, 0, (uint32_t)(dst - ctx->regs),
            (uint16_t)argc, (uint16_t)(sp->flags & 1u), RB_F_BUILTIN, 0, inv
        };
        ++ctx->call_steps; /* stage 3 remains to be executed */
    } else {
        f->value_count = base;
        if (result) ctx->call_steps += 2u;
        else --ctx->identities;
    }
    return result;
}

/* Generic leaf builtin dispatch (rb_leaf_call) from safepoint code.
 * packed = ordinal | (send_ip << 8) | (allowed_eff << 24) | (expected_ret << 27). */
static int sf_leaf_call(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t packed, rb_value *dst) {
    rb_state *s = ctx->s;
    const rb_code *ccode = ctx->code;
    uint32_t ordinal = packed & 255u;
    uint32_t send_ip = (packed >> 8) & 0xffffu;
    uint8_t allowed_eff = (uint8_t)((packed >> 24) & 7u);
    uint8_t expected_ret = (uint8_t)((packed >> 27) & 7u);
    const rb_site *sp = &((const rb_site *)ccode->metadata)[ordinal];
    uint32_t flags = sp->flags;
    ++ctx->helper_calls;
    if (RB_UNLIKELY((ccode->words[send_ip] & 255u) != OP_SEND)) {
        if (!ctx->depth) ctx->promoting = 2;
        return 0;
    }
    if (RB_UNLIKELY(s->next_identity + ctx->identities + ctx->reader_hits + ctx->builtin_sends >= UINT64_MAX))
        return 0;
    rb_class *klass = rb_fast_lookup_class(s, recv);
    rb_method *entry = NULL, *body = NULL;
#if RB_CALL_CACHE_SIZE
    uint32_t send_pc = send_ip << 2;
    uint32_t lookup_flags = (flags & ~(RB_ARGS_TEXT | RB_TEXT_CHAIN)) | RB_CACHE_SITE;
    uint32_t index = rb_receiver_index(s, ccode, send_pc, ordinal, klass);
    const rb_call_cache *cc = &s->call_cache[index];
    if (cc->epoch != s->lookup_epoch || cc->klass != klass ||
        cc->code != ccode || cc->pc != send_pc ||
        cc->call_flags != lookup_flags || cc->cref != ccode->cref) {
#if RB_CALL_CACHE_SIZE > 1
        cc = &s->call_cache[index ^ RB_CACHE_OTHER];
        if (cc->epoch != s->lookup_epoch || cc->klass != klass ||
            cc->code != ccode || cc->pc != send_pc ||
            cc->call_flags != lookup_flags || cc->cref != ccode->cref)
            cc = NULL;
#else
        cc = NULL;
#endif
    }
    if (RB_LIKELY(cc != NULL)) {
        entry = cc->entry;
        body = cc->body;
    } else
#endif
    {
        if (RB_UNLIKELY(rb_type(recv, RB_T_CLASS))) return 0;
        rb_ancestor *origin = klass->lookup_head;
        entry = rb_lookup_chain(&origin, ccode->constants[sp->selector]);
        body = rb_method_body(entry, &origin);
    }
    if (RB_UNLIKELY(!body || body->code ||
                    (entry->visibility && !(entry->visibility == 1 && (flags & 1u)))))
        return 0;
    if ((flags & RB_TEXT_CHAIN) && body->builtin_id != B_STRING_ADD) {
        if ((flags & RB_TEXT_CONSUME) && rb_type(recv, RB_T_STRING)) return 0;
        flags &= ~RB_TEXT_CHAIN;
    }
    uint8_t beff = 0, bret = 0;
    if (RB_UNLIKELY(!rb_leaf_meta(s, body->builtin_id, sp->argc, flags, &beff, &bret))) return 0;
    /* Never intercept a quickenable op whose VM quickening would skip serial
     * counting; allow only the non-quickening Float== and Fixnum<op>Float cases. */
    if (RB_UNLIKELY((beff & RB_LEAF_HAS_QUICKEN) &&
                    !(body->builtin_id == B_INTEGER_EQUAL &&
                      (rb_is_flonum(recv) || rb_type(recv, RB_T_FLOAT))) &&
                    !(rb_is_fixnum(recv) &&
                      (body->builtin_id == B_ADD || body->builtin_id == B_SUB ||
                       body->builtin_id == B_INTEGER_MUL || body->builtin_id == B_INTEGER_DIVIDE))))
        return 0;
    if (RB_UNLIKELY(((beff & 7u) & ~allowed_eff) != 0 ||
                    (expected_ret && bret != expected_ret)))
        return 0;
    rb_value saved = s->pending_error, out = RB_NIL;
    uint32_t effects = 0;
    uint32_t args = (uint32_t)(ctx->regs - ctx->f->values) + sp->args;
    int fast = rb_leaf_call(s, body->builtin_id, recv, args,
                            (rb_leaf_args){sp->argc, flags}, &out, &effects);
    if (RB_UNLIKELY(fast < 0)) return sf_oom_or_defer(ctx, saved);
    if (RB_UNLIKELY(!fast)) return 0;
    *dst = out;
    ++ctx->identities;
    return (effects & RB_E_ALLOCATE) ? sf_alloc_status(s) : 1;
}

/* Cold GC-safe deopt materialization for virtual Tier-2 Object.new and Hash. */
static RB_JIT_COMPILER int sf_t2_materialize(rb_jit_sf_ctx *ctx, const uint64_t *vf,
                                             uint64_t vobj_meta, uint64_t vhash_meta) {
    rb_state *s = ctx->s;
    rb_fiber *f = ctx->f;
    rb_value saved_err = s->pending_error;
    int need_obj = (vobj_meta != 0u) && (vf[6] != 0u);
    uint64_t vnset = vf[9];
    int need_hash = (vhash_meta != 0u) && (vnset <= 2u);
    if (!need_obj && !need_hash) return 1;

    uint32_t saved_vc = f->value_count;
    uint32_t obj_pin = saved_vc, hash_pin = saved_vc;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    uint16_t ic_idx = (uint16_t)(vobj_meta & 0xffffu);
    rb_jit_t2_ic *ic = (need_obj && cache && cache->t2_ics && ic_idx < T2_IC_CAP)
        ? &cache->t2_ics[ic_idx] : NULL;
    if (need_obj && (!ic || !ic->klass || !ic->target || (ic->nfields & 0x7fu) > T2_VOBJ_MAX_FIELDS))
        return -1;
    uint32_t nobj = need_obj ? (uint32_t)(ic->nfields & 0x7fu) : 0u;
    uint32_t nhash = need_hash ? (uint32_t)vnset : 0u;
    if (saved_vc + nobj + nhash > f->value_capacity) return -1;

    for (uint32_t k = 0; k < nobj; ++k) f->values[saved_vc + k] = (rb_value)vf[k];
    hash_pin = saved_vc + nobj;
    for (uint32_t k = 0; k < nhash; ++k) f->values[hash_pin + k] = (rb_value)vf[7u + k];
    f->value_count = saved_vc + nobj + nhash;

    if (need_obj) {
        const rb_code *target = ic->target;
        rb_table *table = (rb_table *)rb_object_alloc(s, RB_T_OBJECT, target->instance_bytes,
                                                      sizeof(rb_header), RB_CORE_COUNT);
        if (RB_UNLIKELY(!table)) { f->value_count = saved_vc; return sf_oom_or_defer(ctx, saved_err); }
        table->shape = NULL;
        rb_header *object = &table->h;
        object->flags |= RB_TABLE_SHAPED;
        object->ivars = table;
        rb_gc_link_fast(s, object, &((rb_class *)ic->klass)->h);
        object->klass = (rb_class *)ic->klass;
        rb_value obj_val = rb_heap_value(object);
        if (ic->shape) {
            for (uint32_t k = 0; k < nobj; ++k)
                rb_gc_store_fast(s, object, rb_shape_slot(table, k), f->values[obj_pin + k]);
            ++((rb_shape *)ic->shape)->references;
            table->shape = (rb_shape *)ic->shape;
        } else {
            uint32_t aliases = (uint32_t)(vobj_meta >> 32);
            unsigned a0 = aliases & 0xffu;
            if (a0 < ctx->code->register_count) ctx->regs[a0] = obj_val;
            for (uint32_t k = 0; k < nobj; ++k) {
                uint16_t pair = (uint16_t)(ic->shape_sig >> (k * 16u));
                uint32_t kidx = pair >> 4, slot = pair & 15u;
                if (kidx >= target->constant_count || slot >= nobj ||
                    rb_ivar_set(s, obj_val, target->constants[kidx], f->values[obj_pin + slot]) != RB_OK) {
                    f->value_count = saved_vc;
                    return sf_oom_or_defer(ctx, saved_err);
                }
            }
            if ((table->h.flags & RB_TABLE_SHAPED) && table->shape) {
                ic->shape = table->shape;
                mark_shape_used(s, table->shape->id);
            }
        }
        uint32_t aliases = (uint32_t)(vobj_meta >> 32);
        for (unsigned k = 0; k < SF_VARR_ALIASES; ++k) {
            unsigned reg = (aliases >> (k * 8u)) & 0xffu;
            if (reg != 0xffu && reg < ctx->code->register_count) ctx->regs[reg] = obj_val;
        }
    }

    if (need_hash) {
        rb_value hv = rb_hash_new(s);
        if (RB_UNLIKELY(hv == RB_UNDEF)) { f->value_count = saved_vc; return sf_oom_or_defer(ctx, saved_err); }
        rb_hash *h = (rb_hash *)rb_header_of(hv);
        uint32_t kpack = (uint32_t)(vhash_meta & 0xffffffffu);
        uint32_t kidx[2] = { kpack & 0xfffu, (kpack >> 12) & 0xfffu };
        for (uint32_t k = 0; k < nhash; ++k) {
            rb_gc_store_fast(s, &h->h, &h->small[k].key, ctx->constants[kidx[k]]);
            rb_gc_store_fast(s, &h->h, &h->small[k].value, f->values[hash_pin + k]);
        }
        h->small_len = (uint16_t)nhash;
        uint32_t aliases = (uint32_t)(vhash_meta >> 32);
        for (unsigned k = 0; k < SF_VARR_ALIASES; ++k) {
            unsigned reg = (aliases >> (k * 8u)) & 0xffu;
            if (reg != 0xffu && reg < ctx->code->register_count) ctx->regs[reg] = hv;
        }
    }

    f->value_count = saved_vc;
    return sf_alloc_status(s);
}

static const rb_jit_helpers jit_sf_helpers = {
    sf_const_str, sf_get_outer, sf_set_outer, sf_ivar_get, sf_ivar_set,
    sf_const_get, sf_hash_new, sf_array_new, sf_str_add, sf_str_eq,
    sf_hash_get, sf_hash_set, sf_hash_key, sf_arr_set, sf_arr_push,
    sf_arr_pop, sf_class_new, sf_flt_op, sf_key_given, sf_case_class, sf_call_ruby,
    sf_leaf_call, sf_symbol_send, sf_t2_materialize
};

static rb_jit_fact sf_fact_join(rb_jit_fact a, rb_jit_fact b) {
    rb_jit_fact r = {0, 0, 0, 0};
    if (a.types && b.types) r.types = (uint16_t)(a.types | b.types);
    r.flags = (uint16_t)(a.flags & b.flags);
    if (a.aux == b.aux) r.aux = a.aux;
    else r.flags &= (uint16_t)~(JIT_F_CONST | JIT_F_INTERNED | JIT_F_ARR_LEN | JIT_F_HASH_PLAIN);
    if (a.origin && a.origin == b.origin) r.origin = a.origin;
    else r.flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
    return r;
}

static void sf_invalidate_heap(rb_jit_fact *cur, uint32_t nreg, uint16_t clear_flags,
                               uint32_t exempt_fresh) {
    for (uint32_t k = 0; k < nreg; ++k) {
        if (k == exempt_fresh && (cur[k].flags & JIT_F_FRESH)) continue;
        cur[k].flags &= (uint16_t)~clear_flags;
    }
}

static int sf_const_fixnum(const rb_code *code, rb_jit_fact f, rb_value *out) {
    if (f.types == JIT_T_FIXNUM && (f.flags & JIT_F_CONST) && f.aux < code->constant_count) {
        rb_value v = code->constants[f.aux];
        if (rb_is_fixnum(v)) { *out = v; return 1; }
    }
    return 0;
}

static int sf_distinct_keys(const rb_code *code, uint16_t k0, uint16_t k1) {
    if (k0 == k1 || k0 >= code->constant_count || k1 >= code->constant_count) return 0;
    rb_value v0 = code->constants[k0], v1 = code->constants[k1];
    if (v0 == v1) return 0;
    int s0 = rb_is_symbol(v0), s1 = rb_is_symbol(v1);
    int f0 = rb_is_fixnum(v0), f1 = rb_is_fixnum(v1);
    int t0 = rb_type(v0, RB_T_STRING) && (((const rb_string *)rb_header_of(v0))->flags & RB_STR_INTERNED);
    int t1 = rb_type(v1, RB_T_STRING) && (((const rb_string *)rb_header_of(v1))->flags & RB_STR_INTERNED);
    if (s0 && s1) return 1;
    if (f0 && f1) return 1;
    if (t0 && t1)
        return ((const rb_string *)rb_header_of(v0))->encoding ==
               ((const rb_string *)rb_header_of(v1))->encoding;
    return (s0 || f0 || t0) && (s1 || f1 || t1);
}

static RB_NOINLINE void sf_tag_hash_key(const rb_code *code, uint32_t ff, rb_jit_fact kf,
                            rb_jit_sf_op *ins) {
    if (kf.types == JIT_T_SYMBOL) {
        ins->opt |= SF_OPT_KEY_SYM;
    } else if ((kf.flags & JIT_F_INTERNED) && (ff & RB_FAST_STR_KEY) &&
               kf.aux < code->constant_count) {
        ins->opt |= SF_OPT_KEY_INTERNED;
        ins->field_slot = (int16_t)((const rb_string *)rb_header_of(code->constants[kf.aux]))->encoding;
    } else if (kf.types == JIT_T_FIXNUM && (ff & RB_FAST_INT_KEY)) {
        ins->opt |= SF_OPT_KEY_FIX;
    }
    if (ff & RB_FAST_HASH_DEFAULT) ins->opt |= SF_OPT_HASH_DEFAULT;
}

static RB_NOINLINE void sf_merge_edge(rb_jit_fact (*merges)[64], uint8_t *merge_set,
                                      unsigned id, const rb_jit_fact *cur, uint32_t nreg) {
    if (!merge_set[id]) {
        memcpy(merges[id], cur, nreg * sizeof(rb_jit_fact));
        merge_set[id] = 1;
    } else {
        for (uint32_t k = 0; k < nreg; ++k)
            merges[id][k] = sf_fact_join(merges[id][k], cur[k]);
    }
}

/* Forward abstract interpretation over safepoint IR using 8 bytes per slot.
 * Keeps stack scratch bounded (~6 KiB) and discards all facts after emit. */
static RB_JIT_COMPILER void sf_propagate_facts(rb_state *s, rb_jit_sf_ir *ir, const rb_code *code) {
    enum { SF_MAX_MERGES = 8, SF_MERGE_SLOTS = 64 };
    uint32_t nreg = code->register_count;
    if (nreg > RB_JIT_MAX_SLOTS) return;
    rb_jit_fact cur[RB_JIT_MAX_SLOTS];
    rb_jit_fact merges[SF_MAX_MERGES][SF_MERGE_SLOTS];
    uint8_t merge_id[RB_JIT_SF_INSNS + 1];
    uint8_t merge_set[SF_MAX_MERGES];
    memset(cur, 0, nreg * sizeof(rb_jit_fact));
    memset(merge_id, 0, sizeof(merge_id));
    memset(merge_set, 0, sizeof(merge_set));

    unsigned nmerges = 0;
    if (nreg <= SF_MERGE_SLOTS) {
        for (uint32_t i = 1; i <= ir->length; ++i) {
            if (ir->label[i] && nmerges < SF_MAX_MERGES)
                merge_id[i] = (uint8_t)(++nmerges);
        }
    }

    uint32_t ff = rb_fast_flags(s);
    const rb_class *cls_str = (const rb_class *)rb_header_of(s->core[RB_CORE_STRING]);
    rb_jit_fact velem[SF_VARR_MAX];
    memset(velem, 0, sizeof(velem));
    /* Seed facts from the sealed immediate-constant prefix [0 .. seed_pc).
     * Simple entry populates these into regs[] before reaching start_ip. */
    if (ir->is_loop && ir->tier2 && code->orig_words && code->word_count <= 4096u) {
        uint16_t hoisted[RB_JIT_MAX_SLOTS];
        memset(hoisted, 0, nreg * sizeof(uint16_t));
        uint32_t prefix_end = 0;
        int scan_ok = 1;
        for (uint32_t pc = 0; pc < (ir->start_ip << 2) && pc < code->word_count; pc += 4u) {
            uint32_t w[4];
            if (!rb_code_fetch(code, pc, w)) { scan_ok = 0; break; }
            if (w[0] == OP_JUMP || w[0] == OP_BRANCH_FALSE || w[0] == OP_BRANCH_TRUE ||
                w[0] == OP_KEY_DEFAULT || w[0] == OP_LOOP_ENTER || w[0] == OP_LOOP_LEAVE ||
                w[0] == OP_RETURN || w[0] == OP_FINISH)
                break;
            if (w[0] == OP_CONST && w[1] >= code->local_count && w[1] < nreg &&
                w[2] < code->constant_count)
                hoisted[w[1]] = (uint16_t)(w[2] + 1u);
            else if (w[0] == OP_MOVE || w[0] == OP_SELF || w[0] == OP_GET ||
                     w[0] == OP_IVAR_GET || w[0] == OP_CONSTANT || w[0] == OP_HASH ||
                     w[0] == OP_ARRAY || w[0] == OP_SEND || w[0] == OP_SUPER ||
                     w[0] == OP_TEXT_JOIN || w[0] == OP_PROC || w[0] == OP_ARG_CONVERT ||
                     w[0] == OP_CLASS || w[0] == OP_DEF || w[0] == OP_NAMED ||
                     w[0] == OP_CONSTANT_AT) {
                if (w[1] < nreg) hoisted[w[1]] = 0;
            } else if (w[0] == OP_SET) {
                if (!w[2] && w[3] < nreg) hoisted[w[3]] = 0;
            }
            prefix_end = pc + 4u;
        }
        for (uint32_t pc = prefix_end; scan_ok && pc < code->word_count; pc += 4u) {
            uint32_t w[4];
            if (!rb_code_fetch(code, pc, w)) { scan_ok = 0; break; }
            switch (w[0]) {
            case OP_MOVE: case OP_SELF: case OP_CONST: case OP_GET: case OP_IVAR_GET:
            case OP_CONSTANT: case OP_HASH: case OP_ARRAY: case OP_SEND: case OP_SUPER:
            case OP_TEXT_JOIN: case OP_PROC: case OP_ARG_CONVERT:
            case OP_CLASS: case OP_DEF: case OP_NAMED: case OP_CONSTANT_AT:
                if (w[1] < nreg) hoisted[w[1]] = 0;
                break;
            case OP_SET:
                if (!w[2] && w[3] < nreg) hoisted[w[3]] = 0;
                break;
            case OP_JUMP: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE: case OP_KEY_DEFAULT:
                if ((w[2] << 2) < prefix_end) scan_ok = 0;
                break;
            case OP_RETURN: case OP_FINISH: case OP_LOOP_ENTER: case OP_LOOP_LEAVE:
            case OP_IVAR_SET: case OP_ARG_CHECK: case OP_YIELD:
                break;
            default:
                scan_ok = 0;
                break;
            }
        }
        if (scan_ok) {
            for (uint32_t pa = code->local_count; pa < nreg; ++pa) {
                if (!hoisted[pa]) continue;
                uint16_t pb = (uint16_t)(hoisted[pa] - 1u);
                rb_value v = code->constants[pb];
                rb_jit_fact f = {0, JIT_F_CONST, pb, 0};
                if (v == RB_NIL) { f.types = JIT_T_NIL; f.flags |= JIT_F_FALSY; }
                else if (v == RB_TRUE) { f.types = JIT_T_TRUE; f.flags |= JIT_F_TRUTHY; }
                else if (v == RB_FALSE) { f.types = JIT_T_FALSE; f.flags |= JIT_F_FALSY; }
                else if (rb_is_fixnum(v)) {
                    f.types = JIT_T_FIXNUM;
                    f.flags |= JIT_F_TRUTHY | (rb_fixnum_get(v) >= 0 ? JIT_F_IMM_NONNEG : 0);
                } else if (rb_is_flonum(v)) {
                    f.types = JIT_T_FLONUM; f.flags |= JIT_F_TRUTHY;
                } else if (rb_is_symbol(v)) {
                    f.types = JIT_T_SYMBOL; f.flags |= JIT_F_TRUTHY;
                } else if (rb_type(v, RB_T_STRING)) {
                    const rb_string *str = (const rb_string *)rb_header_of(v);
                    if (str->h.klass == cls_str) {
                        f.types = JIT_T_STRING; f.flags |= JIT_F_TRUTHY;
                        if (str->flags & RB_STR_INTERNED) f.flags |= JIT_F_INTERNED;
                    }
                }
                cur[pa] = f;
            }
        }
    }
    if (!ir->is_loop && ir->start_ip == (uint32_t)(code->seed_pc >> 2)) {
        for (uint32_t p = 0; p < ir->start_ip; ++p) {
            uint32_t w = code->orig_words ? code->orig_words[p] : code->words[p];
            uint32_t pop = w & 255u, pa, pb;
            if (pop >= RB_I_PAIR) break;
            if (pop >= RB_I_AD) { pop -= RB_I_AD; pa = (w >> 8) & 255u; pb = w >> 16; }
            else { pa = (w >> 8) & 255u; pb = (w >> 16) & 255u; }
            if (pop == OP_CONST && pa < nreg && pb < code->constant_count) {
                rb_value v = code->constants[pb];
                rb_jit_fact f = {0, JIT_F_CONST, (uint16_t)pb, 0};
                if (v == RB_NIL) { f.types = JIT_T_NIL; f.flags |= JIT_F_FALSY; }
                else if (v == RB_TRUE) { f.types = JIT_T_TRUE; f.flags |= JIT_F_TRUTHY; }
                else if (v == RB_FALSE) { f.types = JIT_T_FALSE; f.flags |= JIT_F_FALSY; }
                else if (rb_is_fixnum(v)) {
                    f.types = JIT_T_FIXNUM;
                    f.flags |= JIT_F_TRUTHY | (rb_fixnum_get(v) >= 0 ? JIT_F_IMM_NONNEG : 0);
                } else if (rb_is_flonum(v)) {
                    f.types = JIT_T_FLONUM; f.flags |= JIT_F_TRUTHY;
                }
                cur[pa] = f;
            } else if (pop == OP_SELF && pa < nreg) {
                cur[pa] = (rb_jit_fact){0, 0, 0, 0};
            }
        }
    }
    if (ir->is_loop && ir->t2_licm_n) {
        for (unsigned k = 0; k < ir->t2_licm_n; ++k) {
            unsigned sl = ir->t2_licm_slot[k], kd = ir->t2_licm_kind[k];
            if (sl < nreg && !cur[sl].types) {
                cur[sl].types = kd == 1u ? JIT_T_FIXNUM : kd == 2u ? JIT_T_STRING :
                                kd == 3u ? JIT_T_ARRAY : JIT_T_HASH;
                cur[sl].flags |= JIT_F_TRUTHY;
            }
        }
    }
    int live = 1;
    int nil_cmp_dst = -1, nil_cmp_slot = -1, nil_cmp_neq = 0;
    int hk_ip = -1, hk_dst = -1, hk_recv = -1, hk_key = -1, hk_ivar = -1, hk_proven = 0;
    int last_ivar_slot = -1, last_ivar_kidx = -1;

    for (uint32_t i = 0; i < ir->length; ) {
        rb_jit_sf_op *ins = &ir->ops[i];
        ins->opt = 0;
        if (ir->label[i] && i > 0) {
            nil_cmp_dst = nil_cmp_slot = -1;
            hk_ip = -1; last_ivar_slot = -1;
            if (merge_id[i]) {
                unsigned id = merge_id[i] - 1u;
                if (merge_set[id]) {
                    if (live) {
                        for (uint32_t k = 0; k < nreg; ++k)
                            cur[k] = sf_fact_join(cur[k], merges[id][k]);
                    } else {
                        memcpy(cur, merges[id], nreg * sizeof(rb_jit_fact));
                    }
                    live = 1;
                }
            } else {
                memset(cur, 0, nreg * sizeof(rb_jit_fact));
                if (ir->is_loop && ir->t2_licm_n) {
                    for (unsigned k = 0; k < ir->t2_licm_n; ++k) {
                        unsigned sl = ir->t2_licm_slot[k], kd = ir->t2_licm_kind[k];
                        if (sl < nreg) {
                            cur[sl].types = kd == 1u ? JIT_T_FIXNUM : kd == 2u ? JIT_T_STRING :
                                            kd == 3u ? JIT_T_ARRAY : JIT_T_HASH;
                            cur[sl].flags |= JIT_F_TRUTHY;
                        }
                    }
                }
                live = 1;
            }
        }
        if (!live) { i += ins->width; continue; }

        uint16_t op = ins->op;
        uint16_t orig = (uint16_t)(i + 1u);
        switch (op) {
        case OP_FINISH:
        case OP_RETURN:
        case SF_OP_EXIT:
            live = 0;
            nil_cmp_dst = nil_cmp_slot = -1;
            hk_ip = -1; last_ivar_slot = -1;
            break;
        case OP_ARG_CONVERT: /* guarded Array splat */
        case OP_MOVE: {
            uint32_t src = ins->b, dst = ins->dst;
            if (dst != src) {
                cur[src].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
                cur[dst] = cur[src];
                if ((int)dst == nil_cmp_dst || (int)dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            }
            break;
        }
        case OP_SELF:
            cur[ins->dst] = (rb_jit_fact){0, 0, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case SF_OP_CONST_IMM: {
            rb_value v = ins->literal;
            rb_jit_fact f = {0, (uint16_t)(ins->b < code->constant_count ? JIT_F_CONST : 0),
                             ins->b, orig};
            if (v == RB_NIL) { f.types = JIT_T_NIL; f.flags |= JIT_F_FALSY; }
            else if (v == RB_TRUE) { f.types = JIT_T_TRUE; f.flags |= JIT_F_TRUTHY; }
            else if (v == RB_FALSE) { f.types = JIT_T_FALSE; f.flags |= JIT_F_FALSY; }
            else if (rb_is_fixnum(v)) {
                f.types = JIT_T_FIXNUM;
                f.flags |= JIT_F_TRUTHY | (rb_fixnum_get(v) >= 0 ? JIT_F_IMM_NONNEG : 0);
            } else if (rb_is_flonum(v)) {
                f.types = JIT_T_FLONUM; f.flags |= JIT_F_TRUTHY;
            }
            cur[ins->dst] = f;
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        }
        case SF_OP_CONST_TBL: {
            rb_value v = code->constants[ins->b];
            rb_jit_fact f = {0, JIT_F_CONST, ins->b, orig};
            if (rb_is_symbol(v)) {
                f.types = JIT_T_SYMBOL; f.flags |= JIT_F_TRUTHY;
            } else if (rb_type(v, RB_T_STRING)) {
                const rb_string *str = (const rb_string *)rb_header_of(v);
                if (str->h.klass == cls_str) {
                    f.types = JIT_T_STRING; f.flags |= JIT_F_TRUTHY;
                    if (str->flags & RB_STR_INTERNED) f.flags |= JIT_F_INTERNED;
                }
            }
            cur[ins->dst] = f;
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        }
        case SF_OP_CONST_STR:
            cur[ins->dst] = (rb_jit_fact){JIT_T_STRING, JIT_F_TRUTHY | JIT_F_FRESH, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case OP_GET:
            if (!ins->b) {
                uint32_t src = ins->c, dst = ins->dst;
                if (dst != src) {
                    cur[src].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
                    cur[dst] = cur[src];
                }
            } else {
                cur[ins->dst] = (rb_jit_fact){0, 0, 0, orig};
            }
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case OP_SET:
            if (!ins->b) {
                uint32_t src = ins->a, dst = ins->c;
                if (dst != src) {
                    cur[src].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
                    cur[dst] = cur[src];
                    if ((int)dst == nil_cmp_dst || (int)dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
                }
            } else {
                cur[ins->a].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
            }
            break;
        case OP_IVAR_GET:
            cur[ins->dst] = ins->c
                ? (rb_jit_fact){JIT_T_BOOL, 0, 0, orig}
                : (rb_jit_fact){0, 0, 0, orig};
            if (!ins->c) {
                last_ivar_slot = (int)ins->dst;
                last_ivar_kidx = (int)ins->b;
            } else if ((int)ins->dst == last_ivar_slot) last_ivar_slot = -1;
            if (hk_ip >= 0 && ((int)ins->dst == hk_key ||
                ((int)ins->dst == hk_recv && !(hk_proven && !ins->c && hk_ivar >= 0 && (int)ins->b == hk_ivar))))
                hk_ip = -1;
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case OP_IVAR_SET:
            cur[ins->a].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
            hk_ip = -1; last_ivar_slot = -1;
            break;
        case SF_OP_CLASS_MATCH:
            cur[ins->dst] = (rb_jit_fact){JIT_T_BOOL, 0, 0, orig};
            nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case SF_OP_CORE:
        case OP_CONSTANT:
            cur[ins->dst] = (rb_jit_fact){0, 0, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case OP_HASH:
            cur[ins->dst] = (rb_jit_fact){
                JIT_T_HASH, JIT_F_TRUTHY | JIT_F_FRESH | JIT_F_HASH_PLAIN, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case SF_OP_VARRAY:
            for (uint32_t k = 0; k < ins->c && k < SF_VARR_MAX; ++k) {
                velem[k] = cur[ins->b + k];
                velem[k].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
            }
            cur[ins->dst] = (rb_jit_fact){
                JIT_T_ARRAY, (uint16_t)(JIT_F_TRUTHY | JIT_F_FRESH | JIT_F_ARR_LEN),
                ins->c, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case SF_OP_VLOAD:
            cur[ins->dst] = ins->b < SF_VARR_MAX ? velem[ins->b] : (rb_jit_fact){0, 0, 0, orig};
            cur[ins->dst].origin = orig;
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case SF_OP_VNOP:
            break;
        case OP_ARRAY:
            for (uint32_t k = 0; k < ins->c; ++k)
                cur[ins->b + k].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
            cur[ins->dst] = (rb_jit_fact){
                JIT_T_ARRAY,
                (uint16_t)(JIT_F_TRUTHY | JIT_F_FRESH | (ins->c <= 255 ? JIT_F_ARR_LEN : 0)),
                ins->c, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case OP_KEY_DEFAULT:
        case OP_JUMP:
            if (ins->target > i && merge_id[ins->target])
                sf_merge_edge(merges, merge_set, merge_id[ins->target] - 1u, cur, nreg);
            if (op == OP_JUMP) live = 0;
            nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case OP_BRANCH_FALSE:
        case OP_BRANCH_TRUE: {
            int br_false = op == OP_BRANCH_FALSE;
            rb_jit_fact cf = cur[ins->a];
            int always_take = br_false ? !!(cf.flags & JIT_F_FALSY) : !!(cf.flags & JIT_F_TRUTHY);
            int never_take = br_false ? !!(cf.flags & JIT_F_TRUTHY) : !!(cf.flags & JIT_F_FALSY);
            if (always_take || never_take) {
                ins->opt |= SF_OPT_FOLD_CONST;
                ins->literal = always_take ? 1u : 0u;
            }
            /* Propagate branch edge with truthiness refinement. */
            if (!never_take && ins->target > i && merge_id[ins->target]) {
                unsigned id = merge_id[ins->target] - 1u;
                rb_jit_fact saved_a = cur[ins->a];
                rb_jit_fact saved_x = {0};
                int refine_x = (int)ins->a == nil_cmp_dst && nil_cmp_slot >= 0;
                if (refine_x) saved_x = cur[nil_cmp_slot];
                cur[ins->a].flags |= (uint16_t)(br_false ? JIT_F_FALSY : JIT_F_TRUTHY);
                if (refine_x) {
                    int x_is_nil = (br_false == nil_cmp_neq);
                    if (x_is_nil) {
                        cur[nil_cmp_slot].types = JIT_T_NIL;
                        cur[nil_cmp_slot].flags = (uint16_t)((cur[nil_cmp_slot].flags & ~JIT_F_TRUTHY) | JIT_F_FALSY);
                    } else {
                        cur[nil_cmp_slot].types &= (uint16_t)~JIT_T_NIL;
                        if (cur[nil_cmp_slot].types == JIT_T_FIXNUM)
                            cur[nil_cmp_slot].flags |= JIT_F_TRUTHY;
                    }
                }
                sf_merge_edge(merges, merge_set, id, cur, nreg);
                cur[ins->a] = saved_a;
                if (refine_x) cur[nil_cmp_slot] = saved_x;
            }
            if (always_take) {
                live = 0;
                hk_ip = -1;
            } else {
                if (hk_ip >= 0 && br_false && (int)ins->a == hk_dst) hk_proven = 1;
                else hk_ip = -1;
                cur[ins->a].flags |= (uint16_t)(br_false ? JIT_F_TRUTHY : JIT_F_FALSY);
                if ((int)ins->a == nil_cmp_dst && nil_cmp_slot >= 0) {
                    int x_is_nil = (br_false != nil_cmp_neq);
                    if (x_is_nil) {
                        cur[nil_cmp_slot].types = JIT_T_NIL;
                        cur[nil_cmp_slot].flags = (uint16_t)((cur[nil_cmp_slot].flags & ~JIT_F_TRUTHY) | JIT_F_FALSY);
                    } else {
                        cur[nil_cmp_slot].types &= (uint16_t)~JIT_T_NIL;
                        if (cur[nil_cmp_slot].types == JIT_T_FIXNUM)
                            cur[nil_cmp_slot].flags |= JIT_F_TRUTHY;
                    }
                }
            }
            nil_cmp_dst = nil_cmp_slot = -1;
            break;
        }
        case RB_Q_FIX_LT_BF:
        case RB_Q_FIX_GT_BF: {
            rb_value rv;
            if (cur[ins->a].types == JIT_T_FIXNUM) ins->opt |= SF_OPT_B_FIX;
            if (cur[ins->b].types == JIT_T_FIXNUM) ins->opt |= SF_OPT_C_FIX;
            if (sf_const_fixnum(code, cur[ins->b], &rv) &&
                (int64_t)rv >= INT32_MIN && (int64_t)rv <= INT32_MAX) {
                ins->opt |= SF_OPT_C_FIX | SF_OPT_C_IMM;
                ins->literal = rv;
            }
            /* Guards run before branch: both edges know a and b are Fixnums. */
            cur[ins->a].types = JIT_T_FIXNUM; cur[ins->a].flags |= JIT_F_TRUTHY;
            cur[ins->b].types = JIT_T_FIXNUM; cur[ins->b].flags |= JIT_F_TRUTHY;
            if (ins->target > i && merge_id[ins->target])
                sf_merge_edge(merges, merge_set, merge_id[ins->target] - 1u, cur, nreg);
            /* Fallthrough: a > b with b >= 0 proves a >= 1 (non-negative). */
            if (op == RB_Q_FIX_GT_BF && (cur[ins->b].flags & JIT_F_IMM_NONNEG))
                cur[ins->a].flags |= JIT_F_IMM_NONNEG;
            nil_cmp_dst = nil_cmp_slot = -1;
            break;
        }
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
        case RB_Q_FIX_AND: case RB_Q_FIX_OR: case RB_Q_FIX_XOR:
        case RB_Q_FIX_DIV: case RB_Q_FIX_MOD: case RB_Q_FIX_MOD_K:
        case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
        case RB_Q_FIX_GT: case RB_Q_FIX_GE: {
            rb_value rv;
            if (cur[ins->b].types == JIT_T_FIXNUM) ins->opt |= SF_OPT_B_FIX;
            if (cur[ins->c].types == JIT_T_FIXNUM) ins->opt |= SF_OPT_C_FIX;
            if (op != RB_Q_FIX_DIV && op != RB_Q_FIX_MOD && op != RB_Q_FIX_MOD_K &&
                sf_const_fixnum(code, cur[ins->c], &rv)) {
                int64_t imm = 0;
                int ok = 0;
                if (op == RB_Q_FIX_ADD || op == RB_Q_FIX_SUB) {
                    imm = (int64_t)rv - 1;
                    ok = imm >= INT32_MIN && imm <= INT32_MAX;
                } else if (op == RB_Q_FIX_MUL) {
                    imm = rb_fixnum_get(rv);
                    ok = imm >= INT32_MIN && imm <= INT32_MAX;
                } else if (op == RB_Q_FIX_XOR) {
                    imm = (int64_t)(rv ^ 1u);
                    ok = imm >= INT32_MIN && imm <= INT32_MAX;
                } else {
                    imm = (int64_t)rv;
                    ok = imm >= INT32_MIN && imm <= INT32_MAX;
                }
                if (ok) {
                    ins->opt |= SF_OPT_C_FIX | SF_OPT_C_IMM;
                    ins->literal = (uint64_t)imm;
                }
            }
            uint16_t b_nn = cur[ins->b].flags & JIT_F_IMM_NONNEG;
            uint16_t c_nn = cur[ins->c].flags & JIT_F_IMM_NONNEG;
            cur[ins->b].types = JIT_T_FIXNUM; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->c].types = JIT_T_FIXNUM; cur[ins->c].flags |= JIT_F_TRUTHY;
            if (op >= RB_Q_FIX_EQ && op <= RB_Q_FIX_GE) {
                cur[ins->dst] = (rb_jit_fact){JIT_T_BOOL, 0, 0, orig};
            } else {
                uint16_t df = JIT_F_TRUTHY;
                if ((op == RB_Q_FIX_ADD || op == RB_Q_FIX_MUL || op == RB_Q_FIX_AND ||
                     op == RB_Q_FIX_OR || op == RB_Q_FIX_XOR || op == RB_Q_FIX_MOD ||
                     op == RB_Q_FIX_MOD_K) && b_nn && c_nn)
                    df |= JIT_F_IMM_NONNEG;
                cur[ins->dst] = (rb_jit_fact){JIT_T_FIXNUM, df, 0, orig};
            }
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        }
        case RB_Q_FIX_MOD_POW2: case RB_Q_FIX_DIV_POW2:
            if (cur[ins->b].types == JIT_T_FIXNUM) ins->opt |= SF_OPT_B_FIX;
            if (cur[ins->b].flags & JIT_F_IMM_NONNEG) ins->opt |= SF_OPT_B_NONNEG;
            cur[ins->b].types = JIT_T_FIXNUM;
            cur[ins->b].flags |= JIT_F_TRUTHY | JIT_F_IMM_NONNEG;
            cur[ins->dst] = (rb_jit_fact){JIT_T_FIXNUM, JIT_F_TRUTHY | JIT_F_IMM_NONNEG, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ: {
            int is_eq = op == RB_Q_OBJ_EQ;
            nil_cmp_dst = nil_cmp_slot = -1;
            if (cur[ins->b].types == JIT_T_FIXNUM) ins->opt |= SF_OPT_B_FIX;
            if (cur[ins->b].types == JIT_T_NIL) ins->opt |= SF_OPT_B_NIL;
            if (cur[ins->c].types == JIT_T_FIXNUM) ins->opt |= SF_OPT_C_FIX;
            if (cur[ins->c].types == JIT_T_NIL) ins->opt |= SF_OPT_C_NIL;
            if (cur[ins->c].types == JIT_T_NIL) {
                if (ff & RB_FAST_NIL_CMP) ins->cond = 1;
                if (cur[ins->b].types == JIT_T_NIL) {
                    ins->opt |= SF_OPT_FOLD_CONST;
                    ins->literal = is_eq ? RB_TRUE : RB_FALSE;
                } else if (cur[ins->b].types == JIT_T_FIXNUM ||
                           (is_eq && (cur[ins->b].types == JIT_T_TRUE ||
                                      cur[ins->b].types == JIT_T_FALSE))) {
                    ins->opt |= SF_OPT_FOLD_CONST;
                    ins->literal = is_eq ? RB_FALSE : RB_TRUE;
                } else if (ins->dst != ins->b) {
                    nil_cmp_dst = (int)ins->dst;
                    nil_cmp_slot = (int)ins->b;
                    nil_cmp_neq = !is_eq;
                }
            } else {
                uint16_t bt = cur[ins->b].types;
                if (bt && ((is_eq && !(bt & ~(JIT_T_SYMBOL | JIT_T_NIL | JIT_T_TRUE | JIT_T_FALSE))) ||
                           (!is_eq && bt == JIT_T_NIL)))
                    ins->cond = 2;
                if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            }
            if (ins->opt & SF_OPT_FOLD_CONST) {
                cur[ins->dst] = (rb_jit_fact){
                    (uint16_t)(ins->literal == RB_TRUE ? JIT_T_TRUE : JIT_T_FALSE),
                    (uint16_t)(ins->literal == RB_TRUE ? JIT_F_TRUTHY : JIT_F_FALSY), 0, orig};
            } else {
                cur[ins->dst] = (rb_jit_fact){JIT_T_BOOL, 0, 0, orig};
            }
            break;
        }
        case RB_Q_STR_BYTESIZE:
            if (cur[ins->b].types == JIT_T_STRING) ins->opt |= SF_OPT_B_CLASS;
            cur[ins->b].types = JIT_T_STRING; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->dst] = (rb_jit_fact){JIT_T_FIXNUM, JIT_F_TRUTHY | JIT_F_IMM_NONNEG, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY:
            if (cur[ins->b].types == JIT_T_ARRAY) ins->opt |= SF_OPT_B_CLASS;
            cur[ins->b].types = JIT_T_ARRAY; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->dst] = op == RB_Q_ARR_LEN
                ? (rb_jit_fact){JIT_T_FIXNUM, JIT_F_TRUTHY | JIT_F_IMM_NONNEG, 0, orig}
                : (rb_jit_fact){JIT_T_BOOL, 0, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_ARR_AT: {
            rb_value iv;
            if (cur[ins->b].types == JIT_T_ARRAY) ins->opt |= SF_OPT_B_CLASS;
            if (cur[ins->c].types == JIT_T_FIXNUM) ins->opt |= SF_OPT_C_FIX;
            if (sf_const_fixnum(code, cur[ins->c], &iv)) {
                int64_t idx = rb_fixnum_get(iv);
                if (idx >= 0 && idx <= INT32_MAX) {
                    ins->opt |= SF_OPT_C_FIX | SF_OPT_C_IMM;
                    ins->literal = (uint64_t)idx;
                    if ((cur[ins->b].flags & JIT_F_ARR_LEN) && (uint64_t)idx < cur[ins->b].aux)
                        ins->opt |= SF_OPT_IN_BOUNDS;
                }
            }
            cur[ins->b].types = JIT_T_ARRAY; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->c].types = JIT_T_FIXNUM; cur[ins->c].flags |= JIT_F_TRUTHY | JIT_F_IMM_NONNEG;
            cur[ins->dst] = (rb_jit_fact){0, 0, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        }
        case RB_Q_HASH_LEN:
            if (cur[ins->b].types == JIT_T_HASH) ins->opt |= SF_OPT_B_CLASS;
            cur[ins->b].types = JIT_T_HASH; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->dst] = (rb_jit_fact){JIT_T_FIXNUM, JIT_F_TRUTHY | JIT_F_IMM_NONNEG, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_STR_ADD:
            if (cur[ins->b].types == JIT_T_STRING) {
                ins->opt |= SF_OPT_B_CLASS;
                cur[ins->dst] = (rb_jit_fact){JIT_T_STRING, JIT_F_TRUTHY, 0, orig};
            } else if (ff & RB_FAST_INT_ADD) {
                ins->cond = 1;
                cur[ins->b].types = JIT_T_STRING | JIT_T_FIXNUM;
                cur[ins->b].flags |= JIT_F_TRUTHY;
                cur[ins->dst] = (rb_jit_fact){JIT_T_STRING | JIT_T_FIXNUM, JIT_F_TRUTHY, 0, orig};
            } else {
                cur[ins->b].types = JIT_T_STRING; cur[ins->b].flags |= JIT_F_TRUTHY;
                cur[ins->dst] = (rb_jit_fact){JIT_T_STRING, JIT_F_TRUTHY, 0, orig};
            }
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_STR_EQ:
            if (cur[ins->c].types == JIT_T_NIL && (ff & RB_FAST_NIL_CMP)) {
                ins->cond = 1;
                cur[ins->dst] = (rb_jit_fact){JIT_T_BOOL, 0, 0, orig};
                if (ins->dst != ins->b) {
                    nil_cmp_dst = (int)ins->dst;
                    nil_cmp_slot = (int)ins->b;
                    nil_cmp_neq = 0;
                } else nil_cmp_dst = nil_cmp_slot = -1;
            } else {
                cur[ins->b].types = JIT_T_STRING; cur[ins->b].flags |= JIT_F_TRUTHY;
                cur[ins->dst] = (rb_jit_fact){JIT_T_BOOL, 0, 0, orig};
                if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            }
            break;
        case RB_Q_HASH_GET:
            if (hk_ip >= 0 && hk_proven && (int)ins->b == hk_recv && (int)ins->c == hk_key) {
                ir->ops[hk_ip].cond = 1;
                ins->op = SF_OP_HASH_CACHED;
                hk_ip = -1;
                cur[ins->dst] = (rb_jit_fact){0, 0, 0, orig};
                if ((int)ins->dst == last_ivar_slot) last_ivar_slot = -1;
                if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
                break;
            }
            hk_ip = -1;
            if (cur[ins->b].types == JIT_T_HASH) ins->opt |= SF_OPT_B_CLASS;
            sf_tag_hash_key(code, ff, cur[ins->c], ins);
            cur[ins->b].types = JIT_T_HASH; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->dst] = (rb_jit_fact){0, 0, 0, orig};
            if ((int)ins->dst == last_ivar_slot) last_ivar_slot = -1;
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_HASH_KEY:
            if (cur[ins->b].types == JIT_T_HASH) ins->opt |= SF_OPT_B_CLASS;
            sf_tag_hash_key(code, ff, cur[ins->c], ins);
            cur[ins->b].types = JIT_T_HASH; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->dst] = (rb_jit_fact){JIT_T_BOOL, 0, 0, orig};
            hk_ip = (int)i; hk_dst = (int)ins->dst; hk_recv = (int)ins->b; hk_key = (int)ins->c;
            hk_ivar = (int)ins->b == last_ivar_slot ? last_ivar_kidx : -1;
            hk_proven = 0;
            if ((int)ins->dst == last_ivar_slot) last_ivar_slot = -1;
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_HASH_SET: {
            uint32_t recv = ins->b, key = ins->c, val = ins->c + 1u;
            rb_jit_fact rf = cur[recv], kf = cur[key], vf = cur[val];
            if (rf.types == JIT_T_HASH) ins->opt |= SF_OPT_B_CLASS;
            sf_tag_hash_key(code, ff, kf, ins);
            int key_ok = !!(ins->opt & (SF_OPT_KEY_SYM | SF_OPT_KEY_INTERNED | SF_OPT_KEY_FIX));
            int fresh_ok = (rf.flags & (JIT_F_FRESH | JIT_F_HASH_PLAIN)) == (JIT_F_FRESH | JIT_F_HASH_PLAIN)
                           && key != recv && val != recv && key_ok;
            cur[key].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
            cur[val].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
            if (fresh_ok && rf.aux == 0) {
                ins->opt |= SF_OPT_HASH_FRESH0;
                cur[recv].aux = (kf.flags & JIT_F_CONST) ? (uint16_t)(kf.aux + 1u) : UINT16_MAX;
            } else if (fresh_ok && rf.aux > 0 && rf.aux < UINT16_MAX &&
                       (kf.flags & JIT_F_CONST) && sf_distinct_keys(code, (uint16_t)(rf.aux - 1u), kf.aux)) {
                ins->opt |= SF_OPT_HASH_FRESH1;
                cur[recv].flags &= (uint16_t)~JIT_F_HASH_PLAIN;
                cur[recv].aux = 0;
            } else {
                sf_invalidate_heap(cur, nreg, JIT_F_HASH_PLAIN, UINT32_MAX);
                cur[recv].flags &= (uint16_t)~JIT_F_HASH_PLAIN;
            }
            cur[recv].types = JIT_T_HASH; cur[recv].flags |= JIT_F_TRUTHY;
            if (ins->dst != val) {
                vf.flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
                cur[ins->dst] = vf;
            }
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        }
        case RB_Q_ARR_SET: {
            uint32_t recv = ins->b, idx = ins->c, val = ins->c + 1u;
            rb_jit_fact vf = cur[val];
            if (cur[recv].types == JIT_T_ARRAY) ins->opt |= SF_OPT_B_CLASS;
            if (cur[idx].types == JIT_T_FIXNUM) ins->opt |= SF_OPT_C_FIX;
            cur[val].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
            cur[recv].types = JIT_T_ARRAY; cur[recv].flags |= JIT_F_TRUTHY;
            cur[idx].types = JIT_T_FIXNUM; cur[idx].flags |= JIT_F_TRUTHY;
            if (ins->dst != val) {
                vf.flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
                cur[ins->dst] = vf;
            }
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        }
        case RB_Q_ARR_PUSH:
            if (cur[ins->b].types == JIT_T_ARRAY) ins->opt |= SF_OPT_B_CLASS;
            for (uint32_t k = 0; k < ins->c; ++k)
                cur[ins->a + k].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
            sf_invalidate_heap(cur, nreg, JIT_F_ARR_LEN, UINT32_MAX);
            cur[ins->b].types = JIT_T_ARRAY; cur[ins->b].flags |= JIT_F_TRUTHY;
            if (ins->dst != ins->b) {
                cur[ins->b].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
                cur[ins->dst] = cur[ins->b];
            }
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_ARR_POP:
            if (cur[ins->b].types == JIT_T_ARRAY) ins->opt |= SF_OPT_B_CLASS;
            sf_invalidate_heap(cur, nreg, JIT_F_ARR_LEN, UINT32_MAX);
            cur[ins->b].types = JIT_T_ARRAY; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->dst] = (rb_jit_fact){0, 0, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case SF_OP_LEAF: {
            uint8_t eff = ins->cond, ret_kind = ins->target;
            rb_jit_fact rf = cur[ins->b];
            if (eff & (RB_LEAF_EFF_MUTATES | RB_LEAF_EFF_INVALIDATE)) {
                sf_invalidate_heap(cur, nreg, JIT_F_MUTABLE, UINT32_MAX);
                hk_ip = -1; last_ivar_slot = -1;
            }
            if (eff & RB_LEAF_EFF_MUTATES) {
                for (int16_t k = 0; k < ins->field_slot; ++k)
                    cur[ins->a + (uint32_t)k].flags &= (uint16_t)~(JIT_F_FRESH | JIT_F_HASH_PLAIN);
            }
            if (ret_kind == RB_LEAF_RET_FIXNUM) {
                cur[ins->dst] = (rb_jit_fact){JIT_T_FIXNUM, JIT_F_TRUTHY, 0, orig};
            } else if (ret_kind == RB_LEAF_RET_BOOL) {
                cur[ins->dst] = (rb_jit_fact){JIT_T_BOOL, 0, 0, orig};
            } else if (ret_kind == RB_LEAF_RET_STRING) {
                if (rf.types == JIT_T_FIXNUM || rf.types == JIT_T_SYMBOL)
                    cur[ins->dst] = (rb_jit_fact){JIT_T_STRING, JIT_F_TRUTHY | JIT_F_FRESH, 0, orig};
                else if (rf.types == JIT_T_STRING)
                    cur[ins->dst] = (rb_jit_fact){JIT_T_STRING, JIT_F_TRUTHY, 0, orig};
                else
                    cur[ins->dst] = (rb_jit_fact){0, JIT_F_TRUTHY, 0, orig};
            } else if (ret_kind == RB_LEAF_RET_FLOAT) {
                cur[ins->dst] = (rb_jit_fact){0, JIT_F_TRUTHY, 0, orig};
            } else {
                cur[ins->dst] = (rb_jit_fact){0, 0, 0, orig};
            }
            if ((int)ins->dst == last_ivar_slot) last_ivar_slot = -1;
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        }
        case SF_OP_CALL_RUBY:
        case SF_OP_TAIL_SELF:
            sf_invalidate_heap(cur, nreg, JIT_F_MUTABLE, UINT32_MAX);
            cur[ins->dst] = (rb_jit_fact){0, 0, 0, orig};
            hk_ip = -1; last_ivar_slot = -1;
            nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_SEND_RUBY:
            /* The guarded reader has no stores or Ruby reentry. Its
             * arithmetic arms check every operand and overflow first. */
            cur[ins->dst] = ir->reader.n > 1
                ? (rb_jit_fact){JIT_T_FIXNUM, JIT_F_TRUTHY, 0, orig}
                : (rb_jit_fact){0, 0, 0, orig};
            hk_ip = -1; last_ivar_slot = -1;
            nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_CLASS_NEW:
            sf_invalidate_heap(cur, nreg, JIT_F_MUTABLE, UINT32_MAX);
            cur[ins->dst] = (rb_jit_fact){JIT_T_OBJECT, JIT_F_TRUTHY, 0, orig};
            hk_ip = -1; last_ivar_slot = -1;
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_INT_TOF:
            cur[ins->b].types = JIT_T_FIXNUM; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->dst] = (rb_jit_fact){JIT_T_FLONUM, JIT_F_TRUTHY, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_FLT_TOI:
            cur[ins->b].types = JIT_T_FLONUM; cur[ins->b].flags |= JIT_F_TRUTHY;
            cur[ins->dst] = (rb_jit_fact){JIT_T_FIXNUM, JIT_F_TRUTHY, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        case RB_Q_FLT_ADD: case RB_Q_FLT_SUB: case RB_Q_FLT_MUL: case RB_Q_FLT_ABS:
            cur[ins->b].types = JIT_T_FLONUM; cur[ins->b].flags |= JIT_F_TRUTHY;
            if (op != RB_Q_FLT_ABS) {
                cur[ins->c].types = JIT_T_FLONUM | JIT_T_FIXNUM;
                cur[ins->c].flags |= JIT_F_TRUTHY;
            }
            cur[ins->dst] = (rb_jit_fact){JIT_T_FLONUM, JIT_F_TRUTHY, 0, orig};
            if ((int)ins->dst == nil_cmp_dst || (int)ins->dst == nil_cmp_slot) nil_cmp_dst = nil_cmp_slot = -1;
            break;
        default:
            break;
        }
        if (op != RB_Q_HASH_KEY && op != OP_BRANCH_FALSE && op != OP_IVAR_GET && op != RB_Q_HASH_GET) {
            hk_ip = -1;
            if (op != OP_MOVE && op != OP_GET && op != SF_OP_CONST_IMM && op != SF_OP_CONST_TBL)
                last_ivar_slot = -1;
        }
        i += ins->width;
    }
}

static int sf_op_can_guard(const rb_jit_sf_op *ins) {
    switch (ins->op) {
    case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
    case RB_Q_FIX_DIV: case RB_Q_FIX_MOD: case RB_Q_FIX_MOD_K:
        return 1;
    case RB_Q_FIX_AND: case RB_Q_FIX_OR: case RB_Q_FIX_XOR:
    case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
    case RB_Q_FIX_GT: case RB_Q_FIX_GE:
        return (ins->opt & (SF_OPT_B_FIX | SF_OPT_C_FIX)) != (SF_OPT_B_FIX | SF_OPT_C_FIX);
    case RB_Q_FIX_MOD_POW2: case RB_Q_FIX_DIV_POW2:
        return (ins->opt & (SF_OPT_B_FIX | SF_OPT_B_NONNEG)) != (SF_OPT_B_FIX | SF_OPT_B_NONNEG);
    case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ:
        return !(ins->opt & SF_OPT_FOLD_CONST) && !ins->cond;
    case RB_Q_STR_BYTESIZE: case RB_Q_HASH_LEN: case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY:
        return !(ins->opt & SF_OPT_B_CLASS);
    case RB_Q_ARR_AT:
        return (ins->opt & (SF_OPT_B_CLASS | SF_OPT_IN_BOUNDS)) != (SF_OPT_B_CLASS | SF_OPT_IN_BOUNDS);
    default:
        return 0;
    }
}

/* Local scalar replacement for one straight-line, non-escaping Array literal
 * ending at OP_FINISH (directly or via OP_JUMP) without side effects. Tracks
 * register copies (e.g. OP_ARRAY tmp; OP_SET tmp, 0, local) and materializes
 * one shared Array into all live alias slots if a guard/overflow exits early. */
static RB_JIT_COMPILER int sf_single_consumer(const rb_code *code, unsigned slot, unsigned user) {
    if (slot < code->local_count || !code->orig_words || code->word_count > 4096) return 0;
    for (uint32_t pc = 0; pc < code->word_count; pc += 4) {
        uint32_t w[4];
        if (!rb_code_fetch(code, pc, w)) return 0;
        switch (w[0]) {
        case OP_SEND: {
            if (w[3] > code->metadata_bytes || code->metadata_bytes - w[3] < sizeof(rb_site))
                return 0;
            const rb_site *sp = (const rb_site *)(code->metadata + w[3]);
            if ((sp->flags & ~1u) || (slot >= sp->args && slot - sp->args < sp->argc) ||
                (w[2] == slot && pc != user * 4)) return 0;
            break;
        }
        case OP_ARRAY:
            if (slot >= w[2] && slot - w[2] < w[3]) return 0;
            break;
        case OP_GET: if (!w[2] && w[3] == slot) return 0; break;
        case OP_MOVE: if (w[2] == slot) return 0; break;
        case OP_SET: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE: case OP_RETURN:
        case OP_FINISH: case OP_LOOP_ENTER: case OP_LOOP_LEAVE: case OP_IVAR_SET:
            if (w[1] == slot) return 0;
            break;
        case OP_SELF: case OP_CONST: case OP_JUMP: case OP_IVAR_GET: case OP_CONSTANT:
            break;
        default: return 0;
        }
    }
    return 1;
}

static RB_JIT_COMPILER int sf_dead_outside(const rb_code *code, unsigned slot,
                                           uint32_t keep_start, uint32_t keep_end) {
    if (slot >= code->register_count || !code->orig_words || code->word_count > 4096)
        return 0;
    int is_local = slot < code->local_count;
    for (uint32_t pc = 0; pc < code->word_count; pc += 4) {
        uint32_t w[4];
        if (!rb_code_fetch(code, pc, w)) return 0;
        if (w[0] == OP_PROC || w[0] == OP_YIELD) return 0;
        uint32_t ip = pc >> 2;
        if (ip >= keep_start && ip < keep_end) continue;
        switch (w[0]) {
        case OP_SEND: {
            if (w[3] > code->metadata_bytes || code->metadata_bytes - w[3] < sizeof(rb_site))
                return 0;
            const rb_site *sp = (const rb_site *)(code->metadata + w[3]);
            if (is_local && (sp->flags & 1u) && !sp->argc) return 0;
            if ((slot >= sp->args && slot - sp->args < sp->argc) || w[2] == slot) return 0;
            break;
        }
        case OP_SUPER: {
            if (w[2] > code->metadata_bytes || code->metadata_bytes - w[2] < sizeof(rb_site))
                return 0;
            const rb_site *sp = (const rb_site *)(code->metadata + w[2]);
            if (slot >= sp->args && slot - sp->args < sp->argc) return 0;
            break;
        }
        case OP_ARRAY: case OP_TEXT_JOIN:
            if (slot >= w[2] && slot - w[2] < w[3]) return 0;
            break;
        case OP_GET: if (!w[2] && w[3] == slot) return 0; break;
        case OP_MOVE: case OP_ARG_CONVERT: case OP_ARG_CHECK: case OP_CONSTANT_AT:
            if (w[2] == slot) return 0;
            break;
        case OP_SET: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE: case OP_RETURN:
        case OP_FINISH: case OP_LOOP_ENTER: case OP_LOOP_LEAVE: case OP_IVAR_SET:
        case OP_KEY_DEFAULT: case OP_NAMED:
            if (w[1] == slot) return 0;
            break;
        case OP_SELF: case OP_CONST: case OP_JUMP: case OP_IVAR_GET:
        case OP_CONSTANT: case OP_HASH: case OP_CLASS: case OP_DEF:
            break;
        default:
            return 0;
        }
    }
    return 1;
}

static RB_JIT_COMPILER unsigned sf_alias_types(rb_jit_sf_ir *ir, unsigned nreg) {
    unsigned opportunities = 0;
    uint16_t value[RB_JIT_MAX_SLOTS];
    uint8_t fix[RB_JIT_MAX_SLOTS + RB_JIT_SF_INSNS];
    int reset = 1;
    for (unsigned i = 0; i < ir->length; i += ir->ops[i].width) {
        rb_jit_sf_op *op = &ir->ops[i];
        unsigned k = op->op;
        if (reset || ir->label[i]) {
            for (unsigned j = 0; j < nreg; ++j) value[j] = (uint16_t)j;
            memset(fix, 0, sizeof(fix));
            reset = 0;
        }
        if (k == OP_MOVE || (k == OP_GET && !op->b)) {
            value[op->dst] = value[k == OP_MOVE ? op->b : op->c];
        } else if (k == OP_SET && !op->b) {
            value[op->c] = value[op->a];
        } else if ((k >= RB_Q_FIX_ADD && k <= RB_Q_FIX_GE) || k == RB_Q_FIX_MOD_K) {
            unsigned left = value[op->b], right = value[op->c];
            unsigned mask = SF_OPT_B_FIX | SF_OPT_C_FIX, before = op->opt & mask;
            unsigned after = before | (fix[left] ? SF_OPT_B_FIX : 0u) |
                             (fix[right] ? SF_OPT_C_FIX : 0u);
            if (after != before) {
                ++opportunities;
                op->opt |= (uint16_t)after;
            }
            fix[left] = fix[right] = 1;
            value[op->dst] = (uint16_t)(nreg + i);
            fix[nreg + i] = (uint8_t)(k < RB_Q_FIX_EQ || k == RB_Q_FIX_MOD_K);
        } else if (k == SF_OP_CONST_IMM || k == SF_OP_CONST_TBL || k == OP_SELF ||
                   k == SF_OP_VLOAD || k == RB_Q_FIX_DIV_POW2 || k == RB_Q_FIX_MOD_POW2) {
            value[op->dst] = (uint16_t)(nreg + i);
        } else {
            reset = 1;
        }
    }
    return opportunities;
}

static RB_JIT_COMPILER void sf_scalar_replace_arrays(rb_state *s, rb_jit_sf_ir *ir, const rb_code *code) {
    int bounded = ir->tier2 && !(s->flags & RB_STRESS);
    if ((ir->is_loop && !bounded) || ir->has_tail || s->heap_limit != SIZE_MAX || rb_gc_observed) return;
    for (uint32_t ai = 0; ai < ir->length; ) {
        rb_jit_sf_op *a_ins = &ir->ops[ai];
        if (a_ins->op == OP_ARRAY && a_ins->c <= SF_VARR_MAX) {
            uint8_t count = (uint8_t)a_ins->c;
            rb_jit_slots vset = {0}, gset = {0};
            jit_slot_mark(&vset, a_ins->dst);
            int ok = 1, saw_use = 0, has_gset = 0;
            uint32_t finish_ip = 0, last_vread_end = 0;
            rb_jit_slots last_vread_vset = {0}, last_vread_gset = {0};
            int last_vread_has_gset = 0;
            uint8_t rewrite[RB_JIT_SF_INSNS];
            memset(rewrite, 0, ir->length); /* 1=VLOAD, 2=LEN, 3=EMPTY, 4=VNOP */

            /* Pre-scan last read position of each temporary slot inside the block
             * so dead compiler temps (e.g. OP_ARRAY tmp; OP_SET tmp, 0, local) are
             * excluded from live alias snapshots at downstream guard points. */
            uint8_t last_use[RB_JIT_MAX_SLOTS];
            memset(last_use, 0, code->register_count);
            for (uint32_t j = ai + a_ins->width; j < ir->length; ) {
                const rb_jit_sf_op *ins = &ir->ops[j];
                uint16_t op = ins->op;
                if (ir->label[j]) break;
                switch (op) {
                case OP_MOVE: last_use[ins->b] = (uint8_t)j; break;
                case OP_GET: if (!ins->b) last_use[ins->c] = (uint8_t)j; break;
                case OP_SET: last_use[ins->a] = (uint8_t)j; break;
                case OP_FINISH: last_use[ins->a] = (uint8_t)j; break;
                case OP_JUMP:
                    if (ins->target < ir->length && ir->ops[ins->target].op == OP_FINISH)
                        last_use[ir->ops[ins->target].a] = (uint8_t)j;
                    break;
                case RB_Q_ARR_AT:
                case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
                case RB_Q_FIX_DIV: case RB_Q_FIX_MOD: case RB_Q_FIX_MOD_K:
                case RB_Q_FIX_AND: case RB_Q_FIX_OR: case RB_Q_FIX_XOR:
                case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
                case RB_Q_FIX_GT: case RB_Q_FIX_GE:
                case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ:
                    last_use[ins->b] = (uint8_t)j;
                    last_use[ins->c] = (uint8_t)j;
                    break;
                case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY:
                case RB_Q_FIX_MOD_POW2: case RB_Q_FIX_DIV_POW2:
                case RB_Q_STR_BYTESIZE: case RB_Q_HASH_LEN:
                    last_use[ins->b] = (uint8_t)j;
                    break;
                default: break;
                }
                if (op == OP_FINISH || op == OP_JUMP) break;
                j += ins->width;
            }

            for (uint32_t j = ai + a_ins->width; j < ir->length; ) {
                const rb_jit_sf_op *ins = &ir->ops[j];
                uint16_t op = ins->op;
                if (bounded && saw_use && !has_gset) {
                    const rb_jit_slots empty = {0};
                    if (!memcmp(&vset, &empty, sizeof(vset))) { finish_ip = j; break; }
                }
                if (ir->label[j]) { ok = 0; break; }
                if (op == OP_FINISH) {
                    if (jit_slot_has(&vset, ins->a)) { ok = 0; break; }
                    finish_ip = j;
                    break;
                }
                if (op == OP_JUMP && ins->target < ir->length &&
                    ir->ops[ins->target].op == OP_FINISH &&
                    !jit_slot_has(&vset, ir->ops[ins->target].a)) {
                    finish_ip = j;
                    break;
                }
                int uses_v = 0, dst = -1;
                switch (op) {
                case OP_MOVE:
                    if (jit_slot_has(&vset, ins->b)) {
                        jit_slot_mark(&vset, ins->dst);
                        rewrite[j] = 4;
                        j += ins->width;
                        continue;
                    }
                    dst = ins->dst;
                    break;
                case OP_GET:
                    if (ins->b) { ok = 0; break; }
                    if (jit_slot_has(&vset, ins->c)) {
                        jit_slot_mark(&vset, ins->dst);
                        rewrite[j] = 4;
                        j += ins->width;
                        continue;
                    }
                    dst = ins->dst;
                    break;
                case OP_SET:
                    if (ins->b) { ok = 0; break; }
                    if (jit_slot_has(&vset, ins->a)) {
                        jit_slot_mark(&vset, ins->c);
                        rewrite[j] = 4;
                        j += ins->width;
                        continue;
                    }
                    dst = ins->c;
                    break;
                case OP_SELF: case SF_OP_CONST_IMM: case SF_OP_CONST_TBL:
                    dst = ins->dst;
                    break;
                case RB_Q_ARR_AT:
                    if (jit_slot_has(&vset, ins->b) && !jit_slot_has(&vset, ins->c) &&
                        (ins->opt & SF_OPT_IN_BOUNDS) && ins->literal < count) {
                        saw_use = 1;
                        rewrite[j] = 1;
                        jit_slot_clear(&vset, ins->dst);
                        if (bounded && ins->b == a_ins->dst &&
                            sf_single_consumer(code, ins->b, ir->start_ip + j))
                            jit_slot_clear(&vset, ins->b);
                        if (bounded && ir->is_loop) {
                            last_vread_end = j + ins->width;
                            last_vread_vset = vset;
                            last_vread_gset = gset;
                            last_vread_has_gset = has_gset;
                        }
                        j += ins->width;
                        continue;
                    }
                    uses_v = jit_slot_has(&vset, ins->b) || jit_slot_has(&vset, ins->c);
                    dst = ins->dst;
                    break;
                case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY:
                    if (jit_slot_has(&vset, ins->b)) {
                        saw_use = 1;
                        rewrite[j] = (uint8_t)(op == RB_Q_ARR_LEN ? 2 : 3);
                        jit_slot_clear(&vset, ins->dst);
                        if (bounded && ins->b == a_ins->dst &&
                            sf_single_consumer(code, ins->b, ir->start_ip + j))
                            jit_slot_clear(&vset, ins->b);
                        if (bounded && ir->is_loop) {
                            last_vread_end = j + ins->width;
                            last_vread_vset = vset;
                            last_vread_gset = gset;
                            last_vread_has_gset = has_gset;
                        }
                        j += ins->width;
                        continue;
                    }
                    dst = ins->dst;
                    break;
                case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
                case RB_Q_FIX_DIV: case RB_Q_FIX_MOD: case RB_Q_FIX_MOD_K:
                case RB_Q_FIX_AND: case RB_Q_FIX_OR: case RB_Q_FIX_XOR:
                case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
                case RB_Q_FIX_GT: case RB_Q_FIX_GE:
                case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ:
                    uses_v = jit_slot_has(&vset, ins->b) || jit_slot_has(&vset, ins->c);
                    dst = ins->dst;
                    break;
                case RB_Q_FIX_MOD_POW2: case RB_Q_FIX_DIV_POW2:
                case RB_Q_STR_BYTESIZE: case RB_Q_HASH_LEN:
                    uses_v = jit_slot_has(&vset, ins->b);
                    dst = ins->dst;
                    break;
                default:
                    ok = 0;
                    break;
                }
                if (!ok || uses_v) { ok = 0; break; }
                /* Snapshot live alias set at every guard/overflow point before dst write.
                 * Dead temporaries (>= local_count with last_use < j) need not materialize. */
                if (sf_op_can_guard(ins)) {
                    rb_jit_slots live_v = vset;
                    for (unsigned k = code->local_count; k < code->register_count; ++k)
                        if (jit_slot_has(&live_v, k) && last_use[k] < j)
                            jit_slot_clear(&live_v, k);
                    if (!has_gset) { gset = live_v; has_gset = 1; }
                    else if (memcmp(&gset, &live_v, sizeof(live_v))) { ok = 0; break; }
                }
                if (dst >= 0) jit_slot_clear(&vset, (unsigned)dst);
                j += ins->width;
            }
            if (bounded && ir->is_loop) {
                const rb_jit_slots empty = {0};
                if (has_gset || memcmp(&vset, &empty, sizeof(vset))) {
                    if (saw_use && last_vread_end > ai && !(ir->flags & SF_META_OUTER)) {
                        int all_dead = 1;
                        for (unsigned k = 0; k < code->register_count; ++k) {
                            if (!jit_slot_has(&last_vread_vset, k)) continue;
                            if (k >= code->local_count) {
                                if (last_use[k] < last_vread_end) continue;
                                all_dead = 0;
                                break;
                            }
                            if (!sf_dead_outside(code, k, ir->start_ip + ai, ir->start_ip + last_vread_end)) {
                                all_dead = 0;
                                break;
                            }
                        }
                        if (all_dead) {
                            ok = 1;
                            finish_ip = last_vread_end;
                            gset = last_vread_gset;
                            has_gset = last_vread_has_gset;
                        } else ok = 0;
                    } else ok = 0;
                }
            }
            if (ok && saw_use && finish_ip > ai) {
                uint8_t aliases[SF_VARR_ALIASES];
                uint8_t nalias = 0;
                if (has_gset) {
                    for (unsigned k = 0; k < code->register_count; ++k) {
                        if (!jit_slot_has(&gset, k)) continue;
                        if (nalias >= SF_VARR_ALIASES) { ok = 0; break; }
                        aliases[nalias++] = (uint8_t)k;
                    }
                }
                if (ok) {
                    a_ins->op = SF_OP_VARRAY;
                    for (uint32_t j = ai + a_ins->width; j < finish_ip; ) {
                        rb_jit_sf_op *ins = &ir->ops[j];
                        if (rewrite[j] == 1) {
                            ins->op = SF_OP_VLOAD;
                            ins->b = (uint16_t)ins->literal;
                        } else if (rewrite[j] == 2) {
                            ins->op = SF_OP_CONST_IMM;
                            ins->b = UINT16_MAX;
                            ins->literal = rb_fixnum(count);
                        } else if (rewrite[j] == 3) {
                            ins->op = SF_OP_CONST_IMM;
                            ins->b = UINT16_MAX;
                            ins->literal = count ? RB_FALSE : RB_TRUE;
                        } else if (rewrite[j] == 4) {
                            ins->op = SF_OP_VNOP;
                        }
                        j += ins->width;
                    }
                    ir->flags |= SF_META_VIRTUAL;
                    ir->varr_count = count;
                    ir->varr_ip = (uint8_t)ai;
                    ir->varr_end = (uint8_t)finish_ip;
                    ir->varr_nalias = nalias;
                    for (uint8_t k = 0; k < nalias; ++k) ir->varr_alias[k] = aliases[k];
                    /* Re-run fact propagation so VLOAD forwards each element's proven
                     * Fixnum/type facts into downstream arithmetic and comparisons. */
                    sf_propagate_facts(s, ir, code);
                    return;
                }
            }
        }
        ai += a_ins->width;
    }
}

/* Borrow the pure-loop reader proof for one send in an allocating loop.
 * A warm field IC supplies a candidate layout only. The generated code
 * guards the actual receiver and shape after every intervening store. */
static int sf_reader(rb_state *s, rb_jit_sf_ir *ir, const rb_code *caller,
                     unsigned ordinal, unsigned pc) {
    if (!ir->is_loop || ir->reader_shape || caller->ic_epoch != s->quick_epoch ||
        ordinal >= caller->ic_count) return 0;
    const rb_site *sp = &((const rb_site *)caller->metadata)[ordinal];
    const rb_site_ic *ic = &caller->ics[ordinal];
    const rb_code *target = ic->target;
    if (sp->argc || (sp->flags & ~1u) || !ic->klass || !target ||
        !target->init_regs || target->word_count - target->seed_pc > 4u * RB_JIT_READER_INSNS)
        return 0;
    for (unsigned j = target->seed_pc >> 2; j < target->word_count >> 2; ++j) {
        uint32_t w = target->words[j];
        if ((w & 255u) != OP_IVAR_GET || (w >> 16) >= target->constant_count) continue;
        unsigned name = w >> 16;
        const rb_ivar_cache *field = &s->ivar_cache[(target->site_base + name) & (RB_IVAR_CACHE_SIZE - 1)];
        if (field->epoch != s->shape_epoch || !field->shape || field->name != target->constants[name])
            continue;
        rb_jit_inline_method reader = {0};
        if (!inline_reader(s, target, field->shape, 0, &reader, NULL, NULL, NULL) ||
            !jit_key(s, target, &ir->reader_key)) return 0;
        ir->reader = reader;
        ir->reader_shape = field->shape->id;
        ir->reader_pc = (uint8_t)pc;
        return 1;
    }
    return 0;
}

/* The preceding load has a known core class for this lexical scope and
 * lookup epoch. A branch into the send would bypass that proof. */
static int sf_class_case(rb_state *s, const rb_code *code, const rb_jit_sf_ir *ir,
                         unsigned i, unsigned receiver, const rb_site *sp) {
    if (!i || ir->label[i] || ir->ops[i - 1].op != SF_OP_CORE ||
        ir->ops[i - 1].dst != receiver || sp->argc != 1 || sp->flags ||
        sp->args >= code->register_count || sp->selector >= code->constant_count ||
        code->constants[sp->selector] != s->core[RB_CORE_CASE_EQ_SELECTOR]) return 0;
    rb_value klass = s->core[ir->ops[i - 1].b];
    if (((const rb_class *)rb_header_of(klass))->superclass !=
        (const rb_class *)rb_header_of(s->core[RB_CORE_OBJECT])) return 0;
    rb_ancestor *origin = rb_lookup_class(s, klass)->lookup_head;
    rb_method *entry = rb_lookup_chain(&origin, s->core[RB_CORE_CASE_EQ_SELECTOR]);
    rb_method *body = rb_method_body(entry, &origin);
    return body && !entry->visibility && !body->code && body->builtin_id == B_MODULE_MATCH;
}

#if RB_JIT_LEAF_OPS
/* True if register `slot` at IR index `cur_i` is definitely loaded from a Float constant. */
static int sf_is_const_float(const rb_code *code, const rb_jit_sf_ir *ir,
                             uint32_t cur_i, uint32_t slot) {
    for (uint32_t j = cur_i; j > 0; ) {
        if (ir->label[j]) break;
        --j;
        const rb_jit_sf_op *op = &ir->ops[j];
        if (!op->width) continue;
        if (op->op == SF_OP_CONST_IMM && op->dst == slot)
            return rb_is_flonum(op->literal);
        if (op->op == SF_OP_CONST_TBL && op->dst == slot)
            return op->b < code->constant_count && rb_type(code->constants[op->b], RB_T_FLOAT);
        if (op->op == OP_SET && !op->b && op->c == slot) return 0;
        if (op->op != OP_FINISH && op->op != OP_RETURN && op->op != SF_OP_EXIT &&
            op->op != OP_JUMP && op->op != OP_BRANCH_FALSE && op->op != OP_BRANCH_TRUE &&
            op->op != OP_KEY_DEFAULT && op->op != OP_IVAR_SET &&
            op->op != RB_Q_FIX_LT_BF && op->op != RB_Q_FIX_GT_BF && op->dst == slot)
            return 0;
    }
    if (slot >= code->local_count) {
        const uint32_t *words = code->orig_words ? code->orig_words : code->words;
        uint32_t end = code->seed_pc >> 2;
        for (uint32_t p = 0; p < end; ++p) {
            uint32_t w = words[p], pop = w & 255u, pa, pb;
            if (pop >= RB_I_PAIR) break;
            if (pop >= RB_I_AD) { pop -= RB_I_AD; pa = (w >> 8) & 255u; pb = w >> 16; }
            else { pa = (w >> 8) & 255u; pb = (w >> 16) & 255u; }
            if (pop == OP_CONST && pa == slot && pb < code->constant_count) {
                rb_value v = code->constants[pb];
                return rb_is_flonum(v) || rb_type(v, RB_T_FLOAT);
            }
        }
    }
    return 0;
}

/* Admit a plain positional OP_SEND for generic SF_OP_LEAF dispatch when at
 * least one core class maps its selector to an unquickened leaf builtin, or
 * for the two non-quickening mixed numeric forms (Fixnum <op> const Float,
 * and warm Float == nil), while computing the conservative effect and return
 * type union across core classes. */
static int sf_probe_leaf(const rb_state *s, const rb_code *code, const rb_jit_sf_ir *ir,
                         uint32_t cur_i, uint32_t send_ip, uint32_t ordinal,
                         const rb_site *sp, uint8_t *out_eff, uint8_t *out_ret) {
    static const uint8_t core_ids[] = {
        RB_CORE_INTEGER, RB_CORE_FLOAT, RB_CORE_STRING, RB_CORE_SYMBOL,
        RB_CORE_ARRAY, RB_CORE_HASH, RB_CORE_RANGE, RB_CORE_PROC,
        RB_CORE_ENUMERATOR, RB_CORE_FIBER, RB_CORE_STOP_ITERATION,
        RB_CORE_NIL_CLASS, RB_CORE_TRUE_CLASS, RB_CORE_FALSE_CLASS,
        RB_CORE_MODULE, RB_CORE_OBJECT, RB_CORE_BASIC_OBJECT
    };
    if (send_ip >= 65536u || sp->argc > 3 ||
        (sp->flags & ~(1u | RB_ARGS_TEXT | RB_TEXT_CHAIN)) ||
        sp->args > code->register_count || sp->argc > code->register_count - sp->args ||
        sp->selector >= code->constant_count)
        return 0;
    rb_value selector = code->constants[sp->selector];
    if (!rb_is_symbol(selector)) return 0;
    int admitted = 0, ret_set = 0, float_rhs = -1;
    uint8_t eff_union = 0, ret_common = RB_LEAF_RET_ANY;
#if RB_CALL_CACHE_SIZE
    uint32_t send_pc = send_ip << 2;
    uint32_t lookup_flags = (sp->flags & ~(RB_ARGS_TEXT | RB_TEXT_CHAIN)) | RB_CACHE_SITE;
#else
    (void)ordinal;
#endif
    for (unsigned ci = 0; ci < sizeof(core_ids); ++ci) {
        uint8_t cid = core_ids[ci];
        rb_class *k = (rb_class *)rb_header_of(s->core[cid]);
        rb_ancestor *origin = k->lookup_head;
        rb_method *entry = rb_lookup_chain(&origin, selector);
        rb_method *body = rb_method_body(entry, &origin);
        uint8_t eff = 0, ret = RB_LEAF_RET_ANY;
        if (!body || body->code ||
            (entry->visibility && !(entry->visibility == 1 && (sp->flags & 1u))))
            continue;
        if (!rb_leaf_meta(s, body->builtin_id, sp->argc, sp->flags, &eff, &ret)) continue;
        eff_union |= (uint8_t)(eff & 7u);
        if (!ret_set) { ret_common = ret; ret_set = 1; }
        else if (ret_common != ret) ret_common = RB_LEAF_RET_ANY;
        if (!(eff & RB_LEAF_HAS_QUICKEN) && body->builtin_id < B_NATIVE) {
            admitted = 1;
        } else if (!admitted) {
            int ok_mixed = 0;
            if (cid == RB_CORE_INTEGER && sp->argc == 1 &&
                (body->builtin_id == B_ADD || body->builtin_id == B_SUB ||
                 body->builtin_id == B_INTEGER_MUL || body->builtin_id == B_INTEGER_DIVIDE)) {
                if (float_rhs < 0) float_rhs = sf_is_const_float(code, ir, cur_i, sp->args);
                ok_mixed = float_rhs;
            } else if (cid == RB_CORE_FLOAT && sp->argc == 1 && body->builtin_id == B_INTEGER_EQUAL) {
                ok_mixed = 1;
            }
#if RB_CALL_CACHE_SIZE
            if (ok_mixed) {
                uint32_t idx = rb_receiver_index(s, code, send_pc, ordinal, k);
                const rb_call_cache *cc = &s->call_cache[idx];
                if (cc->epoch == s->lookup_epoch && cc->klass == k && cc->code == code &&
                    cc->pc == send_pc && cc->call_flags == lookup_flags && cc->cref == code->cref &&
                    cc->body == body)
                    admitted = 1;
#if RB_CALL_CACHE_SIZE > 1
                else {
                    cc = &s->call_cache[idx ^ RB_CACHE_OTHER];
                    if (cc->epoch == s->lookup_epoch && cc->klass == k && cc->code == code &&
                        cc->pc == send_pc && cc->call_flags == lookup_flags && cc->cref == code->cref &&
                        cc->body == body)
                        admitted = 1;
                }
#endif
            }
#else
            if (ok_mixed && float_rhs == 1) admitted = 1;
#endif
        }
    }
    if (!admitted) {
#if RB_CALL_CACHE_SIZE
        uint32_t base_idx = (code->site_base + ordinal) & (RB_CALL_CACHE_SIZE - 1);
        for (uint32_t ci = 0; ci < RB_CALL_CACHE_SIZE; ++ci) {
            const rb_call_cache *cc = &s->call_cache[(base_idx + ci) & (RB_CALL_CACHE_SIZE - 1)];
            if (cc->epoch != s->lookup_epoch || cc->code != code || cc->pc != send_pc ||
                cc->call_flags != lookup_flags || cc->cref != code->cref ||
                !cc->body || cc->body->code || cc->body->builtin_id < B_NATIVE)
                continue;
            uint8_t eff = 0, ret = RB_LEAF_RET_ANY;
            if (!rb_leaf_meta(s, cc->body->builtin_id, sp->argc, sp->flags, &eff, &ret)) continue;
            eff_union |= (uint8_t)(eff & 7u);
            if (!ret_set) { ret_common = ret; ret_set = 1; }
            else if (ret_common != ret) ret_common = RB_LEAF_RET_ANY;
            admitted = 1;
        }
#endif
    }
    if (!admitted) return 0;
    *out_eff = eff_union;
    *out_ret = ret_common;
    return 1;
}
#endif

static RB_JIT_COMPILER int analyze_safepoint(rb_state *s, rb_jit_sf_ir *ir, const rb_frame *r,
                             uint32_t start_ip, uint32_t end_ip, int mode, int skip_reader) {
    int is_loop = mode == 1, callee_mode = mode == 2;
    const rb_code *code = r->code;
    if (!(code->h.flags & RB_CODE_SEALED) || (code->flags & C_WORD_MASK) != C_COMPACT ||
        (code->quick_epoch && code->quick_epoch != s->lookup_epoch) ||
        code->register_count > RB_JIT_MAX_SLOTS ||
        r->nslot < code->register_count || end_ip <= start_ip)
        return ANALYZE_UNSUPPORTED;
    int quick_ok = code->quick_epoch == s->lookup_epoch;
    uint32_t n = end_ip - start_ip;
    if ((!callee_mode && n < 4) || n < 2 || n > RB_JIT_SF_INSNS) return ANALYZE_UNSUPPORTED;
    if (is_loop) {
        if (r->handler >= code->handler_count || r->handler > UINT16_MAX)
            return ANALYZE_UNSUPPORTED;
        const rb_handler *h = &code->handlers[r->handler];
        if (h->kind != RB_H_LOOP || h->start_pc != (start_ip << 2) ||
            h->entry_pc != (end_ip << 2) || (code->words[end_ip] & 255u) != OP_LOOP_LEAVE)
            return ANALYZE_UNSUPPORTED;
        ir->label[0] = 1;
    }
    ir->start_ip = start_ip;
    ir->length = n;
    ir->is_loop = (uint8_t)is_loop;
    const rb_shape *self_sh = object_shape(r->self);

    /* Pass 1: discover all internal branch/jump labels before fusing LT_BF/GT_BF. */
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t w = code->words[start_ip + i], op = w & 255u;
        if (op == OP_JUMP || op == RB_I_AD + OP_JUMP ||
            op == OP_KEY_DEFAULT || op == RB_I_AD + OP_KEY_DEFAULT ||
            op == OP_BRANCH_FALSE || op == OP_BRANCH_TRUE ||
            op == RB_I_AD + OP_BRANCH_FALSE || op == RB_I_AD + OP_BRANCH_TRUE) {
            uint32_t t = op >= RB_I_AD ? (w >> 16) : ((w >> 16) & 255u);
            if (t >= start_ip && t <= end_ip) ir->label[t - start_ip] = 1;
        } else if (op == RB_Q_FIX_LT_BF || op == RB_Q_FIX_GT_BF) {
            uint32_t t = w >> 24;
            if (t >= start_ip && t <= end_ip) ir->label[t - start_ip] = 1;
            if (i + 1 < n) ++i;
        }
    }

    /* Pass 2: translate instructions into safepoint IR with forward reachability. */
    uint8_t reach[RB_JIT_SF_INSNS + 1] = {0};
    uint16_t case_slot[RB_JIT_SF_INSNS + 1] = {0};
    reach[0] = 1;
    unsigned useful = 0, real_work = 0, inline_ops = 0;
    int saw_unquickened = 0, has_finish_path = 0, max_ivar_slot = -1;
    uint32_t nreg = code->register_count;
    uint32_t nmeta = code->metadata_bytes / (uint32_t)sizeof(rb_site);
    for (uint32_t i = 0; i < n; ) {
        rb_jit_sf_op *ins = &ir->ops[i];
        uint32_t w = code->words[start_ip + i], raw_op = w & 255u;
        uint32_t op = raw_op;
        uint32_t a, b, c;
        int is_ad = raw_op >= RB_I_AD && raw_op < RB_I_PAIR;
        if (is_ad) { op = raw_op - RB_I_AD; a = (w >> 8) & 255u; b = w >> 16; c = 0; }
        else { a = (w >> 8) & 255u; b = (w >> 16) & 255u; c = w >> 24; }
        ins->op = SF_OP_EXIT;
        ins->width = 1;
        ins->field_slot = -1;
        if (raw_op >= RB_I_PAIR && raw_op < RB_Q_FIX_ADD) {
            ++i;
            continue;
        }
        if (raw_op >= RB_Q_FIX_ADD && !quick_ok) {
            ++i;
            continue;
        }
        switch (op) {
        case OP_ARG_CONVERT:
            if (!is_ad && !c && a < nreg && b < nreg && i + 1u < n && !ir->label[i + 1u] &&
                code->words[start_ip + i + 1u] == w + (OP_ARG_CHECK - OP_ARG_CONVERT)) {
                ins->op = OP_ARG_CONVERT;
                ins->width = 2;
                ins->dst = (uint8_t)a;
                ins->b = (uint16_t)b;
            }
            break;
        case OP_MOVE:
            if (a < nreg && b < nreg) {
                ins->op = OP_MOVE; ins->dst = (uint8_t)a; ins->b = (uint16_t)b;
            }
            break;
        case OP_SELF:
            if (a < nreg) { ins->op = OP_SELF; ins->dst = (uint8_t)a; }
            break;
        case OP_CONST:
            if (a < nreg && b < code->constant_count) {
                rb_value v = code->constants[b];
                ins->dst = (uint8_t)a;
                ins->b = (uint16_t)b;
                if (rb_type(v, RB_T_STRING) && !(rb_header_of(v)->flags & RB_OBJ_FROZEN)) {
                    ins->op = SF_OP_CONST_STR;
                } else if (!rb_is_heap(v) && !rb_is_symbol(v) && !rb_is_sblock(v) && v != RB_UNDEF) {
                    ins->op = SF_OP_CONST_IMM; ins->literal = v;
                } else {
                    ins->op = SF_OP_CONST_TBL;
                }
            }
            break;
        case OP_GET:
            if (!is_ad && a < nreg && (!b ? c < nreg : 1)) {
                ins->op = OP_GET; ins->dst = (uint8_t)a; ins->b = (uint16_t)b; ins->c = (uint16_t)c;
                if (b) ir->flags |= SF_META_OUTER;
            }
            break;
        case OP_SET:
            if (!is_ad && a < nreg && (!b ? c < nreg : 1)) {
                ins->op = OP_SET; ins->a = (uint8_t)a; ins->b = (uint16_t)b; ins->c = (uint16_t)c;
                if (b) ir->flags |= SF_META_OUTER;
            }
            break;
        case OP_IVAR_GET:
            if (a < nreg && b < code->constant_count && c <= 1 && rb_is_symbol(code->constants[b])) {
                ins->op = OP_IVAR_GET; ins->dst = (uint8_t)a; ins->b = (uint16_t)b; ins->c = (uint16_t)c;
                if (!c && self_sh) {
                    int fslot = object_field(self_sh, code->constants[b]);
                    if (fslot >= 0 && fslot < RB_INLINE_FIELDS) {
                        ins->field_slot = (int16_t)fslot;
                        if (fslot > max_ivar_slot) max_ivar_slot = fslot;
                        ir->self_shape = self_sh->id;
                        ir->flags |= SF_META_IVAR;
                    }
                } else if (!c && rb_is_heap(r->self)) {
                    /* Keep only a one-based slot hint. The current receiver,
                     * backing store and Symbol are rechecked at each read. */
                    rb_table *t = rb_header_of(r->self)->ivars;
                    rb_value key = code->constants[b];
                    if (t && (t->h.flags & RB_TABLE_PAIRS) && rb_ivar_pair_hit(s, t, key)) {
                        uint32_t slot = s->symbols[rb_symbol_index(key)].pair_slot;
                        if (slot <= INT8_MAX) ins->a = (uint8_t)(1u + slot);
                    }
                }
            }
            break;
        case OP_IVAR_SET:
            if (a < nreg && b < code->constant_count && rb_is_symbol(code->constants[b])) {
                ins->op = OP_IVAR_SET; ins->a = (uint8_t)a; ins->b = (uint16_t)b;
            }
            break;
        case OP_CONSTANT:
            if (a < nreg && b < code->constant_count && rb_is_symbol(code->constants[b])) {
                ins->op = OP_CONSTANT; ins->dst = (uint8_t)a; ins->b = (uint16_t)b;
                /* Constant stores and changes to class-side dispatch retire
                 * the region. Encode only a root index, never a pointer. */
                rb_value v = sf_cached_constant(s, r->cref, code->constants[b]);
                if (rb_type(v, RB_T_CLASS)) {
                    for (unsigned id = 0; id < RB_CORE_TOP_SELF; ++id)
                        if (s->core[id] == v) {
                            ins->op = SF_OP_CORE;
                            ins->b = (uint16_t)id;
                            break;
                        }
                }
            }
            break;
        case OP_HASH:
            if (!is_ad && a < nreg && !b && !c) { ins->op = OP_HASH; ins->dst = (uint8_t)a; }
            break;
        case SF_OP_VNOP:
            break;
        case OP_ARRAY:
            if (!is_ad && a < nreg && b <= nreg && c <= nreg - b) {
                ins->op = OP_ARRAY; ins->dst = (uint8_t)a; ins->b = (uint16_t)b; ins->c = (uint16_t)c;
            }
            break;
        case OP_JUMP: {
            uint32_t t = b;
            if ((is_loop && i + 1 == n && t == start_ip) || (t > start_ip + i && t <= end_ip)) {
                ins->op = OP_JUMP; ins->target = (uint8_t)(t - start_ip);
            }
            break;
        }
        case OP_KEY_DEFAULT:
            if (a < code->local_count && a < nreg && code->local_names && !c &&
                b > start_ip + i && b <= end_ip) {
                ins->op = OP_KEY_DEFAULT; ins->a = (uint8_t)a; ins->target = (uint8_t)(b - start_ip);
            }
            break;
        case OP_BRANCH_FALSE: case OP_BRANCH_TRUE: {
            uint32_t t = b;
            if (a < nreg && t > start_ip + i && t <= end_ip) {
                ins->op = (uint8_t)op; ins->a = (uint8_t)a; ins->target = (uint8_t)(t - start_ip);
            }
            break;
        }
        case RB_Q_FIX_LT_BF: case RB_Q_FIX_GT_BF:
            if (i + 1 < n && !ir->label[i + 1] && a < nreg && b < nreg &&
                c > start_ip + i + 1 && c <= end_ip &&
                (code->words[start_ip + i + 1] & 255u) == OP_BRANCH_FALSE &&
                (code->words[start_ip + i + 1] >> 16) == c) {
                ins->op = (uint8_t)op; ins->width = 2;
                ins->a = (uint8_t)a; ins->b = (uint16_t)b; ins->target = (uint8_t)(c - start_ip);
            }
            break;
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
        case RB_Q_FIX_DIV: case RB_Q_FIX_MOD:
        case RB_Q_FIX_AND: case RB_Q_FIX_OR: case RB_Q_FIX_XOR:
        case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ:
        case RB_Q_STR_EQ: case RB_Q_HASH_GET: case RB_Q_HASH_KEY:
        case RB_Q_ARR_AT: case RB_Q_FLT_ADD: case RB_Q_FLT_SUB: case RB_Q_FLT_MUL:
            if (a < nreg && b < nreg && c < nreg) {
                ins->op = (uint8_t)op; ins->dst = (uint8_t)a;
                ins->b = (uint16_t)b; ins->c = (uint16_t)c;
            }
            break;
        case RB_Q_FIX_MOD_K:
            if (a < nreg && b < nreg && c < nmeta) {
                uint32_t arg = ((const rb_site *)code->metadata)[c].args;
                if (arg < nreg) {
                    ins->op = RB_Q_FIX_MOD_K; ins->dst = (uint8_t)a;
                    ins->b = (uint16_t)b; ins->c = (uint16_t)arg;
                }
            }
            break;
        case RB_Q_FIX_MOD_POW2: case RB_Q_FIX_DIV_POW2:
            if (a < nreg && b < nreg) {
                ins->op = (uint8_t)op; ins->dst = (uint8_t)a;
                ins->b = (uint16_t)b; ins->c = (uint16_t)c;
            }
            break;
        case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
        case RB_Q_FIX_GT: case RB_Q_FIX_GE:
            if (a < nreg && b < nreg && c < nreg) {
                ins->op = (uint8_t)op; ins->dst = (uint8_t)a;
                ins->b = (uint16_t)b; ins->c = (uint16_t)c;
                ins->cond = (uint8_t)(op == RB_Q_FIX_EQ ? RB_JCC_EQ : op == RB_Q_FIX_LT ? RB_JCC_LT :
                                      op == RB_Q_FIX_LE ? RB_JCC_LE : op == RB_Q_FIX_GT ? RB_JCC_GT : RB_JCC_GE);
            }
            break;
        case RB_Q_HASH_SET: case RB_Q_ARR_SET:
            if (a < nreg && b < nreg && c + 1 < nreg) {
                ins->op = (uint8_t)op; ins->dst = (uint8_t)a;
                ins->b = (uint16_t)b; ins->c = (uint16_t)c;
            }
            break;
        case RB_Q_STR_BYTESIZE: case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY:
        case RB_Q_ARR_POP: case RB_Q_HASH_LEN:
        case RB_Q_INT_TOF: case RB_Q_FLT_ABS: case RB_Q_FLT_TOI:
            if (a < nreg && b < nreg) {
                ins->op = (uint8_t)op; ins->dst = (uint8_t)a; ins->b = (uint16_t)b;
            }
            break;
        case RB_Q_STR_ADD:
            if (a < nreg && b < nreg && c < nmeta) {
                const rb_site *sp = &((const rb_site *)code->metadata)[c];
                if (sp->args < nreg) {
                    ins->op = RB_Q_STR_ADD; ins->dst = (uint8_t)a;
                    ins->b = (uint16_t)b; ins->a = (uint8_t)sp->args; ins->c = (uint16_t)c;
                }
            }
            break;
        case RB_Q_ARR_PUSH:
            if (a < nreg && b < nreg && c < nmeta) {
                const rb_site *sp = &((const rb_site *)code->metadata)[c];
                if (sp->args <= nreg && sp->argc <= nreg - sp->args) {
                    ins->op = RB_Q_ARR_PUSH; ins->dst = (uint8_t)a;
                    ins->b = (uint16_t)b; ins->a = (uint8_t)sp->args; ins->c = (uint16_t)sp->argc;
                }
            }
            break;
        case RB_Q_SEND_RUBY:
            if (reach[i] && a < nreg && b < nreg && c < nmeta) {
                if (!skip_reader && sf_reader(s, ir, code, c, i)) {
                    ins->op = RB_Q_SEND_RUBY;
                    ins->dst = (uint8_t)a;
                    ins->b = (uint16_t)b;
                } else if (code->ic_epoch == s->quick_epoch && c < code->ic_count &&
                           code->ics[c].klass && code->ics[c].target) {
                    const rb_class *ik = code->ics[c].klass;
                    const rb_site *sp = &((const rb_site *)code->metadata)[c];
                    if (ik != (const rb_class *)rb_header_of(s->core[RB_CORE_INTEGER]) &&
                        ik != (const rb_class *)rb_header_of(s->core[RB_CORE_FLOAT]) &&
                        ik != (const rb_class *)rb_header_of(s->core[RB_CORE_SYMBOL]) &&
                        ik != (const rb_class *)rb_header_of(s->core[RB_CORE_NIL_CLASS]) &&
                        ik != (const rb_class *)rb_header_of(s->core[RB_CORE_TRUE_CLASS]) &&
                        ik != (const rb_class *)rb_header_of(s->core[RB_CORE_FALSE_CLASS]) &&
                        !(sp->flags & ~1u) && sp->argc <= 4 &&
                        sp->args <= nreg && sp->argc <= nreg - sp->args) {
                        ins->op = SF_OP_CALL_RUBY;
                        ins->dst = (uint8_t)a;
                        ins->b = (uint16_t)b;
                        ins->a = (uint8_t)sp->args;
                        ins->c = (uint16_t)c;
                        ins->literal = (uint64_t)(start_ip + i);
                    }
                }
            }
            break;
        case RB_Q_CLASS_NEW:
            if (a < nreg && b < nreg && c < nmeta) {
                ins->op = RB_Q_CLASS_NEW; ins->dst = (uint8_t)a;
                ins->b = (uint16_t)b; ins->c = (uint16_t)c;
                ins->literal = (uint64_t)(start_ip + i);
            }
            break;
        case OP_SUPER:
#if RB_JIT_ORM_OPS
            if (reach[i] && (code->flags & C_METHOD) && !c && a < nreg && b < nmeta && b < 256u) {
                const rb_site *sp = &((const rb_site *)code->metadata)[b];
                if ((sp->flags & ~RB_ARGS_KEYWORDS) == RB_META_SUPER && sp->argc <= 5 &&
                    sp->args <= nreg && sp->argc <= nreg - sp->args) {
                    ins->op = SF_OP_CALL_RUBY;
                    ins->dst = (uint8_t)a;
                    ins->b = 0;
                    ins->a = (uint8_t)sp->args;
                    ins->c = (uint16_t)b;
                    ins->cond = SF_CALL_SUPER;
                    ins->literal = (uint64_t)(start_ip + i);
                }
            }
#endif
            break;
        case OP_FINISH:
            ins->op = OP_FINISH;
            ins->a = (uint8_t)a;
            if (reach[i]) has_finish_path = 1;
            break;
        case OP_RETURN:
#if RB_JIT_LEAF_OPS
            if (!is_loop && !code->handler_count && (code->flags & C_METHOD) && a < nreg) {
                ins->op = OP_RETURN;
                ins->a = (uint8_t)a;
                if (reach[i]) has_finish_path = 1;
            }
#endif
            break;
        case OP_SEND:
            if (reach[i]) {
                if (a < nreg && b < nreg && c < nmeta) {
                    const rb_site *sp = &((const rb_site *)code->metadata)[c];
                    /* Require a real hit on send or public_send. An ordinary
                     * method named send still has ordinary dispatch semantics. */
                    if (!(sp->flags & ~(1u | RB_ARGS_PACKED)) && sp->argc && sp->argc <= 5 &&
                        sp->args < nreg && sp->argc <= nreg - sp->args && sp->selector < code->constant_count &&
                        start_ip + i < 65536u) {
                        uint32_t index = (code->site_base + c) & (RB_CALL_CACHE_SIZE - 1);
                        for (uint32_t way = 0; way <= RB_CACHE_OTHER; ++way) {
                            const rb_call_cache *cc = &s->call_cache[index ^ way];
                            if (cc->epoch == s->lookup_epoch && cc->code == code &&
                                cc->pc == ((start_ip + i) << 2) &&
                                cc->call_flags == ((sp->flags & 1u) | RB_CACHE_SITE) &&
                                cc->cref == code->cref && cc->body && !cc->body->code &&
                                (cc->body->builtin_id == B_SEND || cc->body->builtin_id == B_PUBLIC_SEND)) {
                                ins->op = SF_OP_CALL_RUBY;
                                ins->dst = (uint8_t)a;
                                ins->b = (uint16_t)b;
                                ins->a = (uint8_t)sp->args;
                                ins->c = (uint16_t)c;
                                ins->cond = SF_CALL_SEND;
                                ins->literal = start_ip + i;
                                break;
                            }
                        }
                        if (ins->op == SF_OP_CALL_RUBY) break;
                    }
                    if (sf_class_case(s, code, ir, i, b, sp)) {
                        ins->op = SF_OP_CLASS_MATCH;
                        ins->cond = reach[i - 1] == 1 && case_slot[i - 1] == sp->args + 1u &&
                                    sp->args != b;
                        ins->dst = (uint8_t)a; ins->b = (uint16_t)b; ins->c = (uint16_t)sp->args;
                        break;
                    }
#if RB_JIT_LEAF_OPS
                    {
                        uint8_t leff = 0, lret = 0;
                        if (sf_probe_leaf(s, code, ir, i, start_ip + i, c, sp, &leff, &lret)) {
                            ins->op = SF_OP_LEAF;
                            ins->dst = (uint8_t)a;
                            ins->b = (uint16_t)b;
                            ins->c = (uint16_t)c;
                            ins->a = (uint8_t)sp->args;
                            ins->cond = leff;
                            ins->target = lret;
                            ins->field_slot = (int16_t)sp->argc;
                            ins->literal = (uint64_t)(start_ip + i);
                            break;
                        }
                    }
#endif
#if RB_JIT_ORM_OPS
                    if (!(sp->flags & ~(1u | RB_ARGS_KEYWORDS | RB_CALL_LITERAL)) &&
                        sp->argc <= 5 && sp->args <= nreg && sp->argc <= nreg - sp->args) {
                        int ok_kw = (sp->flags & RB_ARGS_KEYWORDS) != 0;
#if RB_CALL_CACHE_SIZE
                        if (!ok_kw) {
                            uint32_t send_pc = (start_ip + i) << 2;
                            uint32_t lflags = sp->flags | RB_CACHE_SITE;
                            for (uint32_t ci = 0; ci < RB_CALL_CACHE_SIZE; ++ci) {
                                const rb_call_cache *cc = &s->call_cache[ci];
                                if (cc->epoch == s->lookup_epoch && cc->code == code &&
                                    cc->pc == send_pc && cc->call_flags == lflags &&
                                    cc->cref == code->cref && cc->body && cc->body->code &&
                                    (cc->body->code->simple_arity & RB_SIMPLE_KW_FLAG) &&
                                    !((cc->body->code->simple_arity >> 12) & 1u)) {
                                    ok_kw = 1;
                                    break;
                                }
                            }
                        }
#endif
                        if (ok_kw) {
                            ins->op = SF_OP_CALL_RUBY;
                            ins->dst = (uint8_t)a;
                            ins->b = (uint16_t)b;
                            ins->a = (uint8_t)sp->args;
                            ins->c = (uint16_t)c;
                            ins->cond = SF_CALL_KW;
                            ins->literal = (uint64_t)(start_ip + i);
                            break;
                        }
                    }
#endif
                }
                /* Single unresolved send stores its one-based offset; multiple use
                 * the sentinel so any arm that later quickens can trigger one rebuild. */
                ir->retry_send = saw_unquickened ? RB_JIT_RETRY_MULTI : (uint8_t)(i + 1);
                saw_unquickened = 1;
            }
            break;
        default:
            break;
        }
        if (reach[i] && ins->op == SF_OP_EXIT) {
#ifdef RB_JIT_DIAG
            if (!ir->diag_reject_op) {
                ir->diag_reject_pc = (start_ip + i) << 2;
                ir->diag_reject_op = raw_op + 1u;
            }
#endif
        }
        if (reach[i] && ins->op != SF_OP_EXIT && ins->op != OP_FINISH && ins->op != OP_RETURN) {
            useful += 1u + (ins->op == SF_OP_CALL_RUBY);
            if (ins->op != OP_MOVE && ins->op != OP_SELF &&
                ins->op != SF_OP_CONST_IMM && ins->op != SF_OP_CONST_TBL &&
                !((ins->op == OP_GET || ins->op == OP_SET) && !ins->b))
                ++real_work;
            if (ins->op != SF_OP_CONST_STR && ins->op != OP_HASH && ins->op != OP_ARRAY &&
                ins->op != OP_IVAR_SET && ins->op != OP_CONSTANT && ins->op != OP_KEY_DEFAULT &&
                ins->op != SF_OP_CLASS_MATCH && ins->op != SF_OP_LEAF &&
                ins->op != RB_Q_STR_ADD && ins->op != RB_Q_STR_EQ &&
                ins->op != RB_Q_HASH_GET && ins->op != RB_Q_HASH_SET && ins->op != RB_Q_HASH_KEY &&
                ins->op != RB_Q_ARR_SET && ins->op != RB_Q_ARR_PUSH && ins->op != RB_Q_ARR_POP &&
                ins->op != RB_Q_CLASS_NEW)
                ++inline_ops;
            if (ins->op == OP_JUMP) {
                if (ins->target > i) {
                    ++reach[ins->target];
                    /* Only carry the classified argument across a straight
                     * MATCH, conditional branch, JUMP sequence. A join,
                     * an overwritten input or a call kills the proof. */
                    if (i >= 2 && !ir->label[i] && !ir->label[i - 1] &&
                        ir->ops[i - 1].op == OP_BRANCH_TRUE &&
                        ir->ops[i - 2].op == SF_OP_CLASS_MATCH &&
                        ir->ops[i - 2].dst != ir->ops[i - 2].c)
                        case_slot[ins->target] = (uint16_t)(ir->ops[i - 2].c + 1u);
                }
            } else {
                if (ins->op == OP_BRANCH_FALSE || ins->op == OP_BRANCH_TRUE || ins->op == OP_KEY_DEFAULT ||
                    ins->op == RB_Q_FIX_LT_BF || ins->op == RB_Q_FIX_GT_BF)
                    ++reach[ins->target];
                ++reach[i + ins->width];
            }
        }
        i += ins->width;
    }
#if RB_JIT_ORM_OPS
    /* Anchor self_shape at the minimal prefix covering all inline OP_IVAR_GET
     * slots so subclasses with shared base ivar layouts share inline loads. */
    if (max_ivar_slot >= 0 && self_sh) {
        const rb_shape *pref = self_sh;
        while (pref && (int)pref->slot > max_ivar_slot) pref = pref->parent;
        if (pref) ir->self_shape = pref->id;
    }
#else
    (void)max_ivar_slot;
#endif
    if (is_loop) {
        if (useful < 4u) {
#ifdef RB_JIT_DIAG
            ir->diag_reject_reason = saw_unquickened ? RB_JIT_REJ_RETRY_SEND :
                (ir->diag_reject_op ? RB_JIT_REJ_UNSUPPORTED : RB_JIT_REJ_LOW_WORK);
#endif
            return saw_unquickened ? ANALYZE_RETRY : ANALYZE_UNSUPPORTED;
        }
        ir->flags |= SF_META_LOOP;
    } else if (callee_mode) {
        if (!has_finish_path || useful < 1u) {
#ifdef RB_JIT_DIAG
            ir->diag_reject_reason = saw_unquickened ? RB_JIT_REJ_RETRY_SEND :
                (!has_finish_path ? RB_JIT_REJ_NO_FINISH : RB_JIT_REJ_LOW_WORK);
#endif
            return saw_unquickened ? ANALYZE_RETRY : ANALYZE_UNSUPPORTED;
        }
    } else {
        if (!has_finish_path || useful < RB_JIT_SF_MIN_WORK || real_work < 3u || inline_ops < 5u) {
#ifdef RB_JIT_DIAG
            ir->diag_reject_reason = saw_unquickened ? RB_JIT_REJ_RETRY_SEND :
                (!has_finish_path ? RB_JIT_REJ_NO_FINISH : RB_JIT_REJ_LOW_WORK);
#endif
            return saw_unquickened ? ANALYZE_RETRY : ANALYZE_UNSUPPORTED;
        }
    }
    /* Detect a single self-recursive tail call (argc <= 2) with immutable seed
     * constants so x86-64 can loop in place while recording frames for exact unwind. */
    if (!is_loop && !(code->flags & C_ARGMAP) && !code->handler_count &&
        !(ir->flags & SF_META_OUTER) && code->init_regs && code->ic_epoch == s->quick_epoch) {
        rb_jit_slots seed_slots = {0};
        for (uint32_t p = code->seed_start; p < code->seed_count; ++p) {
            uint32_t slot = (code->words[p] >> 8) & 255u;
            if (slot < nreg && slot + 1u != code->seed_self) jit_slot_mark(&seed_slots, slot);
        }
        int tail_idx = -1, ok_tail = 1;
        for (uint32_t j = 0; j < n; ) {
            const rb_jit_sf_op *opj = &ir->ops[j];
            if (opj->op == SF_OP_CALL_RUBY) {
                if (tail_idx >= 0 || opj->cond != SF_CALL_PLAIN) { ok_tail = 0; break; }
                tail_idx = (int)j;
            } else if (opj->op == RB_Q_FLT_ADD || opj->op == RB_Q_FLT_SUB ||
                       opj->op == RB_Q_FLT_MUL || opj->op == RB_Q_FLT_ABS ||
                       opj->op == RB_Q_FLT_TOI || opj->op == RB_Q_INT_TOF ||
                       opj->op == SF_OP_LEAF || opj->op == OP_RETURN) {
                ok_tail = 0; break;
            }
            int wslot = -1;
            if (opj->op == OP_SET && !opj->b) wslot = (int)opj->c;
            else if (opj->op != OP_FINISH && opj->op != SF_OP_EXIT && opj->op != OP_JUMP &&
                     opj->op != OP_BRANCH_FALSE && opj->op != OP_BRANCH_TRUE &&
                     opj->op != OP_KEY_DEFAULT && opj->op != OP_IVAR_SET &&
                     opj->op != RB_Q_FIX_LT_BF && opj->op != RB_Q_FIX_GT_BF)
                wslot = (int)opj->dst;
            if (wslot >= 0 && jit_slot_has(&seed_slots, (unsigned)wslot)) { ok_tail = 0; break; }
            j += opj->width;
        }
        if (ok_tail && tail_idx >= 0) {
            rb_jit_sf_op *ti = &ir->ops[tail_idx];
            uint32_t c = ti->c;
            const rb_site *sp = &((const rb_site *)code->metadata)[c];
            uint32_t nxt = (uint32_t)tail_idx + ti->width;
            uint8_t fin_steps = 0;
            if (nxt < n) {
                const rb_jit_sf_op *no = &ir->ops[nxt];
                if (no->op == OP_FINISH && no->a == ti->dst) fin_steps = 1;
                else if (no->op == OP_JUMP && no->target < n &&
                         ir->ops[no->target].op == OP_FINISH && ir->ops[no->target].a == ti->dst)
                    fin_steps = 2;
            }
            if (fin_steps && c < code->ic_count && code->ics[c].target == code &&
                sp->argc <= 2 && code->local_count >= sp->argc &&
                code->local_count <= sp->argc + 4u) {
                ti->op = SF_OP_TAIL_SELF;
                ir->flags |= SF_META_TAIL;
                ir->has_tail = 1;
                ir->tail_argc = (uint8_t)sp->argc;
                ir->tail_args = (uint8_t)sp->args;
                ir->tail_seed_self = code->seed_self;
                ir->tail_locals = (uint8_t)code->local_count;
                ir->tail_fin_steps = fin_steps;
                ir->label[0] = 1;
            }
        }
    }
    sf_propagate_facts(s, ir, code);
    sf_scalar_replace_arrays(s, ir, code);
    return ANALYZE_READY;
}

/* Keep a finite retry distinct from the permanent rejection sentinel even
 * in long-lived VMs. Preserve all visits used for eviction scoring. */
static uint32_t sf_retry(rb_jit_site *site, unsigned delay) {
    if (site->hits >= UINT32_MAX - delay) site->hits = HIT_HISTORY;
    return site->hits + delay;
}

static uint32_t sf_retry_analysis(rb_jit_site *site) {
    unsigned delay = site->hits < RB_JIT_HOT ? RB_JIT_HOT : site->hits;
    return sf_retry(site, delay > 4096 ? 4096 : delay);
}

static RB_JIT_COMPILER void sf_t2_licm(const rb_state *s, rb_jit_sf_ir *ir, const rb_code *code) {
    (void)s;
    if (!ir->is_loop) return;
    unsigned nreg = code->register_count;
    if (nreg > 256u) nreg = 256u;
    uint8_t written[256] = {0};
    for (unsigned i = 0; i < ir->length; i += ir->ops[i].width) {
        const rb_jit_sf_op *ins = &ir->ops[i];
        unsigned op = ins->op;
        if (op == OP_SET && !ins->b) {
            if (ins->c < nreg) written[ins->c] = 1;
        } else if (op != OP_FINISH && op != OP_RETURN && op != SF_OP_EXIT &&
                   op != OP_JUMP && op != OP_BRANCH_FALSE && op != OP_BRANCH_TRUE &&
                   op != OP_KEY_DEFAULT && op != OP_IVAR_SET &&
                   op != RB_Q_FIX_LT_BF && op != RB_Q_FIX_GT_BF && op != SF_OP_VNOP) {
            if (ins->dst < nreg) written[ins->dst] = 1;
        }
    }
    uint8_t seen[256] = {0};
    ir->t2_licm_n = 0;
    for (unsigned i = 0; i < ir->length && ir->t2_licm_n < 4u; i += ir->ops[i].width) {
        const rb_jit_sf_op *ins = &ir->ops[i];
        unsigned op = ins->op;
        unsigned cand_slot = 256u, cand_kind = 0u;
        if ((op == RB_Q_FIX_LT_BF || op == RB_Q_FIX_GT_BF)) {
            if (ins->b < nreg && !written[ins->b] && !seen[ins->b] && !(ins->opt & SF_OPT_C_FIX)) {
                cand_slot = ins->b; cand_kind = 1u;
            } else if (ins->a < nreg && !written[ins->a] && !seen[ins->a] && !(ins->opt & SF_OPT_B_FIX)) {
                cand_slot = ins->a; cand_kind = 1u;
            }
        } else if ((op >= RB_Q_FIX_ADD && op <= RB_Q_FIX_GE) || op == RB_Q_FIX_MOD_K) {
            if (ins->b < nreg && !written[ins->b] && !seen[ins->b] && !(ins->opt & SF_OPT_B_FIX)) {
                cand_slot = ins->b; cand_kind = 1u;
            } else if (ins->c < nreg && !written[ins->c] && !seen[ins->c] &&
                       !(ins->opt & (SF_OPT_C_FIX | SF_OPT_C_IMM))) {
                cand_slot = ins->c; cand_kind = 1u;
            }
        } else if (op == RB_Q_STR_BYTESIZE) {
            if (ins->b < nreg && !written[ins->b] && !seen[ins->b] && !(ins->opt & SF_OPT_B_CLASS)) {
                cand_slot = ins->b; cand_kind = 2u;
            }
        } else if (op == RB_Q_ARR_AT || op == RB_Q_ARR_LEN || op == RB_Q_ARR_EMPTY ||
                   op == RB_Q_ARR_SET || op == RB_Q_ARR_PUSH || op == RB_Q_ARR_POP) {
            if (ins->b < nreg && !written[ins->b] && !seen[ins->b] && !(ins->opt & SF_OPT_B_CLASS)) {
                cand_slot = ins->b; cand_kind = 3u;
            }
        } else if (op == RB_Q_HASH_GET || op == RB_Q_HASH_KEY || op == RB_Q_HASH_LEN ||
                   op == RB_Q_HASH_SET) {
            if (ins->b < nreg && !written[ins->b] && !seen[ins->b] && !(ins->opt & SF_OPT_B_CLASS)) {
                cand_slot = ins->b; cand_kind = 4u;
            }
        }
        if (cand_kind && cand_slot < nreg) {
            seen[cand_slot] = 1;
            ir->t2_licm_slot[ir->t2_licm_n] = (uint8_t)cand_slot;
            ir->t2_licm_kind[ir->t2_licm_n] = (uint8_t)cand_kind;
            ++ir->t2_licm_n;
        }
    }
}

static const rb_shape *sf_t2_find_shape(const rb_state *s, const rb_code *target,
                                         const rb_shape *hint) {
    if (hint) return hint;
    uint32_t start = target->seed_pc >> 2, end = target->word_count >> 2;
    for (uint32_t p = start; p < end; ++p) {
        uint32_t w = target->words[p], raw = w & 255u;
        uint32_t op = (raw >= RB_I_AD && raw < RB_I_PAIR) ? raw - RB_I_AD : raw;
        if (op != OP_IVAR_GET) continue;
        uint32_t b = (raw >= RB_I_AD && raw < RB_I_PAIR) ? (w >> 16) : ((w >> 16) & 255u);
        if (b >= target->constant_count) continue;
        const rb_ivar_cache *field =
            &s->ivar_cache[(target->site_base + b) & (RB_IVAR_CACHE_SIZE - 1)];
        if (field->epoch == s->shape_epoch && field->shape &&
            field->name == target->constants[b])
            return field->shape;
    }
    return NULL;
}

static RB_JIT_COMPILER int sf_t2_const_safe(rb_value v) {
    if (!rb_is_heap(v)) return !rb_is_sblock(v) && v != RB_UNDEF;
    return rb_type(v, RB_T_STRING) && (rb_header_of(v)->flags & RB_OBJ_FROZEN);
}

static RB_JIT_COMPILER int sf_t2_alloc_ic(rb_state *s, rb_jit_cache *cache, const rb_class *klass,
                           const rb_shape *shape, const rb_code *target,
                           uint64_t shape_sig, uint8_t nfields, uint16_t owner_slot,
                           uint16_t *out_idx);

typedef struct {
    const rb_class *klass;
    const rb_shape *shape;
    const rb_code *target;
    uint64_t shape_sig;
    uint16_t op_idx;
    uint8_t nfields;
} t2_pending_ic;

static RB_JIT_COMPILER void sf_t2_record_field(uint64_t *sig, uint8_t *nf, uint32_t kidx, int field) {
    if (*nf == 255u) return;
    if (kidx >= 4096u || field < 0 || field >= 16) { *nf = 255u; *sig = 0; return; }
    for (unsigned i = 0; i < *nf; ++i) {
        if (((*sig >> (i * 16u + 4u)) & 0xfffu) == kidx) return;
    }
    if (*nf >= 4u) { *nf = 255u; *sig = 0; return; }
    *sig |= ((uint64_t)((kidx << 4) | (unsigned)field)) << (*nf * 16u);
    ++(*nf);
}

/* Analyze one pure/side-effect-free linear trace through `target` into `way`,
 * supporting up to depth-2 nested pure calls (e.g. VarNode#eval -> EnvFrame#lookup).
 * Returns 1 on success with exact bytecode step count in `*out_steps` and identity count in `*out_ids`. */
static RB_JIT_COMPILER int sf_t2_push(rb_jit_t2_way *way, uint8_t op, uint8_t dst,
                                      uint8_t a, uint8_t b, uint16_t slot, rb_value lit) {
    if (way->nops >= T2_MAX_INLINE_OPS) return 0;
    way->ops[way->nops++] = (rb_jit_t2_mop){ op, dst, a, b, slot, lit };
    return 1;
}

static RB_JIT_COMPILER int sf_t2_analyze_frame(const rb_state *s, const rb_jit_cache *cache,
                                const rb_code *target, const rb_shape *shape,
                                unsigned argc, unsigned budget, unsigned reg_base,
                                int depth, uint8_t dst_reg, int allow_ivar_set,
                                rb_jit_t2_way *way,
                                int *used_shape, uint64_t *shape_sig, uint8_t *nfields,
                                unsigned *out_steps, unsigned *out_ids,
                                t2_pending_ic *pics, unsigned *npics) {
    if (!target || !(target->h.flags & RB_CODE_SEALED) ||
        !(target->h.flags & RB_CODE_SIMPLE_PARAMETERS) ||
        (target->flags & (C_WORD_MASK | C_ARGMAP)) != C_COMPACT ||
        target->handler_count || !target->init_regs ||
        target->simple_arity != argc || argc > 4u ||
        reg_base + target->register_count > T2_MAX_INLINE_REGS)
        return 0;
    uint32_t start = target->seed_pc >> 2, end = target->word_count >> 2;
    if (start >= end || end - start > 64u) return 0;
    int quick_ok = target->quick_epoch == s->lookup_epoch;
    unsigned nreg = target->register_count;
    unsigned nmeta = target->metadata_bytes / (unsigned)sizeof(rb_site);
    uint32_t init_mask = (uint32_t)((1u << argc) - 1u);
    uint32_t fix_mask = 0u;
    int pset_slot = -1, pset_reg = -1;

#define T2_SEED(reg) do { \
    unsigned _r = (reg); \
    if (_r >= nreg) return 0; \
    if (!(init_mask & (1u << _r))) { \
        if (way->nops >= T2_MAX_INLINE_OPS) return 0; \
        if (_r + 1u == target->seed_self) { \
            way->ops[way->nops++] = (rb_jit_t2_mop){T2_MOP_SELF, (uint8_t)(reg_base + _r), 0, 0, 0, 0}; \
            if (depth == 0) way->has_self = 1; \
        } else { \
            rb_value _v = target->init_regs[_r]; \
            if (!sf_t2_const_safe(_v)) return 0; \
            way->ops[way->nops++] = (rb_jit_t2_mop){T2_MOP_CONST, (uint8_t)(reg_base + _r), 0, 0, 0, _v}; \
            if (rb_is_fixnum(_v)) fix_mask |= (1u << _r); \
        } \
        init_mask |= (1u << _r); \
    } \
} while (0)
#define T2_PUSH(opv, d, av, bv, sl, lit) do { \
    if (!sf_t2_push(way, (uint8_t)(opv), (uint8_t)(d), (uint8_t)(av), \
                    (uint8_t)(bv), (uint16_t)(sl), (rb_value)(lit))) return 0; \
} while (0)

    unsigned steps = 0, ids = 1u;
    int hk_op_idx = -1, hk_dst = -1, hk_hreg = -1, hk_kreg = -1, hk_ivar_slot = -1, hk_proven = 0;
    int last_ivar_reg = -1, last_ivar_slot = -1;
    uint32_t p = start;
    while (p < end) {
        if (steps >= budget || way->nops + 2u >= T2_MAX_INLINE_OPS) return 0;
        uint32_t w = target->words[p], raw = w & 255u, op = raw, a, b, c;
        int is_ad = raw >= RB_I_AD && raw < RB_I_PAIR;
        if (is_ad) { op = raw - RB_I_AD; a = (w >> 8) & 255u; b = w >> 16; c = 0; }
        else { a = (w >> 8) & 255u; b = (w >> 16) & 255u; c = w >> 24; }
        if (raw >= RB_I_PAIR && raw < RB_Q_FIX_ADD) return 0;
        if (raw >= RB_Q_FIX_ADD && !quick_ok) return 0;
        if (op != OP_IVAR_GET && op != RB_Q_HASH_KEY && op != RB_Q_HASH_GET)
            last_ivar_reg = -1;

        switch (op) {
        case OP_MOVE:
            T2_SEED(b);
            if (a >= nreg) return 0;
            T2_PUSH(T2_MOP_MOVE, reg_base + a, reg_base + b, 0, 0, 0);
            init_mask |= (1u << a);
            if (fix_mask & (1u << b)) fix_mask |= (1u << a); else fix_mask &= ~(1u << a);
            ++steps; ++p;
            break;
        case OP_GET:
            if (b || c >= nreg || a >= nreg) return 0;
            T2_SEED(c);
            T2_PUSH(T2_MOP_MOVE, reg_base + a, reg_base + c, 0, 0, 0);
            init_mask |= (1u << a);
            if (fix_mask & (1u << c)) fix_mask |= (1u << a); else fix_mask &= ~(1u << a);
            ++steps; ++p;
            break;
        case OP_SET:
            if (b || c >= nreg || a >= nreg) return 0;
            T2_SEED(a);
            T2_PUSH(T2_MOP_MOVE, reg_base + c, reg_base + a, 0, 0, 0);
            init_mask |= (1u << c);
            if (fix_mask & (1u << a)) fix_mask |= (1u << c); else fix_mask &= ~(1u << c);
            ++steps; ++p;
            break;
        case OP_SELF:
            if (a >= nreg) return 0;
            T2_PUSH(T2_MOP_SELF, reg_base + a, 0, 0, 0, 0);
            if (depth == 0) way->has_self = 1;
            init_mask |= (1u << a);
            fix_mask &= ~(1u << a);
            ++steps; ++p;
            break;
        case OP_CONST: {
            if (a >= nreg || b >= target->constant_count) return 0;
            rb_value v = target->constants[b];
            if (!sf_t2_const_safe(v)) return 0;
            T2_PUSH(T2_MOP_CONST, reg_base + a, 0, 0, 0, v);
            init_mask |= (1u << a);
            if (rb_is_fixnum(v)) fix_mask |= (1u << a); else fix_mask &= ~(1u << a);
            ++steps; ++p;
            break;
        }
        case OP_IVAR_GET: {
            if (c || a >= nreg || b >= target->constant_count || !shape ||
                !rb_is_symbol(target->constants[b])) return 0;
            int field = object_field(shape, target->constants[b]);
            if (field < 0 || field >= RB_INLINE_FIELDS) return 0;
            *used_shape = 1;
            sf_t2_record_field(shape_sig, nfields, b, field);
            if (field == pset_slot && pset_reg >= 0) {
                T2_PUSH(T2_MOP_MOVE, reg_base + a, (unsigned)pset_reg, 0, 0, 0);
                last_ivar_reg = -1;
            } else {
                T2_PUSH(T2_MOP_IVAR, reg_base + a, 0, 0, (uint16_t)field, 0);
                last_ivar_reg = (int)(reg_base + a);
                last_ivar_slot = field;
            }
            init_mask |= (1u << a);
            fix_mask &= ~(1u << a);
            ++steps; ++p;
            break;
        }
        case OP_IVAR_SET: {
            /* Atomic commit-at-finish shaped ivar update (depth 0, existing slot, <= 1 per way). */
            if (!allow_ivar_set || depth > 0 || pset_slot >= 0 || c || a >= nreg ||
                b >= target->constant_count || !shape || !rb_is_symbol(target->constants[b]))
                return 0;
            int field = object_field(shape, target->constants[b]);
            if (field < 0 || field >= RB_INLINE_FIELDS) return 0;
            T2_SEED(a);
            unsigned hold = reg_base + nreg;
            if (hold >= T2_MAX_INLINE_REGS) return 0;
            *used_shape = 1;
            sf_t2_record_field(shape_sig, nfields, b, field);
            T2_PUSH(T2_MOP_MOVE, hold, reg_base + a, 0, 0, 0);
            pset_slot = field;
            pset_reg = (int)hold;
            way->has_ivar_set = 1;
            ++steps; ++p;
            break;
        }
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL: {
            if (a >= nreg) return 0;
            T2_SEED(b); T2_SEED(c);
            uint8_t mop = op == RB_Q_FIX_ADD ? T2_MOP_FIX_ADD :
                          op == RB_Q_FIX_SUB ? T2_MOP_FIX_SUB : T2_MOP_FIX_MUL;
            T2_PUSH(mop, reg_base + a, reg_base + b, reg_base + c, 0, 0);
            init_mask |= (1u << a);
            fix_mask |= (1u << a);
            ++steps; ++p;
            break;
        }
        case RB_Q_FIX_MOD_K: {
            if (a >= nreg || c >= nmeta) return 0;
            unsigned arg = ((const rb_site *)target->metadata)[c].args;
            T2_SEED(b); T2_SEED(arg);
            T2_PUSH(T2_MOP_FIX_MOD_K, reg_base + a, reg_base + b, reg_base + arg, 0, 0);
            init_mask |= (1u << a);
            fix_mask |= (1u << a);
            ++steps; ++p;
            break;
        }
        case RB_Q_FIX_DIV_POW2: case RB_Q_FIX_MOD_POW2:
            if (a >= nreg || !c || (op == RB_Q_FIX_DIV_POW2 && c > 62u)) return 0;
            T2_SEED(b);
            T2_PUSH(op == RB_Q_FIX_DIV_POW2 ? T2_MOP_FIX_DIV_POW2 : T2_MOP_FIX_MOD_POW2,
                     reg_base + a, reg_base + b, 0, (uint16_t)c, 0);
            init_mask |= (1u << a);
            fix_mask |= (1u << a);
            ++steps; ++p;
            break;
        case RB_Q_FIX_LT: case RB_Q_FIX_LE: case RB_Q_FIX_GT: case RB_Q_FIX_GE:
        case RB_Q_FIX_EQ: {
            if (a >= nreg) return 0;
            T2_SEED(b); T2_SEED(c);
            uint8_t mop = op == RB_Q_FIX_LT ? T2_MOP_FIX_LT :
                          op == RB_Q_FIX_LE ? T2_MOP_FIX_LE :
                          op == RB_Q_FIX_GT ? T2_MOP_FIX_GT :
                          op == RB_Q_FIX_GE ? T2_MOP_FIX_GE : T2_MOP_FIX_EQ;
            T2_PUSH(mop, reg_base + a, reg_base + b, reg_base + c, 0, 0);
            init_mask |= (1u << a);
            fix_mask &= ~(1u << a);
            ++steps; ++p;
            break;
        }
        case RB_Q_FIX_LT_BF: case RB_Q_FIX_GT_BF: {
            if (p + 1u >= end || a >= nreg || b >= nreg || c <= p + 1u || c > end) return 0;
            if ((target->words[p + 1u] & 255u) != OP_BRANCH_FALSE) return 0;
            unsigned tmp = reg_base + nreg + (pset_slot >= 0 ? 1u : 0u);
            if (tmp >= T2_MAX_INLINE_REGS) return 0;
            T2_SEED(a); T2_SEED(b);
            T2_PUSH(op == RB_Q_FIX_LT_BF ? T2_MOP_FIX_LT : T2_MOP_FIX_GT,
                     tmp, reg_base + a, reg_base + b, 0, 0);
            T2_PUSH(T2_MOP_GUARD_TRUTHY, 0, tmp, 0, 0, 0);
            steps += 2u; p += 2u;
            break;
        }
        case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ:
            if (a >= nreg || !(s->fast_flags & RB_FAST_NIL_CMP)) return 0;
            T2_SEED(b); T2_SEED(c);
            T2_PUSH(op == RB_Q_OBJ_EQ ? T2_MOP_OBJ_EQ : T2_MOP_OBJ_NEQ,
                     reg_base + a, reg_base + b, reg_base + c, 0, 0);
            init_mask |= (1u << a);
            fix_mask &= ~(1u << a);
            ++steps; ++p;
            break;
        case RB_Q_STR_BYTESIZE: case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY: case RB_Q_HASH_LEN: {
            if (a >= nreg) return 0;
            T2_SEED(b);
            uint8_t mop = op == RB_Q_STR_BYTESIZE ? T2_MOP_STR_BYTESIZE :
                          op == RB_Q_ARR_LEN ? T2_MOP_ARR_LEN :
                          op == RB_Q_ARR_EMPTY ? T2_MOP_ARR_EMPTY : T2_MOP_HASH_LEN;
            T2_PUSH(mop, reg_base + a, reg_base + b, 0, 0, 0);
            init_mask |= (1u << a);
            if (op == RB_Q_ARR_EMPTY) fix_mask &= ~(1u << a); else fix_mask |= (1u << a);
            ++steps; ++p;
            break;
        }
        case RB_Q_ARR_AT: case RB_Q_HASH_KEY: case RB_Q_HASH_GET: {
            if (a >= nreg) return 0;
            if (op != RB_Q_ARR_AT &&
                (s->fast_flags & (RB_FAST_STR_KEY | RB_FAST_INT_KEY)) !=
                (RB_FAST_STR_KEY | RB_FAST_INT_KEY))
                return 0;
            T2_SEED(b); T2_SEED(c);
            if (op == RB_Q_HASH_GET && hk_proven && hk_op_idx >= 0 &&
                (int)(reg_base + c) == hk_kreg &&
                ((int)(reg_base + b) == hk_hreg ||
                 (hk_ivar_slot >= 0 && (int)(reg_base + b) == last_ivar_reg &&
                  last_ivar_slot == hk_ivar_slot))) {
                /* Fuse `if h.key?(k); h[k]` into one guarded HASH_GET (fails on miss). */
                way->nops = (uint8_t)hk_op_idx;
                T2_PUSH(T2_MOP_HASH_GET, reg_base + a, (unsigned)hk_hreg, (unsigned)hk_kreg, 0, 0);
                if (hk_dst >= 0 && hk_dst != (int)(reg_base + a))
                    T2_PUSH(T2_MOP_CONST, (unsigned)hk_dst, 0, 0, 0, RB_TRUE);
                hk_op_idx = -1; hk_proven = 0;
                last_ivar_reg = -1;
                init_mask |= (1u << a);
                fix_mask &= ~(1u << a);
                ++steps; ++p;
                break;
            }
            uint8_t mop = op == RB_Q_ARR_AT ? T2_MOP_ARR_AT :
                          op == RB_Q_HASH_KEY ? T2_MOP_HASH_KEY : T2_MOP_HASH_GET;
            unsigned op_pos = way->nops;
            T2_PUSH(mop, reg_base + a, reg_base + b, reg_base + c, 0, 0);
            if (op == RB_Q_HASH_KEY) {
                hk_op_idx = (int)op_pos;
                hk_dst = (int)(reg_base + a);
                hk_hreg = (int)(reg_base + b);
                hk_kreg = (int)(reg_base + c);
                hk_ivar_slot = ((int)(reg_base + b) == last_ivar_reg) ? last_ivar_slot : -1;
                hk_proven = 0;
            } else {
                hk_op_idx = -1; hk_proven = 0;
            }
            last_ivar_reg = -1;
            init_mask |= (1u << a);
            fix_mask &= ~(1u << a);
            ++steps; ++p;
            break;
        }
        case RB_Q_SEND_RUBY: {
            /* Depth-2 pure callee inlining (e.g. VarNode#eval -> EnvFrame#lookup, OldNode#weight -> Envelope#score). */
            if (depth > 0 || pset_slot >= 0 || !pics || *npics >= 2u || a >= nreg || b >= nreg || c >= nmeta)
                return 0;
            const rb_site *sp = &((const rb_site *)target->metadata)[c];
            if ((sp->flags & ~1u) || sp->argc > 4u || sp->args + sp->argc > nreg) return 0;
            T2_SEED(b);
            for (unsigned ak = 0; ak < sp->argc; ++ak) T2_SEED(sp->args + ak);
            uint32_t packed = (uint32_t)c | ((p & 0xffffu) << 8);
            const rb_class *ck = NULL;
            const rb_code *ct = NULL;
            const rb_shape *cs = NULL;
            if (cache->sf_edges_used) {
                for (unsigned e_i = 0; e_i < RB_JIT_SF_EDGES; ++e_i) {
                    const rb_jit_sf_edge *e = &cache->sf_edges[e_i];
                    if (e->caller == target && e->packed == packed && !e->caller_origin &&
                        e->klass && e->target) {
                        ck = e->klass; ct = e->target; cs = e->shape;
                        break;
                    }
                }
            }
            if (!ck && target->ic_epoch == s->quick_epoch && c < target->ic_count &&
                target->ics[c].klass && target->ics[c].target) {
                ck = target->ics[c].klass;
                ct = target->ics[c].target;
            }
            if (!ck || !ct || ct == target) return 0;
            const rb_shape *cshp = sf_t2_find_shape(s, ct, cs);
            unsigned sub_base = reg_base + nreg;
            unsigned guard_idx = way->nops;
            T2_PUSH(T2_MOP_SUB_GUARD, 0, reg_base + b, 0, 0, 0);
            for (unsigned ak = 0; ak < sp->argc; ++ak)
                T2_PUSH(T2_MOP_MOVE, sub_base + ak, reg_base + sp->args + ak, 0, 0, 0);
            int sub_used_shape = 0;
            uint64_t sub_sig = 0;
            uint8_t sub_nf = 0;
            unsigned sub_steps = 0, sub_ids = 0;
            unsigned sub_budget = budget > steps + 1u ? budget - steps - 1u : 0u;
            if (!sub_budget ||
                !sf_t2_analyze_frame(s, cache, ct, cshp, sp->argc, sub_budget, sub_base,
                                      depth + 1, (uint8_t)(reg_base + a), 0, way,
                                      &sub_used_shape, &sub_sig, &sub_nf,
                                      &sub_steps, &sub_ids, NULL, NULL))
                return 0;
            way->ops[guard_idx].b = (uint8_t)sub_used_shape;
            pics[(*npics)++] = (t2_pending_ic){
                ck, sub_used_shape ? cshp : NULL, ct,
                sub_used_shape && sub_nf != 255u ? sub_sig : 0u,
                (uint16_t)guard_idx,
                sub_used_shape && sub_nf != 255u ? sub_nf : 0u
            };
            /* Restore outer self/ivars if more instructions follow before FINISH. */
            if (p + 1u < end && (target->words[p + 1u] & 255u) != OP_FINISH &&
                (target->words[p + 1u] & 255u) != OP_RETURN)
                T2_PUSH(T2_MOP_RESTORE_SELF, 0, 0, 0, 0, 0);
            init_mask |= (1u << a);
            fix_mask &= ~(1u << a);
            steps += 1u + sub_steps;
            ids += sub_ids;
            ++p;
            break;
        }
        case OP_BRANCH_FALSE: case OP_BRANCH_TRUE:
            if (b <= p || b > end) return 0;
            T2_SEED(a);
            T2_PUSH(op == OP_BRANCH_FALSE ? T2_MOP_GUARD_TRUTHY : T2_MOP_GUARD_FALSY,
                     0, reg_base + a, 0, 0, 0);
            if (op == OP_BRANCH_FALSE && hk_op_idx >= 0 && (int)(reg_base + a) == hk_dst)
                hk_proven = 1;
            else { hk_op_idx = -1; hk_proven = 0; }
            ++steps; ++p;
            break;
        case OP_JUMP:
            if (b <= p || b > end) return 0;
            ++steps; p = b;
            break;
        case OP_FINISH: case OP_RETURN:
            T2_SEED(a);
            if (depth == 0) {
                if (pset_slot >= 0)
                    T2_PUSH(T2_MOP_IVAR_SET, 0, (unsigned)pset_reg, 0, (uint16_t)pset_slot, 0);
                T2_PUSH(T2_MOP_FINISH, 0, reg_base + a, 0, 0, 0);
                way->ret_fixnum = (uint8_t)!!(fix_mask & (1u << a));
            } else if (reg_base + a != dst_reg) {
                T2_PUSH(T2_MOP_MOVE, dst_reg, reg_base + a, 0, 0, 0);
            }
            ++steps;
            *out_steps = steps;
            *out_ids = ids;
            return 1;
        default:
            return 0;
        }
    }
#undef T2_SEED
#undef T2_PUSH
    return 0;
}

static RB_JIT_COMPILER int sf_t2_analyze_callee(rb_state *s, rb_jit_cache *cache, const rb_code *target,
                                 const rb_shape *shape, unsigned argc, unsigned budget,
                                 int allow_ivar_set, uint16_t owner_slot, rb_jit_t2_way *way,
                                 uint64_t *out_sig, uint8_t *out_nf) {
    memset(way, 0, sizeof(*way));
    way->argc = (uint8_t)argc;
    way->nregs = target ? (uint8_t)target->register_count : 0u;
    int used_shape = 0;
    uint64_t sig = 0;
    uint8_t nf = 0;
    unsigned steps = 0, ids = 0, npics = 0;
    t2_pending_ic pics[2];
    if (!sf_t2_analyze_frame(s, cache, target, shape, argc, budget, 0u, 0, 0u,
                              allow_ivar_set, way, &used_shape, &sig, &nf, &steps, &ids, pics, &npics))
        return 0;
    if (steps > 200u || ids > 8u) return 0;
    for (unsigned k = 0; k < npics; ++k) {
        uint16_t sub_ic = 0;
        if (!sf_t2_alloc_ic(s, cache, pics[k].klass, pics[k].shape, pics[k].target,
                             pics[k].shape_sig, pics[k].nfields, owner_slot, &sub_ic))
            return 0;
        way->ops[pics[k].op_idx].slot = sub_ic;
    }
    way->has_shape = (uint8_t)used_shape;
    way->steps = (uint8_t)steps;
    way->id_delta = (uint8_t)ids;
    *out_sig = used_shape && nf != 255u ? sig : 0u;
    *out_nf = used_shape && nf != 255u ? nf : 0u;
    return 1;
}

static RB_JIT_COMPILER int sf_t2_alloc_ic(rb_state *s, rb_jit_cache *cache, const rb_class *klass,
                           const rb_shape *shape, const rb_code *target,
                           uint64_t shape_sig, uint8_t nfields, uint16_t owner_slot,
                           uint16_t *out_idx) {
    if (!cache->t2_ics) {
        size_t ibytes = sizeof(rb_jit_t2_ic) * T2_IC_CAP;
        rb_value saved = s->pending_error;
        uint64_t debt = s->gc.debt;
        rb_jit_t2_ic *mem = (rb_jit_t2_ic *)rb_mem(s, NULL, 0, ibytes);
        s->gc.debt = debt;
        if (!mem) {
            rb_root_store(s, &s->pending_error, saved);
            return 0;
        }
        memset(mem, 0, ibytes);
        cache->t2_ics = mem;
        cache->meta_bytes += (uint32_t)ibytes;
        cache->t2_ic_next = 0;
        cache->t2_ic_high = 0;
        cache->t2_stale_mask = 0;
    }
    /* Reuse a dead/empty slot if available before wrapping. */
    for (unsigned probe = 0; probe < T2_IC_CAP; ++probe) {
        uint16_t idx = (uint16_t)((cache->t2_ic_next + probe) & (T2_IC_CAP - 1u));
        if (!cache->t2_ics[idx].klass) {
            if (shape) mark_shape_used(s, shape->id);
            cache->t2_ics[idx] = (rb_jit_t2_ic){ klass, shape, target, shape_sig, owner_slot, nfields };
            cache->t2_ic_next = (uint16_t)((idx + 1u) & (T2_IC_CAP - 1u));
            if (idx + 1u > cache->t2_ic_high) cache->t2_ic_high = (uint16_t)(idx + 1u);
            *out_idx = idx;
            return 1;
        }
    }
    return 0;
}

static RB_JIT_COMPILER void sf_t2_inline_calls(rb_state *s, rb_jit_sf_ir *ir, const rb_code *code,
                                uint16_t owner_slot, rb_jit_t2_call *calls_buf) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    unsigned budget = 40u;
    unsigned max_ways = 2u;
    unsigned nmeta = code->metadata_bytes / (unsigned)sizeof(rb_site);
    unsigned total_steps = 0;
    ir->t2_ncalls = 0;
    ir->t2_calls = calls_buf;

    for (unsigned i = 0; i < ir->length && ir->t2_ncalls < T2_MAX_INLINE_SITES;
         i += ir->ops[i].width) {
        const rb_jit_sf_op *ins = &ir->ops[i];
        if (ins->op != SF_OP_CALL_RUBY || ins->cond != SF_CALL_PLAIN || ins->c >= nmeta)
            continue;
        const rb_site *sp = &((const rb_site *)code->metadata)[ins->c];
        if ((sp->flags & ~1u) || sp->argc > 4u) continue;
        uint32_t packed = (uint32_t)ins->c | (((uint32_t)ins->literal & 0xffffu) << 8);

        /* Collect ALL distinct (klass, target, shape) candidates from warm sf_edges / IC
         * so non-inlinable recursive classes never starve inlinable leaf classes in PIC_2. */
        const rb_class *c_cls[8];
        const rb_code *c_tgt[8];
        const rb_shape *c_shp[8];
        unsigned nc = 0;
        if (cache->sf_edges_used) {
            for (unsigned e_i = 0; e_i < RB_JIT_SF_EDGES && nc < 8u; ++e_i) {
                const rb_jit_sf_edge *e = &cache->sf_edges[e_i];
                if (e->caller != code || e->packed != packed || e->caller_origin ||
                    !e->klass || !e->target)
                    continue;
                int dup = 0;
                for (unsigned j = 0; j < nc; ++j)
                    if (c_cls[j] == e->klass) { dup = 1; break; }
                if (dup) continue;
                c_cls[nc] = e->klass;
                c_tgt[nc] = e->target;
                c_shp[nc] = e->shape;
                ++nc;
            }
        }
        if (nc < 8u && code->ic_epoch == s->quick_epoch && ins->c < code->ic_count) {
            const rb_site_ic *ic = &code->ics[ins->c];
            if (ic->klass && ic->target) {
                int dup = 0;
                for (unsigned j = 0; j < nc; ++j)
                    if (c_cls[j] == ic->klass) { dup = 1; break; }
                if (!dup) {
                    c_cls[nc] = ic->klass;
                    c_tgt[nc] = ic->target;
                    c_shp[nc] = NULL;
                    ++nc;
                }
            }
        }
        if (!nc) continue;

        rb_jit_t2_call *vc = &calls_buf[ir->t2_ncalls];
        vc->ir_pc = (uint8_t)i;
        vc->nways = 0;
        vc->vobj_way = -1;
        const int allow_ivar_set = 1;
        for (unsigned k = 0; k < nc && vc->nways < max_ways; ++k) {
            if (c_tgt[k] == code) continue; /* Never inline self-recursion. */
            const rb_shape *shp = sf_t2_find_shape(s, c_tgt[k], c_shp[k]);
            rb_jit_t2_way way;
            uint64_t wsig = 0;
            uint8_t wnf = 0;
            if (!sf_t2_analyze_callee(s, cache, c_tgt[k], shp, sp->argc, budget,
                                       allow_ivar_set, owner_slot, &way, &wsig, &wnf))
                continue;
            if (ir->is_loop &&
                (unsigned)RB_JIT_MAX_TRIPS * (ir->length + total_steps + way.steps) >= 58000u)
                continue;
            uint16_t ic_idx = 0;
            if (!sf_t2_alloc_ic(s, cache, c_cls[k], way.has_shape ? shp : NULL,
                                 c_tgt[k], wsig, wnf, owner_slot, &ic_idx))
                continue;
            way.ic_idx = ic_idx;
            vc->ways[vc->nways++] = way;
            total_steps += way.steps;
        }
        if (vc->nways) {
            ++ir->t2_ncalls;
        }
    }
}

static RB_JIT_COMPILER void sf_t2_scan_last_use(const rb_jit_sf_ir *ir, const rb_code *code,
                                 uint32_t from, uint8_t last_use[RB_JIT_MAX_SLOTS]) {
    unsigned nreg = code->register_count;
    unsigned nmeta = code->metadata_bytes / (unsigned)sizeof(rb_site);
    memset(last_use, 0, nreg);
    for (uint32_t j = from; j < ir->length; ) {
        const rb_jit_sf_op *ins = &ir->ops[j];
        uint16_t op = ins->op;
        if (ir->label[j]) break;
        switch (op) {
        case OP_MOVE: last_use[ins->b] = (uint8_t)j; break;
        case OP_GET: if (!ins->b) last_use[ins->c] = (uint8_t)j; break;
        case OP_SET: last_use[ins->a] = (uint8_t)j; break;
        case OP_FINISH: case OP_RETURN: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE:
        case OP_IVAR_SET:
            last_use[ins->a] = (uint8_t)j; break;
        case RB_Q_FIX_LT_BF: case RB_Q_FIX_GT_BF:
            last_use[ins->a] = (uint8_t)j; last_use[ins->b] = (uint8_t)j; break;
        case OP_ARRAY: case SF_OP_VARRAY:
            for (unsigned k = 0; k < ins->c && ins->b + k < nreg; ++k)
                last_use[ins->b + k] = (uint8_t)j;
            break;
        case RB_Q_HASH_SET: case SF_OP_VHASH_SET: case RB_Q_ARR_SET:
            last_use[ins->b] = (uint8_t)j;
            last_use[ins->c] = (uint8_t)j;
            if (ins->c + 1u < nreg) last_use[ins->c + 1u] = (uint8_t)j;
            break;
        case SF_OP_CALL_RUBY: case SF_OP_TAIL_SELF: case SF_OP_LEAF:
        case RB_Q_CLASS_NEW: case SF_OP_VOBJ_NEW:
            last_use[ins->b] = (uint8_t)j;
            if (ins->c < nmeta) {
                const rb_site *sp = &((const rb_site *)code->metadata)[ins->c];
                for (unsigned k = 0; k < sp->argc && sp->args + k < nreg; ++k)
                    last_use[sp->args + k] = (uint8_t)j;
            }
            break;
        case RB_Q_ARR_PUSH:
            last_use[ins->b] = (uint8_t)j;
            for (unsigned k = 0; k < ins->c && ins->a + k < nreg; ++k)
                last_use[ins->a + k] = (uint8_t)j;
            break;
        case RB_Q_ARR_AT: case RB_Q_HASH_GET: case RB_Q_HASH_KEY:
        case RB_Q_STR_ADD: case RB_Q_STR_EQ:
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
        case RB_Q_FIX_DIV: case RB_Q_FIX_MOD: case RB_Q_FIX_MOD_K:
        case RB_Q_FIX_AND: case RB_Q_FIX_OR: case RB_Q_FIX_XOR:
        case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
        case RB_Q_FIX_GT: case RB_Q_FIX_GE:
        case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ:
        case RB_Q_FLT_ADD: case RB_Q_FLT_SUB: case RB_Q_FLT_MUL:
            last_use[ins->b] = (uint8_t)j;
            last_use[ins->c] = (uint8_t)j;
            break;
        case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY: case RB_Q_ARR_POP:
        case RB_Q_FIX_MOD_POW2: case RB_Q_FIX_DIV_POW2:
        case RB_Q_STR_BYTESIZE: case RB_Q_HASH_LEN:
        case RB_Q_INT_TOF: case RB_Q_FLT_ABS: case RB_Q_FLT_TOI:
        case OP_ARG_CONVERT:
            last_use[ins->b] = (uint8_t)j;
            break;
        case OP_SELF: case SF_OP_CONST_IMM: case SF_OP_CONST_TBL: case SF_OP_CONST_STR:
        case SF_OP_CORE: case OP_CONSTANT: case OP_IVAR_GET: case OP_HASH:
        case SF_OP_VHASH_NEW: case SF_OP_VHASH_GET: case SF_OP_VLOAD: case SF_OP_VNOP:
        case SF_OP_HASH_CACHED:
            break;
        case OP_JUMP:
            return;
        default:
            memset(last_use, 0xff, nreg);
            return;
        }
        if (op == OP_FINISH || op == OP_RETURN) return;
        j += ins->width;
    }
}

static RB_JIT_COMPILER int sf_t2_key_safe(const rb_code *code, uint16_t kidx) {
    if (kidx >= code->constant_count || kidx >= 4096u) return 0;
    rb_value v = code->constants[kidx];
    if (rb_is_fixnum(v) || rb_is_symbol(v)) return 1;
    return rb_type(v, RB_T_STRING) &&
           (((const rb_string *)rb_header_of(v))->flags & RB_STR_INTERNED);
}

static const rb_jit_t2_call *sf_t2_find_call(const rb_jit_sf_ir *ir, uint32_t ip) {
    if (!ir->t2_ncalls || !ir->t2_calls) return NULL;
    for (unsigned k = 0; k < ir->t2_ncalls; ++k)
        if (ir->t2_calls[k].ir_pc == ip && ir->t2_calls[k].nways) return &ir->t2_calls[k];
    return NULL;
}

/* Tier-2 Stage B1: Dead-after-use small Hash scalar replacement (1..2 constant keys).
 * Virtualizes OP_HASH + RB_Q_HASH_SET + RB_Q_HASH_GET/KEY/LEN across pure ops and
 * Tier-2-inlined pure calls, materializing via SF_L_VMAT_T2 on any cold guard exit. */
static RB_JIT_COMPILER void sf_t2_vhash(rb_state *s, rb_jit_sf_ir *ir, const rb_code *code) {
    if (ir->has_tail || s->heap_limit != SIZE_MAX || rb_gc_observed ||
        (s->flags & RB_STRESS) || (ir->flags & SF_META_OUTER))
        return;
    if ((s->fast_flags & (RB_FAST_STR_KEY | RB_FAST_INT_KEY | RB_FAST_HASH_DEFAULT)) !=
        (RB_FAST_STR_KEY | RB_FAST_INT_KEY | RB_FAST_HASH_DEFAULT))
        return;
    unsigned nreg = code->register_count;
    unsigned nmeta = code->metadata_bytes / (unsigned)sizeof(rb_site);
    uint16_t kmap_init[RB_JIT_MAX_SLOTS];
    for (unsigned k = 0; k < nreg; ++k) kmap_init[k] = UINT16_MAX;
    /* Seed immutable hoisted constants from [0 .. prefix_end) and [0 .. seed_pc). */
    if (code->orig_words && code->word_count <= 4096u) {
        uint16_t hoisted[RB_JIT_MAX_SLOTS];
        memset(hoisted, 0, nreg * sizeof(uint16_t));
        uint32_t prefix_end = 0;
        int scan_ok = 1;
        for (uint32_t pc = 0; pc < (ir->start_ip << 2) && pc < code->word_count; pc += 4u) {
            uint32_t w[4];
            if (!rb_code_fetch(code, pc, w)) { scan_ok = 0; break; }
            if (w[0] == OP_JUMP || w[0] == OP_BRANCH_FALSE || w[0] == OP_BRANCH_TRUE ||
                w[0] == OP_KEY_DEFAULT || w[0] == OP_LOOP_ENTER || w[0] == OP_LOOP_LEAVE ||
                w[0] == OP_RETURN || w[0] == OP_FINISH)
                break;
            if (w[0] == OP_CONST && w[1] >= code->local_count && w[1] < nreg &&
                w[2] < code->constant_count)
                hoisted[w[1]] = (uint16_t)(w[2] + 1u);
            else if (w[0] == OP_MOVE || w[0] == OP_SELF || w[0] == OP_GET ||
                     w[0] == OP_IVAR_GET || w[0] == OP_CONSTANT || w[0] == OP_HASH ||
                     w[0] == OP_ARRAY || w[0] == OP_SEND || w[0] == OP_SUPER ||
                     w[0] == OP_TEXT_JOIN || w[0] == OP_PROC || w[0] == OP_ARG_CONVERT ||
                     w[0] == OP_CLASS || w[0] == OP_DEF || w[0] == OP_NAMED ||
                     w[0] == OP_CONSTANT_AT) {
                if (w[1] < nreg) hoisted[w[1]] = 0;
            } else if (w[0] == OP_SET) {
                if (!w[2] && w[3] < nreg) hoisted[w[3]] = 0;
            }
            prefix_end = pc + 4u;
        }
        for (uint32_t pc = prefix_end; scan_ok && pc < code->word_count; pc += 4u) {
            uint32_t w[4];
            if (!rb_code_fetch(code, pc, w)) { scan_ok = 0; break; }
            switch (w[0]) {
            case OP_MOVE: case OP_SELF: case OP_CONST: case OP_GET: case OP_IVAR_GET:
            case OP_CONSTANT: case OP_HASH: case OP_ARRAY: case OP_SEND: case OP_SUPER:
            case OP_TEXT_JOIN: case OP_PROC: case OP_ARG_CONVERT:
            case OP_CLASS: case OP_DEF: case OP_NAMED: case OP_CONSTANT_AT:
                if (w[1] < nreg) hoisted[w[1]] = 0;
                break;
            case OP_SET:
                if (!w[2] && w[3] < nreg) hoisted[w[3]] = 0;
                break;
            case OP_JUMP: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE: case OP_KEY_DEFAULT:
                if ((w[2] << 2) < prefix_end) scan_ok = 0;
                break;
            case OP_RETURN: case OP_FINISH: case OP_LOOP_ENTER: case OP_LOOP_LEAVE:
            case OP_IVAR_SET: case OP_ARG_CHECK: case OP_YIELD:
                break;
            default:
                scan_ok = 0;
                break;
            }
        }
        if (scan_ok) {
            for (unsigned pa = code->local_count; pa < nreg; ++pa) {
                if (hoisted[pa] && sf_t2_key_safe(code, (uint16_t)(hoisted[pa] - 1u)))
                    kmap_init[pa] = (uint16_t)(hoisted[pa] - 1u);
            }
        }
    }
    uint16_t kmap_hoisted[RB_JIT_MAX_SLOTS];
    memcpy(kmap_hoisted, kmap_init, nreg * sizeof(uint16_t));

    for (uint32_t hi = 0; hi < ir->length; ) {
        rb_jit_sf_op *h_ins = &ir->ops[hi];
        if (ir->label[hi]) {
            memcpy(kmap_init, kmap_hoisted, nreg * sizeof(uint16_t));
        }
        if (h_ins->op == SF_OP_CONST_IMM || h_ins->op == SF_OP_CONST_TBL) {
            kmap_init[h_ins->dst] = sf_t2_key_safe(code, h_ins->b) ? h_ins->b : UINT16_MAX;
            hi += h_ins->width; continue;
        }
        if (h_ins->op == OP_MOVE) { kmap_init[h_ins->dst] = kmap_init[h_ins->b]; hi += h_ins->width; continue; }
        if (h_ins->op == OP_GET && !h_ins->b) { kmap_init[h_ins->dst] = kmap_init[h_ins->c]; hi += h_ins->width; continue; }
        if (h_ins->op == OP_SET && !h_ins->b) { kmap_init[h_ins->c] = kmap_init[h_ins->a]; hi += h_ins->width; continue; }
        if (h_ins->op != OP_HASH) {
            if (h_ins->dst < nreg) kmap_init[h_ins->dst] = UINT16_MAX;
            hi += h_ins->width; continue;
        }

        /* Candidate fresh OP_HASH at hi. */
        uint16_t kmap[RB_JIT_MAX_SLOTS];
        memcpy(kmap, kmap_init, nreg * sizeof(uint16_t));
        kmap[h_ins->dst] = UINT16_MAX;
        rb_jit_slots vset = {0}, gset = {0};
        jit_slot_mark(&vset, h_ins->dst);
        uint8_t last_use[RB_JIT_MAX_SLOTS];
        sf_t2_scan_last_use(ir, code, hi + h_ins->width, last_use);

        uint8_t rewrite[RB_JIT_SF_INSNS];
        memset(rewrite, 0, ir->length); /* 1=SET0,2=SET1,3=GET0,4=GET1,5=NIL,6=TRUE,7=FALSE,8..10=LEN0..2,11=NOP */
        uint16_t key_kidx[2] = {UINT16_MAX, UINT16_MAX};
        unsigned nkeys = 0;
        int ok = 1, saw_use = 0, has_gset = 0;
        uint32_t last_vread_end = 0;
        rb_jit_slots last_vread_vset = {0}, last_vread_gset = {0};
        int last_vread_has_gset = 0;

        for (uint32_t j = hi + h_ins->width; j < ir->length; ) {
            const rb_jit_sf_op *ins = &ir->ops[j];
            uint16_t op = ins->op;
            if (ir->label[j]) break;
            int uses_v = 0, dst = -1, is_guard = sf_op_can_guard(ins);
            switch (op) {
            case OP_MOVE:
                kmap[ins->dst] = kmap[ins->b];
                if (jit_slot_has(&vset, ins->b)) {
                    jit_slot_mark(&vset, ins->dst);
                    rewrite[j] = 11;
                    j += ins->width; continue;
                }
                dst = ins->dst;
                break;
            case OP_GET:
                if (ins->b) { ok = 0; break; }
                kmap[ins->dst] = kmap[ins->c];
                if (jit_slot_has(&vset, ins->c)) {
                    jit_slot_mark(&vset, ins->dst);
                    rewrite[j] = 11;
                    j += ins->width; continue;
                }
                dst = ins->dst;
                break;
            case OP_SET:
                if (ins->b) { ok = 0; break; }
                kmap[ins->c] = kmap[ins->a];
                if (jit_slot_has(&vset, ins->a)) {
                    jit_slot_mark(&vset, ins->c);
                    rewrite[j] = 11;
                    j += ins->width; continue;
                }
                dst = ins->c;
                break;
            case SF_OP_CONST_IMM: case SF_OP_CONST_TBL:
                kmap[ins->dst] = sf_t2_key_safe(code, ins->b) ? ins->b : UINT16_MAX;
                dst = ins->dst;
                break;
            case OP_SELF: case SF_OP_VNOP:
                if (op == OP_SELF) { dst = ins->dst; kmap[ins->dst] = UINT16_MAX; }
                break;
            case RB_Q_HASH_SET:
                if (jit_slot_has(&vset, ins->b)) {
                    uint16_t ki = kmap[ins->c];
                    if (jit_slot_has(&vset, ins->c) || jit_slot_has(&vset, ins->c + 1u) ||
                        ki == UINT16_MAX || nkeys >= 2u ||
                        (nkeys == 1u && !sf_distinct_keys(code, key_kidx[0], ki))) {
                        ok = 0; break;
                    }
                    key_kidx[nkeys] = ki;
                    rewrite[j] = (uint8_t)(1u + nkeys);
                    ++nkeys;
                    kmap[ins->dst] = kmap[ins->c + 1u];
                    jit_slot_clear(&vset, ins->dst);
                    j += ins->width; continue;
                }
                ok = 0; /* Any other hash_set may call helper/GC. */
                break;
            case RB_Q_HASH_GET: case RB_Q_HASH_KEY:
                if (jit_slot_has(&vset, ins->b)) {
                    uint16_t ki = kmap[ins->c];
                    if (jit_slot_has(&vset, ins->c) || ki == UINT16_MAX) { ok = 0; break; }
                    int found = -1;
                    for (unsigned k = 0; k < nkeys; ++k) {
                        if (code->constants[key_kidx[k]] == code->constants[ki]) { found = (int)k; break; }
                    }
                    if (found >= 0) {
                        rewrite[j] = (uint8_t)(op == RB_Q_HASH_GET ? (3u + (unsigned)found) : 6u);
                    } else {
                        int disj = 1;
                        for (unsigned k = 0; k < nkeys; ++k)
                            if (!sf_distinct_keys(code, key_kidx[k], ki)) { disj = 0; break; }
                        if (!disj) { ok = 0; break; }
                        rewrite[j] = (uint8_t)(op == RB_Q_HASH_GET ? 5u : 7u);
                    }
                    saw_use = 1;
                    kmap[ins->dst] = UINT16_MAX;
                    jit_slot_clear(&vset, ins->dst);
                    last_vread_end = j + ins->width;
                    last_vread_vset = vset;
                    last_vread_gset = gset;
                    last_vread_has_gset = has_gset;
                    j += ins->width; continue;
                }
                ok = 0;
                break;
            case RB_Q_HASH_LEN:
                if (jit_slot_has(&vset, ins->b)) {
                    rewrite[j] = (uint8_t)(8u + nkeys);
                    saw_use = 1;
                    kmap[ins->dst] = UINT16_MAX;
                    jit_slot_clear(&vset, ins->dst);
                    last_vread_end = j + ins->width;
                    last_vread_vset = vset;
                    last_vread_gset = gset;
                    last_vread_has_gset = has_gset;
                    j += ins->width; continue;
                }
                dst = ins->dst; kmap[ins->dst] = UINT16_MAX;
                break;
            case SF_OP_CALL_RUBY: {
                const rb_jit_t2_call *vc = sf_t2_find_call(ir, j);
                if (!vc || ins->c >= nmeta) { ok = 0; break; }
                const rb_site *sp = &((const rb_site *)code->metadata)[ins->c];
                uses_v = jit_slot_has(&vset, ins->b);
                for (unsigned ak = 0; ak < sp->argc; ++ak)
                    if (jit_slot_has(&vset, sp->args + ak)) uses_v = 1;
                is_guard = 1;
                dst = ins->dst; kmap[ins->dst] = UINT16_MAX;
                break;
            }
            case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
            case RB_Q_FIX_DIV: case RB_Q_FIX_MOD: case RB_Q_FIX_MOD_K:
            case RB_Q_FIX_AND: case RB_Q_FIX_OR: case RB_Q_FIX_XOR:
            case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
            case RB_Q_FIX_GT: case RB_Q_FIX_GE:
            case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ: case RB_Q_ARR_AT:
                uses_v = jit_slot_has(&vset, ins->b) || jit_slot_has(&vset, ins->c);
                dst = ins->dst; kmap[ins->dst] = UINT16_MAX;
                break;
            case RB_Q_FIX_MOD_POW2: case RB_Q_FIX_DIV_POW2:
            case RB_Q_STR_BYTESIZE: case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY:
                uses_v = jit_slot_has(&vset, ins->b);
                dst = ins->dst; kmap[ins->dst] = UINT16_MAX;
                break;
            default:
                ok = 0;
                break;
            }
            if (!ok || uses_v) break;
            if (is_guard) {
                rb_jit_slots live_v = vset;
                for (unsigned k = code->local_count; k < nreg; ++k)
                    if (jit_slot_has(&live_v, k) && last_use[k] < j)
                        jit_slot_clear(&live_v, k);
                if (!has_gset) { gset = live_v; has_gset = 1; }
                else if (memcmp(&gset, &live_v, sizeof(live_v))) break;
            }
            if (dst >= 0) jit_slot_clear(&vset, (unsigned)dst);
            j += ins->width;
        }

        if (saw_use && last_vread_end > hi &&
            (!(ir->flags & SF_META_VIRTUAL) || last_vread_end <= ir->varr_ip || hi >= ir->varr_end)) {
            int all_dead = 1;
            for (unsigned k = 0; k < nreg; ++k) {
                if (!jit_slot_has(&last_vread_vset, k)) continue;
                if (!sf_dead_outside(code, k, ir->start_ip + hi, ir->start_ip + last_vread_end)) {
                    all_dead = 0; break;
                }
            }
            uint8_t aliases[SF_VARR_ALIASES];
            uint8_t nalias = 0;
            if (all_dead && last_vread_has_gset) {
                for (unsigned k = 0; k < nreg; ++k) {
                    if (!jit_slot_has(&last_vread_gset, k)) continue;
                    if (nalias >= SF_VARR_ALIASES) { all_dead = 0; break; }
                    aliases[nalias++] = (uint8_t)k;
                }
            }
            if (all_dead) {
                h_ins->op = SF_OP_VHASH_NEW;
                for (uint32_t j = hi + h_ins->width; j < last_vread_end; ) {
                    rb_jit_sf_op *ins = &ir->ops[j];
                    switch (rewrite[j]) {
                    case 1: case 2:
                        ins->op = SF_OP_VHASH_SET;
                        ins->cond = (uint8_t)(rewrite[j] - 1u);
                        break;
                    case 3: case 4:
                        ins->op = SF_OP_VHASH_GET;
                        ins->b = (uint16_t)(rewrite[j] - 3u);
                        break;
                    case 5: ins->op = SF_OP_CONST_IMM; ins->b = UINT16_MAX; ins->literal = RB_NIL; break;
                    case 6: ins->op = SF_OP_CONST_IMM; ins->b = UINT16_MAX; ins->literal = RB_TRUE; break;
                    case 7: ins->op = SF_OP_CONST_IMM; ins->b = UINT16_MAX; ins->literal = RB_FALSE; break;
                    case 8: case 9: case 10:
                        ins->op = SF_OP_CONST_IMM; ins->b = UINT16_MAX;
                        ins->literal = rb_fixnum((int64_t)(rewrite[j] - 8u));
                        break;
                    case 11: ins->op = SF_OP_VNOP; break;
                    default: break;
                    }
                    j += ins->width;
                }
                ir->t2_vhash = (rb_jit_t2_vhash){
                    1u, (uint8_t)hi, (uint8_t)last_vread_end, (uint8_t)nkeys, nalias,
                    {0, 0, 0, 0}, { key_kidx[0], key_kidx[1] }
                };
                for (unsigned k = 0; k < nalias; ++k) ir->t2_vhash.alias[k] = aliases[k];
                ir->flags |= SF_META_T2_VMAT;
                sf_propagate_facts(s, ir, code);
                return;
            }
        }
        hi += h_ins->width;
    }
}

/* Tier-2 Stage B2: Interprocedural virtual Object.new scalar replacement.
 * Elides RB_Q_CLASS_NEW + pure field-storing #initialize when every consumer of
 * the instance is a Tier-2-inlined pure method and all aliases die before escaping. */
static RB_JIT_COMPILER void sf_t2_vobj(rb_state *s, rb_jit_sf_ir *ir, const rb_code *code, uint16_t owner_slot) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (!ir->t2_ncalls || !ir->t2_calls || ir->has_tail ||
        s->heap_limit != SIZE_MAX || rb_gc_observed ||
        (s->flags & RB_STRESS) || (ir->flags & SF_META_OUTER) ||
        code->ic_epoch != s->quick_epoch || !s->shape_chunk_count)
        return;
    unsigned nreg = code->register_count;
    unsigned nmeta = code->metadata_bytes / (unsigned)sizeof(rb_site);

    for (uint32_t oi = 0; oi < ir->length; ) {
        rb_jit_sf_op *o_ins = &ir->ops[oi];
        if (o_ins->op != RB_Q_CLASS_NEW || o_ins->c >= code->ic_count || o_ins->c >= nmeta) {
            oi += o_ins->width; continue;
        }
        const rb_site_ic *ic = &code->ics[o_ins->c];
        const rb_site *sp = &((const rb_site *)code->metadata)[o_ins->c];
        const rb_code *target = ic->target;
        if (!ic->klass || !target || (sp->flags & ~1u) || sp->argc > 6u ||
            sp->args + sp->argc > nreg || !target->init_regs || target->handler_count ||
            (target->flags & C_WORD_MASK) != C_COMPACT ||
            (target->h.flags & (RB_CODE_SEALED | RB_CODE_SIMPLE_PARAMETERS | RB_CODE_INITIAL_IVAR)) !=
            (RB_CODE_SEALED | RB_CODE_SIMPLE_PARAMETERS | RB_CODE_INITIAL_IVAR) ||
            target->simple_arity != sp->argc || target->register_count > 24u) {
            oi += o_ins->width; continue;
        }

        /* Prove pure field-storing #initialize (same subset as sf_class_new, no OP_SELF/OP_HASH). */
        uint32_t start = target->seed_count ? (target->seed_pc >> 2) : 0u;
        uint32_t end = target->word_count >> 2, dsteps = 0;
        int init_ok = 1;
        if (!(target->flags & C_DECOMPOSE)) {
            while (start < end && (target->words[start] & 255u) == OP_DEFAULT) {
                uint32_t next_ip = (target->words[start] >> 16) & 255u;
                if (next_ip <= start || next_ip >= end) { init_ok = 0; break; }
                start = next_ip; ++dsteps;
            }
        }
        uint32_t n = end > start ? end - start : 0u;
        if (!init_ok || !n || n > 32u || n + dsteps > 64u) { oi += o_ins->width; continue; }
        uint8_t lr_kind[24], lr_arg[24];
        rb_value lr_val[24];
        for (unsigned j = 0; j < sp->argc; ++j) {
            lr_kind[j] = 1u; lr_arg[j] = (uint8_t)j; lr_val[j] = 0;
        }
        for (unsigned j = sp->argc; j < target->register_count; ++j) {
            lr_kind[j] = sf_t2_const_safe(target->init_regs[j]) ? 0u : 2u;
            lr_arg[j] = 0; lr_val[j] = target->init_regs[j];
        }
        uint8_t f_kind[T2_VOBJ_MAX_FIELDS] = {0}, f_arg[T2_VOBJ_MAX_FIELDS] = {0};
        rb_value f_const[T2_VOBJ_MAX_FIELDS] = {0};
        uint64_t init_sig = 0;
        uint8_t init_nf = 0;
        unsigned set_mask = 0;
        const rb_shape *shape = NULL;
        for (uint32_t k = 0; k < n; ++k) {
            uint32_t w = target->words[start + k], op = w & 255u, a, b, c;
            if (op >= RB_I_PAIR) { init_ok = 0; break; }
            if (op >= RB_I_AD) { op -= RB_I_AD; a = (w >> 8) & 255u; b = w >> 16; c = 0; }
            else { a = (w >> 8) & 255u; b = (w >> 16) & 255u; c = w >> 24; }
            switch (op) {
            case OP_GET:
                if (b || a >= target->register_count || c >= target->register_count) { init_ok = 0; break; }
                lr_kind[a] = lr_kind[c]; lr_arg[a] = lr_arg[c]; lr_val[a] = lr_val[c];
                break;
            case OP_MOVE:
                if (a >= target->register_count || b >= target->register_count) { init_ok = 0; break; }
                lr_kind[a] = lr_kind[b]; lr_arg[a] = lr_arg[b]; lr_val[a] = lr_val[b];
                break;
            case OP_CONST:
                if (a >= target->register_count || b >= target->constant_count ||
                    !sf_t2_const_safe(target->constants[b])) { init_ok = 0; break; }
                lr_kind[a] = 0u; lr_arg[a] = 0u; lr_val[a] = target->constants[b];
                break;
            case OP_IVAR_SET: {
                if (a >= target->register_count || b >= target->constant_count || lr_kind[a] > 1u) {
                    init_ok = 0; break;
                }
                const rb_ivar_set_cache *set =
                    &s->ivar_set_cache[(target->site_base + b) & (RB_IVAR_CACHE_SIZE - 1)];
                if (set->epoch != s->shape_epoch || set->old_shape != shape ||
                    set->name != target->constants[b] || !set->new_shape ||
                    set->slot >= T2_VOBJ_MAX_FIELDS ||
                    target->instance_bytes < offsetof(rb_table, shaped_values) + (set->slot + 1u) * sizeof(rb_value)) {
                    init_ok = 0; break;
                }
                f_kind[set->slot] = lr_kind[a];
                f_arg[set->slot] = lr_arg[a];
                f_const[set->slot] = lr_val[a];
                set_mask |= (1u << set->slot);
                sf_t2_record_field(&init_sig, &init_nf, b, set->slot);
                shape = set->new_shape;
                break;
            }
            case OP_FINISH:
                if (k + 1u != n) init_ok = 0;
                break;
            default:
                init_ok = 0;
                break;
            }
            if (!init_ok) break;
        }
        unsigned nf = shape ? (unsigned)shape->slot + 1u : 0u;
        if (!init_ok || !shape || !nf || nf > T2_VOBJ_MAX_FIELDS ||
            set_mask != ((1u << nf) - 1u) || init_nf != nf) {
            oi += o_ins->width; continue;
        }

        /* Scan forward to prove every use of the instance is a matching pure Tier-2-inlined method. */
        rb_jit_slots vset = {0}, gset = {0};
        jit_slot_mark(&vset, o_ins->dst);
        uint8_t last_use[RB_JIT_MAX_SLOTS];
        sf_t2_scan_last_use(ir, code, oi + o_ins->width, last_use);
        uint8_t rewrite[RB_JIT_SF_INSNS];
        memset(rewrite, 0, ir->length); /* 1=NOP */
        int8_t call_way[T2_MAX_INLINE_SITES];
        for (unsigned k = 0; k < T2_MAX_INLINE_SITES; ++k) call_way[k] = -1;

        int ok = 1, saw_use = 0, has_gset = 0;
        uint32_t last_vread_end = 0;
        rb_jit_slots last_vread_vset = {0}, last_vread_gset = {0};
        int last_vread_has_gset = 0;

        for (uint32_t j = oi + o_ins->width; j < ir->length; ) {
            const rb_jit_sf_op *ins = &ir->ops[j];
            uint16_t op = ins->op;
            if (ir->label[j]) break;
            int uses_v = 0, dst = -1, is_guard = sf_op_can_guard(ins);
            switch (op) {
            case OP_MOVE:
                if (jit_slot_has(&vset, ins->b)) {
                    jit_slot_mark(&vset, ins->dst);
                    rewrite[j] = 1;
                    j += ins->width; continue;
                }
                dst = ins->dst;
                break;
            case OP_GET:
                if (ins->b) { ok = 0; break; }
                if (jit_slot_has(&vset, ins->c)) {
                    jit_slot_mark(&vset, ins->dst);
                    rewrite[j] = 1;
                    j += ins->width; continue;
                }
                dst = ins->dst;
                break;
            case OP_SET:
                if (ins->b) { ok = 0; break; }
                if (jit_slot_has(&vset, ins->a)) {
                    jit_slot_mark(&vset, ins->c);
                    rewrite[j] = 1;
                    j += ins->width; continue;
                }
                dst = ins->c;
                break;
            case OP_SELF: case SF_OP_CONST_IMM: case SF_OP_CONST_TBL:
            case SF_OP_VHASH_NEW: case SF_OP_VHASH_GET:
                dst = ins->dst;
                break;
            case SF_OP_VNOP:
                break;
            case SF_OP_VHASH_SET:
                uses_v = jit_slot_has(&vset, ins->c) || jit_slot_has(&vset, ins->c + 1u);
                dst = ins->dst;
                break;
            case SF_OP_CALL_RUBY: {
                int vc_idx = -1;
                for (unsigned k = 0; k < ir->t2_ncalls; ++k)
                    if (ir->t2_calls[k].ir_pc == j && ir->t2_calls[k].nways) { vc_idx = (int)k; break; }
                if (vc_idx < 0 || ins->c >= nmeta) { ok = 0; break; }
                const rb_site *csp = &((const rb_site *)code->metadata)[ins->c];
                for (unsigned ak = 0; ak < csp->argc; ++ak)
                    if (jit_slot_has(&vset, csp->args + ak)) uses_v = 1;
                if (uses_v) break;
                is_guard = 1;
                if (jit_slot_has(&vset, ins->b)) {
                    /* Match a pure, read-only, non-escaping way for (ic->klass, shape). */
                    const rb_jit_t2_call *vc = &ir->t2_calls[vc_idx];
                    int match_w = -1;
                    for (unsigned w = 0; w < vc->nways; ++w) {
                        const rb_jit_t2_way *way = &vc->ways[w];
                        const rb_jit_t2_ic *wic = &cache->t2_ics[way->ic_idx];
                        if (wic->klass == ic->klass &&
                            (!way->has_shape || wic->shape == shape) &&
                            !way->has_self && !way->has_ivar_set) {
                            match_w = (int)w; break;
                        }
                    }
                    if (match_w < 0) { ok = 0; break; }
                    call_way[vc_idx] = (int8_t)match_w;
                    /* Snapshot live aliases AT this consumer call (including receiver reg). */
                    rb_jit_slots live_v = vset;
                    for (unsigned k = code->local_count; k < nreg; ++k)
                        if (jit_slot_has(&live_v, k) && last_use[k] < j)
                            jit_slot_clear(&live_v, k);
                    if (!has_gset) { gset = live_v; has_gset = 1; }
                    else if (memcmp(&gset, &live_v, sizeof(live_v))) { ok = 0; break; }
                    saw_use = 1;
                    jit_slot_clear(&vset, ins->dst);
                    last_vread_end = j + ins->width;
                    last_vread_vset = vset;
                    last_vread_gset = gset;
                    last_vread_has_gset = has_gset;
                    j += ins->width; continue;
                }
                dst = ins->dst;
                break;
            }
            case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
            case RB_Q_FIX_DIV: case RB_Q_FIX_MOD: case RB_Q_FIX_MOD_K:
            case RB_Q_FIX_AND: case RB_Q_FIX_OR: case RB_Q_FIX_XOR:
            case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
            case RB_Q_FIX_GT: case RB_Q_FIX_GE:
            case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ: case RB_Q_ARR_AT:
                uses_v = jit_slot_has(&vset, ins->b) || jit_slot_has(&vset, ins->c);
                dst = ins->dst;
                break;
            case RB_Q_FIX_MOD_POW2: case RB_Q_FIX_DIV_POW2:
            case RB_Q_STR_BYTESIZE: case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY: case RB_Q_HASH_LEN:
                uses_v = jit_slot_has(&vset, ins->b);
                dst = ins->dst;
                break;
            default:
                ok = 0;
                break;
            }
            if (!ok || uses_v) break;
            if (is_guard) {
                rb_jit_slots live_v = vset;
                for (unsigned k = code->local_count; k < nreg; ++k)
                    if (jit_slot_has(&live_v, k) && last_use[k] < j)
                        jit_slot_clear(&live_v, k);
                if (!has_gset) { gset = live_v; has_gset = 1; }
                else if (memcmp(&gset, &live_v, sizeof(live_v))) break;
            }
            if (dst >= 0) jit_slot_clear(&vset, (unsigned)dst);
            j += ins->width;
        }

        if (saw_use && last_vread_end > oi &&
            (!(ir->flags & SF_META_VIRTUAL) || last_vread_end <= ir->varr_ip || oi >= ir->varr_end) &&
            (!ir->is_loop || (unsigned)RB_JIT_MAX_TRIPS * (ir->length + n + dsteps + 64u) < 58000u)) {
            int all_dead = 1;
            for (unsigned k = 0; k < nreg; ++k) {
                if (!jit_slot_has(&last_vread_vset, k)) continue;
                if (!sf_dead_outside(code, k, ir->start_ip + oi, ir->start_ip + last_vread_end)) {
                    all_dead = 0; break;
                }
            }
            uint8_t aliases[SF_VARR_ALIASES];
            uint8_t nalias = 0;
            if (all_dead && last_vread_has_gset) {
                for (unsigned k = 0; k < nreg; ++k) {
                    if (!jit_slot_has(&last_vread_gset, k)) continue;
                    if (nalias >= SF_VARR_ALIASES) { all_dead = 0; break; }
                    aliases[nalias++] = (uint8_t)k;
                }
            }
            uint16_t vobj_ic = 0;
            if (all_dead && sf_t2_alloc_ic(s, cache, ic->klass, shape, target,
                                            init_sig, (uint8_t)(init_nf | 0x80u), owner_slot, &vobj_ic)) {
                o_ins->op = SF_OP_VOBJ_NEW;
                for (uint32_t j = oi + o_ins->width; j < last_vread_end; ) {
                    if (rewrite[j] == 1) ir->ops[j].op = SF_OP_VNOP;
                    j += ir->ops[j].width;
                }
                for (unsigned k = 0; k < ir->t2_ncalls; ++k) {
                    if (call_way[k] >= 0) {
                        ir->t2_calls[k].vobj_way = call_way[k];
                        /* Consumer way never checks ic->shape on fast path; mark virtual-only. */
                        uint16_t wic_idx = ir->t2_calls[k].ways[call_way[k]].ic_idx;
                        if (cache->t2_ics && wic_idx < T2_IC_CAP)
                            cache->t2_ics[wic_idx].nfields |= 0x80u;
                    }
                }
                ir->t2_vobj = (rb_jit_t2_vobj){
                    1u, (uint8_t)oi, (uint8_t)last_vread_end, (uint8_t)sp->argc, (uint8_t)sp->args,
                    (uint8_t)nf, (uint8_t)(n + dsteps), nalias,
                    {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}, vobj_ic
                };
                for (unsigned k = 0; k < nalias; ++k) ir->t2_vobj.alias[k] = aliases[k];
                for (unsigned k = 0; k < nf; ++k) {
                    ir->t2_vobj.field_kind[k] = f_kind[k];
                    ir->t2_vobj.field_arg[k] = f_arg[k];
                    ir->t2_vobj.field_const[k] = f_const[k];
                }
                ir->flags |= SF_META_T2_VMAT;
                sf_propagate_facts(s, ir, code);
                return;
            }
        }
        oi += o_ins->width;
    }
}

/* Distilled Tier-2 admission gate: skip cold multi-class ORM swarms that lack
 * both virtualizable allocations and small inlinable callees. */
static RB_JIT_COMPILER int sf_t2_should_skip(const rb_jit_cache *cache, const rb_code *code,
                                             const rb_jit_sf_ir *ir) {
    if (ir->is_loop || cache->body_compiled < 24u) return 0;
    for (unsigned i = 0; i < ir->length; i += ir->ops[i].width) {
        uint16_t op = ir->ops[i].op;
        if (op == RB_Q_CLASS_NEW || op == OP_HASH || op == OP_ARRAY) return 0;
        if (op == SF_OP_CALL_RUBY && ir->ops[i].cond == SF_CALL_PLAIN && cache->sf_edges_used) {
            uint32_t packed = (uint32_t)ir->ops[i].c |
                              (((uint32_t)ir->ops[i].literal & 0xffffu) << 8);
            for (unsigned e = 0; e < RB_JIT_SF_EDGES; ++e) {
                const rb_jit_sf_edge *ed = &cache->sf_edges[e];
                if (ed->caller == code && ed->packed == packed && ed->target &&
                    (ed->target->h.flags & RB_CODE_SEALED) &&
                    (ed->target->word_count - ed->target->seed_pc) <= 4u * 40u)
                    return 0;
            }
        }
    }
    return 1;
}

static RB_JIT_COMPILER int sf_t2_optimize(rb_state *s, rb_jit_sf_ir *ir, const rb_code *code,
                                          uint16_t owner_slot, rb_jit_t2_call *calls_buf) {
    ir->tier2 = 1;
    int had_varr = (ir->flags & SF_META_VIRTUAL) != 0;
    if (ir->is_loop) {
        sf_t2_licm(s, ir, code);
        sf_propagate_facts(s, ir, code);
    }
    sf_t2_inline_calls(s, ir, code, owner_slot, calls_buf);
    sf_t2_vhash(s, ir, code);
    sf_t2_vobj(s, ir, code, owner_slot);
    if (!(ir->flags & SF_META_VIRTUAL)) sf_scalar_replace_arrays(s, ir, code);
    unsigned alias_opps = sf_alias_types(ir, code->register_count);
    return ir->t2_licm_n != 0 || ir->t2_ncalls != 0 || ir->t2_vhash.active ||
           ir->t2_vobj.active || (!had_varr && (ir->flags & SF_META_VIRTUAL)) ||
           alias_opps != 0;
}

static RB_JIT_COMPILER void jit_compile_safepoint(rb_state *s, const rb_frame *r, rb_jit_site *site,
                                              rb_jit_loop *loop, int mode) {
    int is_loop = mode == 1;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    const rb_code *code = r->code;
    uint64_t begin = cpu_ns();
    rb_jit_sf_ir ir;
    uint8_t page_code[RB_JIT_PAGE];
    rb_jit_emit_stats stats = {0};
    memset(&ir, 0, sizeof(ir));
    ++cache->attempts;
    loop->retry = UINT32_MAX;

    int t2_tier2 = loop->t2_state == T2_PENDING;
    if (t2_tier2) loop->t2_state = T2_DONE;
    uint32_t start_ip = is_loop ? (site->pc >> 2) : (code->seed_pc >> 2);
    uint32_t end_ip = is_loop
        ? (r->handler < code->handler_count ? (code->handlers[r->handler].entry_pc >> 2) : 0u)
        : (code->word_count >> 2);
    int skip_reader = 0;
    if (t2_tier2) {
        if (!loop->entry || !sf_info(loop)->reader_shape) {
            skip_reader = 1;
        } else {
            uint32_t lim = end_ip ? end_ip : (code->word_count >> 2);
            for (uint32_t p = start_ip; p < lim && p < start_ip + RB_JIT_SF_INSNS; ++p) {
                if ((code->words[p] & 255u) == RB_Q_CLASS_NEW) { skip_reader = 1; break; }
            }
        }
    }
    int status = analyze_safepoint(s, &ir, r, start_ip, end_ip, mode, skip_reader);
    rb_jit_t2_call t2_calls_buf[T2_MAX_INLINE_SITES];
    if (t2_tier2 && loop->entry) {
        int downgraded = (status != ANALYZE_READY ||
                          ir.length < loop->weight ||
                          (ir.retry_send && (!sf_info(loop)->retry_send ||
                                             ir.retry_send < sf_info(loop)->retry_send)));
        if (!downgraded) {
            for (unsigned di = 0; di < ir.length; di += ir.ops[di].width) {
                if (ir.ops[di].op == SF_OP_EXIT &&
                    (code->words[start_ip + di] & 255u) == RB_Q_SEND_RUBY) {
                    downgraded = 1;
                    break;
                }
            }
        }
        if (downgraded || sf_t2_should_skip(cache, code, &ir)) {
            loop->misses = 0;
            loop->retry = 0;
            uint64_t now = cpu_ns();
            if (begin && now >= begin) cache->compile_ns += now - begin;
            return;
        }
        uint16_t slot_id = (uint16_t)(loop - cache->loops);
        int changed = sf_t2_optimize(s, &ir, code, slot_id, t2_calls_buf);
        if (!changed && !(is_loop && site->hits >= 256u)) {
            loop->misses = 0;
            loop->retry = 0;
            uint64_t now = cpu_ns();
            if (begin && now >= begin) cache->compile_ns += now - begin;
            return;
        }
    }
    /* Require progress through the rest of the basic block. Quickening
     * one arithmetic op before another unsupported send is not enough. */
    if (status == ANALYZE_READY && loop->entry && !t2_tier2 &&
        sf_info(loop)->retry_send && sf_info(loop)->retry_send <= ir.length) {
        unsigned i = sf_info(loop)->retry_send - 1u;
        while (i < ir.length) {
            const rb_jit_sf_op *op = &ir.ops[i];
            if (op->op == SF_OP_EXIT || !op->width) {
                status = ANALYZE_UNSUPPORTED;
#ifdef RB_JIT_DIAG
                ir.diag_reject_reason = RB_JIT_REJ_NO_PROGRESS;
                ir.diag_reject_pc = (start_ip + i) << 2;
                ir.diag_reject_op = (code->words[start_ip + i] & 255u) + 1u;
#endif
                break;
            }
            if (op->op == OP_FINISH || op->op == OP_RETURN || op->op == OP_JUMP || op->op == OP_KEY_DEFAULT || op->op == OP_BRANCH_TRUE ||
                op->op == OP_BRANCH_FALSE || op->op == RB_Q_FIX_LT_BF || op->op == RB_Q_FIX_GT_BF)
                break;
            i += op->width;
        }
    }
    int emitted = 0;
    if (status == ANALYZE_READY) {
        emitted = rb_jit_arch_emit_safepoint(&ir, page_code, &stats) &&
                  align16(stats.size) <= RB_JIT_PAGE;
        if (!emitted && ir.t2_ncalls && !ir.t2_vobj.active && !ir.t2_vhash.active) {
            ir.t2_ncalls = 0;
            stats = (rb_jit_emit_stats){0};
            emitted = rb_jit_arch_emit_safepoint(&ir, page_code, &stats) &&
                      align16(stats.size) <= RB_JIT_PAGE;
        }
    }
    if (emitted && loop->entry && t2_tier2 &&
        stats.size == loop->size && !memcmp(loop->entry, page_code, stats.size)) {
        loop->misses = 0;
        loop->retry = 0;
        uint64_t now = cpu_ns();
        if (begin && now >= begin) cache->compile_ns += now - begin;
        return;
    }
    if (emitted) {
        if (t2_tier2 && loop->entry && cache->pages[loop->page_index].live > 1u) {
            int tmp_new = 0;
            if (arena_find_page(s, align16(stats.size), &tmp_new) < 0) {
                loop->misses = 0;
                loop->retry = 0;
                uint64_t now = cpu_ns();
                if (begin && now >= begin) cache->compile_ns += now - begin;
                return;
            }
        }
        int was_paused = loop->entry && loop->sf_penalty;
        rb_jit_sf_meta meta = { ir.self_shape, ir.reader_shape, ir.reader_key, ir.flags,
                                ir.reader_pc, ir.retry_send };
        loop->weight = (uint8_t)(ir.length > 255 ? 255 : ir.length);
        if (!make_room(s, loop, stats.size, site->hits) ||
            !publish(s, loop, page_code, stats.size, is_loop ? r->handler : 0u, &meta, sizeof(meta))) {
            ++cache->denied;
            if (loop->entry) {
                loop->misses = 0;
                loop->retry = 0;
            }
#ifdef RB_JIT_DIAG
            if (cache->diag) {
                rb_jit_diag_site *ds = &cache->diag->sites[site - cache->profile.sites];
                ds->reject_reason = RB_JIT_REJ_DENIED;
            }
#endif
        } else {
            loop->kind = (uint8_t)(is_loop ? RB_JIT_K_SF_LOOP :
                                   (mode == 2 && ir.length <= RB_JIT_SF_MIN_WORK)
                                   ? RB_JIT_K_SF_CALLEE : RB_JIT_K_SF_BODY);
            if (t2_tier2) {
                loop->t2_state = T2_DONE;
            } else if (!loop->t2_state) {
                loop->t2_state = T2_TIER1;
                loop->t2_flags = 0;
            }
            if (!is_loop && !t2_tier2) ++cache->body_compiled;
            if (was_paused) {
                ++cache->sf_resumes;
#ifdef RB_JIT_DIAG
                if (cache->diag) ++cache->diag->sites[site - cache->profile.sites].resumes;
#endif
            }
            if (meta.self_shape) {
                ++cache->shapes;
                mark_shape_used(s, meta.self_shape);
            }
            if (meta.reader_shape) {
                ++cache->shapes;
                mark_shape_used(s, meta.reader_shape);
            }
            if (loop->versions || t2_tier2) ++cache->recompiled;
            if (!t2_tier2) ++loop->versions;
            loop->misses = 0;
            loop->retry = 0;
            cache->guard_tests += stats.guard_tests;
#ifdef RB_JIT_DIAG
            if (cache->diag) {
                rb_jit_diag_site *ds = &cache->diag->sites[site - cache->profile.sites];
                ds->start_pc = start_ip << 2;
                ds->reject_reason = RB_JIT_REJ_NONE;
            }
#endif
        }
    } else if (loop->entry) {
        /* The longer path did not fit. Keep the old prefix and do not
         * spend more compilation time on this exit in the current epoch. */
        loop->versions = RB_JIT_VERSIONS;
        loop->retry = 0;
#ifdef RB_JIT_DIAG
        if (cache->diag) {
            rb_jit_diag_site *ds = &cache->diag->sites[site - cache->profile.sites];
            ds->reject_reason = ir.diag_reject_reason ? ir.diag_reject_reason : RB_JIT_REJ_EMIT;
            ds->reject_pc = ir.diag_reject_pc;
            ds->reject_op = ir.diag_reject_op;
        }
#endif
    } else if (status == ANALYZE_RETRY) {
        if (!is_loop) loop->retry_send = ir.retry_send <= RB_JIT_SF_INSNS ? ir.retry_send : 0;
        loop->retry = sf_retry_analysis(site);
#ifdef RB_JIT_DIAG
        if (cache->diag) {
            rb_jit_diag_site *ds = &cache->diag->sites[site - cache->profile.sites];
            ds->start_pc = start_ip << 2;
            ds->reject_reason = RB_JIT_REJ_RETRY_SEND;
            ds->reject_pc = ir.diag_reject_pc;
            ds->reject_op = ir.diag_reject_op;
        }
#endif
    }
#ifdef RB_JIT_DIAG
    else if (cache->diag) {
        rb_jit_diag_site *ds = &cache->diag->sites[site - cache->profile.sites];
        ds->start_pc = start_ip << 2;
        ds->reject_reason = ir.diag_reject_reason ? ir.diag_reject_reason :
            (status == ANALYZE_READY ? RB_JIT_REJ_EMIT :
             (code->handler_count && !is_loop ? RB_JIT_REJ_HANDLERS : RB_JIT_REJ_UNSUPPORTED));
        ds->reject_pc = ir.diag_reject_pc;
        ds->reject_op = ir.diag_reject_op;
    }
#endif
    uint64_t finish = cpu_ns();
    if (finish >= begin && begin) {
        uint64_t ns = finish - begin;
        cache->compile_ns += ns;
        loop->cost_us = ns / 1000 >= UINT8_MAX ? UINT8_MAX : (uint8_t)(ns / 1000 + 1);
    }
}

/* Feedback only. Never include this credit in a region's VM step count. */
static unsigned sf_nested_credit(uint64_t nested) {
    return nested > 64u ? 256u : (unsigned)nested * 4u;
}

/* A helper saves less dispatch than inline code and pays for the native
 * call boundary. Score bodies even on normal return. A loop completing a
 * backedge amortizes entry across iterations. */
static void sf_feedback(rb_jit_cache *cache, rb_jit_site *site, rb_jit_loop *loop,
                        unsigned reason, unsigned trips, unsigned steps, unsigned helpers,
                        unsigned nested) {
    enum { WINDOW = 16, TARGET = WINDOW * RB_JIT_SF_MIN_WORK, MAX_SHIFT = 3,
           HELPER_COST = 3, LOOP_EXIT_COST = 8, SHORT_LOOP_PREFIX = 32 };
    _Static_assert(TARGET <= UINT8_MAX, "safepoint work fits its counter");
    loop->retry = 0;
    if (reason != RB_JIT_OOM) {
        if (reason == RB_JIT_DONE || trips > 0 || nested > 0) loop->t2_flags |= 1u;
        if (loop->t2_state == T2_TIER1 &&
            (!sf_info(loop)->retry_send || loop->versions >= RB_JIT_VERSIONS ||
             (reason == RB_JIT_DONE && !loop->misses && site->hits >= 192u)) &&
            (reason == RB_JIT_DONE || reason == RB_JIT_POLL || trips >= 16u) &&
            (trips >= 32u || site->hits >= 128u) &&
            loop->versions <= RB_JIT_VERSIONS) {
            loop->t2_state = T2_PENDING;
            loop->misses = REBUILD;
            loop->retry = sf_retry(site, 1);
            return;
        }
    }
    if (reason == RB_JIT_POLL || reason == RB_JIT_OOM) return;
    if (loop->kind == RB_JIT_K_SF_BODY && reason == RB_JIT_SIDE && !trips && !nested &&
        !(loop->t2_flags & 1u) && loop->sf_penalty >= 1u) {
        loop->retry = sf_retry(site, 4096u);
        sf_edges_drop_slot(cache, (uint16_t)(1u + (loop - cache->loops)));
        ++cache->sf_pauses;
        ++cache->backoffs;
        return;
    }
    if (reason == RB_JIT_GUARD && !trips) {
        if (loop->misses < MISS_LIMIT + MAX_SHIFT) ++loop->misses;
#if RB_JIT_ORM_OPS
        if (loop->kind == RB_JIT_K_SF_BODY && loop->misses == 1) return;
#endif
        unsigned shift = loop->misses > MISS_LIMIT ? loop->misses - MISS_LIMIT : 0;
        if (loop->misses >= MISS_LIMIT) ++cache->backoffs;
        loop->retry = sf_retry(site, RB_JIT_HOT << shift);
        sf_edges_drop_slot(cache, (uint16_t)(1u + (loop - cache->loops)));
        return;
    }
    loop->misses = 0;
    unsigned cost = helpers * HELPER_COST +
        (loop->kind == RB_JIT_K_SF_LOOP && !trips && reason == RB_JIT_SIDE ? LOOP_EXIT_COST : 0u);
    unsigned work = steps > cost ? steps - cost : 0;
#if RB_JIT_LOOP_FEEDBACK
    /* Entering a safepoint loop and side-exiting on a short prefix without
     * completing a backedge or productive nested calls pays probe + entry
     * overhead on every iteration. Pause and re-probe progressively. */
    if (loop->kind == RB_JIT_K_SF_LOOP && !trips && reason == RB_JIT_SIDE &&
        !nested && steps < SHORT_LOOP_PREFIX)
        work = 0;
#else
    (void)nested;
#endif
    unsigned min_done = helpers ? RB_JIT_SF_MIN_WORK : 4u;
    if (trips || (reason == RB_JIT_DONE && work >= min_done)) {
        if (trips >= WINDOW && loop->sf_penalty) {
            loop->sf_samples = loop->sf_work = loop->sf_penalty = 0;
            ++cache->sf_resumes;
#ifdef RB_JIT_DIAG
            if (cache->diag) ++cache->diag->sites[site - cache->profile.sites].resumes;
#endif
            return;
        }
        if (!loop->sf_samples && !loop->sf_penalty) return;
        work = 2 * RB_JIT_SF_MIN_WORK;
    }
    work += loop->sf_work;
    loop->sf_work = (uint8_t)(work > TARGET ? TARGET : work);
    if (++loop->sf_samples < WINDOW) return;
    loop->sf_samples = loop->sf_work = 0;
    if (work < TARGET) {
        loop->retry = sf_retry(site, RB_JIT_HOT << loop->sf_penalty);
        sf_edges_drop_slot(cache, (uint16_t)(1u + (loop - cache->loops)));
        if (loop->sf_penalty < MAX_SHIFT) ++loop->sf_penalty;
        ++cache->sf_pauses;
        ++cache->backoffs;
#ifdef RB_JIT_DIAG
        if (cache->diag) ++cache->diag->sites[site - cache->profile.sites].pauses;
#endif
    } else if (loop->sf_penalty) {
        loop->sf_penalty = 0;
        ++cache->sf_resumes;
#ifdef RB_JIT_DIAG
        if (cache->diag) ++cache->diag->sites[site - cache->profile.sites].resumes;
#endif
    }
}

static RB_NO_UBSAN_FN uint64_t execute_safepoint(rb_state *s, const rb_frame *r, rb_jit_site *site,
                                  rb_jit_loop *loop, uint32_t start_ip) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    rb_fiber *f = s->current;
    const rb_code *code = r->code;
    const rb_jit_sf_meta *meta = sf_info(loop);
    int is_loop = loop->kind == RB_JIT_K_SF_LOOP;

    /* Only the VM polls. Helpers publish their results in the register
     * window and return to it as soon as allocation debt requires work. */
    assert(s->gc.phase == RB_GC_IDLE && s->gc.debt < s->gc.threshold);
    if ((meta->flags & SF_META_VIRTUAL) && (s->heap_limit != SIZE_MAX || rb_gc_observed))
        return 0;
    if (RB_UNLIKELY(s->heap_limit != SIZE_MAX || rb_gc_observed))
        sf_edges_clear(cache);
    /* Inlined sends (including ===) still consume invocation serials.
     * Reserve headroom for a reader and two identities per word. */
    if (RB_UNLIKELY(s->next_identity > UINT64_MAX -
                    MAX_SLICES * RB_JIT_MAX_TRIPS * (2u * RB_JIT_SF_INSNS + 1u))) return 0;

    rb_jit_sf_ctx *ctx = &cache->sf_ctx;
    if (RB_UNLIKELY(!ctx->s)) {
        ctx->s = s;
        ctx->fns = &jit_sf_helpers;
        ctx->cls_array = (const rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]);
        ctx->cls_string = (const rb_class *)rb_header_of(s->core[RB_CORE_STRING]);
        ctx->cls_hash = (const rb_class *)rb_header_of(s->core[RB_CORE_HASH]);
    }
    ctx->r = r;
    ctx->code = code;
    ctx->constants = code->constants;
    ctx->regs = f->values + r->base;
    ctx->f = f;
    ctx->sf_edges = cache->sf_edges;
    ctx->outer_regs = NULL;
    if ((meta->flags & SF_META_OUTER) && (r->flags & RB_F_LIVE_OUTER)) {
        const rb_frame *owner = (r->flags & RB_F_LIVE_OUTER) ? &f->frames[r->outer_frame] : NULL;
        if (rb_direct_local(owner)) ctx->outer_regs = f->values + owner->base;
    }
    ctx->self_ivars = NULL;
    if (meta->self_shape && rb_is_heap(r->self)) {
        rb_table *t = rb_header_of(r->self)->ivars;
        const rb_shape *need = rb_shape_by_id(s, meta->self_shape);
        if (t && (t->h.flags & RB_TABLE_SHAPED) &&
#if RB_JIT_ORM_OPS
            sf_shape_has_prefix(t->shape, need)
#else
            t->shape == need
#endif
        )
            ctx->self_ivars = t;
    }
    ctx->self = r->self;
    ctx->keywords = r->keywords;
    ctx->cur_method = (r->block == RB_NIL) ? r->method : NULL;
    ctx->cur_origin = (r->block == RB_NIL) ? r->lookup_origin : NULL;
    ctx->identities = 0;
    ctx->extra_steps = 0;
    ctx->call_steps = 0;
    ctx->helper_calls = 0;
    ctx->nested_hits = 0;
    ctx->nested_inlined = 0;
    ctx->reader_hits = 0;
    ctx->builtin_sends = 0;
    ctx->reader_shape = NULL;
    uint16_t reader_key = meta->reader_key;
    ctx->reader_key = reader_key;
    ctx->depth = 0;
    ctx->promoting = 0;
    ctx->shape_writes = 0;
    ctx->slow_flags = (uint8_t)((s->jit_enabled ? SF_SLOW_PROFILE : 0u) |
        (cache->committed >= (s->jit_limit >> 1) ? SF_SLOW_EVICT : 0u));
    ctx->tail_depth = 0;
    ctx->tail_max = (meta->flags & SF_META_TAIL) ? sf_tail_budget(s, f, ctx, code->register_count) : 0u;
    ctx->unwind_len = 0;
    ctx->unwind_reason = 0;
    if (RB_UNLIKELY((meta->flags & SF_META_T2_VMAT) &&
                    (f->value_count + 10u > f->value_capacity ||
                     s->heap_limit != SIZE_MAX || rb_gc_observed || (s->flags & RB_STRESS))))
        return 0;
    ctx->t2_ics = (f->frame_count + 2u <= f->frame_capacity &&
                   s->next_identity <= UINT64_MAX - 65536u) ? cache->t2_ics : NULL;
    if (meta->reader_shape) {
        unsigned w = code->words[start_ip + meta->reader_pc];
        if ((w & 255u) != RB_Q_SEND_RUBY || code->ic_epoch != s->quick_epoch ||
            (w >> 24) >= code->ic_count) return 0;
        const rb_site_ic *ic = &code->ics[w >> 24];
        /* Leave enough space to perform the original SEND on any exit. */
        if (!ic->klass || !ic->target || ic->target != cache->profile.sites[reader_key].code ||
            f->frame_count >= f->frame_capacity ||
            ic->target->register_count + 3u > f->value_capacity - f->value_count)
            return 0;
        ctx->reader_class = ic->klass;
        ctx->reader_shape = rb_shape_by_id(s, meta->reader_shape);
        if (!ctx->reader_shape) return 0;
    }

    typedef uint64_t (*native_sf)(rb_value *, rb_jit_sf_ctx *);
    native_sf run;
    _Static_assert(sizeof(run) == sizeof(loop->entry), "native entry address size");
    memcpy(&run, &loop->entry, sizeof(run));

    rb_value *values = f->values + r->base;
    unsigned slices = 0, trips = 0, steps = 0, reason;
    uint64_t result;
    cache->in_jit = 1;
    do {
        result = run(values, ctx);
        ++slices;
        trips += (unsigned)(result >> 48);
        steps += (unsigned)(result >> 32) & 0xffffu;
        reason = (unsigned)(result >> 16) & 0xffffu;
        if (!is_loop || reason != RB_JIT_POLL || ctx->unwind_len) break;
        ++cache->yields;
        if (!loop->entry || cache->deferred_unmap || cache->deferred_release || !can_run_sf(s, code)) break;
        s->gc.metrics.last_step = 0;
    } while (slices < MAX_SLICES);
    cache->in_jit = 0;

    unsigned relative = (unsigned)result & 0xffffu;
    unsigned total_steps = steps + ctx->extra_steps + ctx->call_steps;
    uint64_t id_base = s->next_identity + ctx->reader_hits + ctx->builtin_sends;
    s->next_identity += ctx->identities + ctx->reader_hits + ctx->builtin_sends;
    if (ctx->reader_hits) {
        cache->inlined += ctx->reader_hits;
        rb_jit_site *method = &cache->profile.sites[reader_key];
        if (s->jit_enabled) method->hits = after(method->hits, ctx->reader_hits);
    }
    if (RB_UNLIKELY(s->jit_enabled && (meta->flags & SF_META_TAIL) && ctx->nested_hits)) {
        for (uint64_t k = 0; k < ctx->nested_hits; ++k) rb_jit_record(s, code, RB_JIT_ENTRY);
    }

    if (RB_UNLIKELY(ctx->tail_depth)) {
        rb_frame *top = &f->frames[f->frame_count - 1];
        relative = sf_unwind_tail(ctx, (rb_code *)code, top->method, top->lookup_origin,
                                  r->base, relative, reason, id_base, top->invocation,
                                  0, 0, ctx->self, 1);
        top->self = ctx->tail[0].self;
    }

    if (RB_UNLIKELY(ctx->unwind_len)) {
        rb_frame *top = &f->frames[f->frame_count - 1];
        top->pc = (start_ip + relative) << 2;
        for (int k = (int)ctx->unwind_len - 1; k >= 0; --k) {
            rb_frame *parent = &f->frames[f->frame_count - 1];
            rb_frame *nf = &f->frames[f->frame_count++];
            const rb_jit_sf_unwind *u = &ctx->unwind[k];
            nf->method = u->body;
            nf->lookup_origin = u->origin;
            nf->call_flags = u->call_flags;
            nf->destination = parent->base + u->caller_dst;
            nf->invocation = u->invocation;
            nf->code = u->code;
            nf->env = NULL;
            nf->cref = u->code ? u->code->cref : NULL;
            nf->self = u->self;
            nf->block = RB_NIL;
            nf->keywords = u->keywords;
            nf->base = nf->arg_base = u->base;
            nf->nslot = u->code ? u->code->register_count : u->argc + 1u;
            nf->pc = u->pc;
            nf->previous = f->frame_count - 2;
            nf->argc = u->argc;
            nf->flags = RB_F_BYTECODE | RB_F_LAZY_ENV | RB_F_FAST_EXIT | RB_F_FAST_RETURN | u->frame_flags;
            nf->return_home.fiber = f->identity;
            nf->return_home.invocation = u->invocation;
            nf->break_home = (rb_target){0, 0};
            nf->handler = nf->continuation = RB_NO_INDEX;
            nf->unwind_base = f->cont_count;
            if (u->frame_flags & RB_F_BUILTIN) {
                nf->flags = RB_F_BUILTIN;
                nf->return_home = (rb_target){0,0};
                nf->continuation = f->cont_count++;
                rb_cont *c = &f->continuations[nf->continuation];
                *c = (rb_cont){0};
                c->stage = 3;
                c->pending.value = RB_NIL;
            }
        }
        uint32_t ureason = ctx->unwind_reason;
        if (RB_UNLIKELY(cache->deferred_release)) {
            rb_jit_release(s);
            return ((uint64_t)total_steps << 32) | RB_JIT_RET_UNWOUND |
                   (ureason == RB_JIT_OOM ? RB_JIT_RET_OOM : 0u);
        }
        if (RB_UNLIKELY(cache->deferred_unmap)) jit_flush_unmap(s);
        cache->safepoint_calls += ctx->helper_calls;
        cache->body_hits += ctx->nested_hits;
        cache->body_finishes += ctx->nested_hits;
        cache->body_steps += ctx->call_steps;
        cache->inlined += ctx->nested_inlined;
        if (is_loop) {
            cache->entries += slices;
            cache->iterations += trips;
            cache->steps += steps + ctx->extra_steps;
            cache->clock += trips;
            if (trips || total_steps >= 4) loop->last_use = cache->clock;
            site->hits = after(site->hits, trips);
        } else {
            ++cache->body_hits;
            cache->body_steps += steps + ctx->extra_steps;
            ++cache->clock;
            loop->last_use = cache->clock;
        }
        if (loop->entry && ureason != RB_JIT_OOM && !(ureason == RB_JIT_GUARD && ctx->promoting)) {
            uint64_t nested = ctx->nested_hits + ctx->nested_inlined;
            unsigned nbonus = sf_nested_credit(nested);
            sf_feedback(cache, site, loop, ureason == RB_JIT_POLL ? RB_JIT_POLL : RB_JIT_SIDE,
                        trips, steps + ctx->call_steps + ctx->builtin_sends + nbonus,
                        ctx->helper_calls, (unsigned)(nested > 255u ? 255u : nested));
        }
#ifdef RB_JIT_DIAG
        if (cache->diag) {
            rb_jit_diag_site *ds = &cache->diag->sites[site - cache->profile.sites];
            ds->start_pc = start_ip << 2;
            ds->entries += is_loop ? slices : 1u;
            ds->trips += trips;
            ds->steps += total_steps;
            ds->helpers += ctx->helper_calls;
            ds->nested_hits += ctx->nested_hits;
            ds->nested_inlined += ctx->nested_inlined;
            ++ds->unwind_exits;
            if (ureason == RB_JIT_POLL) ++ds->poll_exits;
            else if (ureason == RB_JIT_OOM) ++ds->oom_exits;
            else if (ureason == RB_JIT_GUARD) { ++ds->guard_exits; if (is_loop && !trips) ++ds->zero_trip_exits; }
            else { ++ds->side_exits; if (is_loop && !trips) ++ds->zero_trip_exits; }
            uint32_t eip = start_ip + relative;
            ds->last_exit_pc = eip << 2;
            ds->last_exit_op = eip < (code->word_count >> 2) ? ((code->words[eip] & 255u) + 1u) : (OP_COUNT + 1u);
        }
#endif
        uint32_t uflags = RB_JIT_RET_UNWOUND;
        if (ureason == RB_JIT_OOM) uflags |= RB_JIT_RET_OOM;
        else if (ureason == RB_JIT_POLL) uflags |= RB_JIT_RET_POLL;
        return ((uint64_t)total_steps << 32) | uflags;
    }

    steps = total_steps;

    if (RB_UNLIKELY(cache->deferred_release)) {
        rb_jit_release(s);
        return ((uint64_t)steps << 32) | (start_ip + relative);
    }
    if (RB_UNLIKELY(cache->deferred_unmap)) jit_flush_unmap(s);

    cache->safepoint_calls += ctx->helper_calls;
    cache->body_hits += ctx->nested_hits;
    cache->body_finishes += ctx->nested_hits;
    cache->body_steps += ctx->call_steps;
    cache->inlined += ctx->nested_inlined;
    if (is_loop) {
        cache->entries += slices;
        cache->iterations += trips;
        cache->steps += steps - ctx->call_steps;
        cache->clock += trips;
        if (trips || steps >= 4) loop->last_use = cache->clock;
        site->hits = after(site->hits, trips);
    } else {
        ++cache->body_hits;
        cache->body_steps += steps - ctx->call_steps;
        if (reason == RB_JIT_DONE) ++cache->body_finishes;
        if (reason == RB_JIT_SIDE) ++cache->body_side_exits;
        if (reason == RB_JIT_POLL) ++cache->body_polls;
        ++cache->clock;
        loop->last_use = cache->clock;
    }
    if (reason == RB_JIT_GUARD) ++cache->guards;
    if (reason == RB_JIT_SIDE) ++cache->side_exits;
#ifdef RB_JIT_DIAG
    if (cache->diag) {
        rb_jit_diag_site *ds = &cache->diag->sites[site - cache->profile.sites];
        ds->start_pc = start_ip << 2;
        ds->entries += is_loop ? slices : 1u;
        ds->trips += trips;
        ds->steps += steps;
        ds->helpers += ctx->helper_calls;
        ds->nested_hits += ctx->nested_hits;
        ds->nested_inlined += ctx->nested_inlined;
        if (reason == RB_JIT_DONE) ++ds->finishes;
        else if (reason == RB_JIT_SIDE) { ++ds->side_exits; if (is_loop && !trips) ++ds->zero_trip_exits; }
        else if (reason == RB_JIT_GUARD) { ++ds->guard_exits; if (is_loop && !trips) ++ds->zero_trip_exits; }
        else if (reason == RB_JIT_POLL) ++ds->poll_exits;
        else if (reason == RB_JIT_OOM) ++ds->oom_exits;
        if (reason != RB_JIT_DONE && reason != RB_JIT_POLL) {
            uint32_t eip = start_ip + relative;
            ds->last_exit_pc = eip << 2;
            ds->last_exit_op = eip < (code->word_count >> 2) ? ((code->words[eip] & 255u) + 1u) : (OP_COUNT + 1u);
        }
    }
#endif
    if (reason == RB_JIT_OOM) return ((uint64_t)steps << 32) | RB_JIT_RET_OOM | (start_ip + relative);
    uint32_t ret_flags = (reason == RB_JIT_POLL) ? RB_JIT_RET_POLL : 0u;

    /* Constructor bytecodes replayed inside a helper still count towards
     * the VM budget, but do not represent inline work. */
    if (loop->entry && !(reason == RB_JIT_GUARD && ctx->promoting)) {
        /* An unquickened builtin send also bypasses method dispatch.
         * Credit that work only in feedback, never in VM step counts. */
        uint64_t nested = ctx->nested_hits + ctx->nested_inlined;
        unsigned nbonus = sf_nested_credit(nested);
        sf_feedback(cache, site, loop, reason, trips,
                    steps - ctx->extra_steps + ctx->builtin_sends + nbonus,
                    ctx->helper_calls, (unsigned)(nested > 255u ? 255u : nested));
        /* A growing collection or cold branch can delay quickening past the
         * first compilation. Only rebuild on evidence from the actual exit. */
        if (reason == RB_JIT_SIDE && loop->versions < RB_JIT_VERSIONS) {
            uint8_t cur_op = (uint8_t)(code->words[start_ip + relative] & 255u);
            if ((meta->retry_send == relative + 1u && cur_op != OP_SEND) ||
                (meta->retry_send == RB_JIT_RETRY_MULTI && cur_op >= RB_Q_FIX_ADD)) {
                ((rb_jit_sf_meta *)loop->meta)->retry_send = (uint8_t)(relative + 1u);
                loop->misses = REBUILD;
                loop->retry = sf_retry(site, 1);
            }
        }
    } else if (loop->entry && reason == RB_JIT_GUARD && ctx->promoting == 2 &&
               loop->versions < RB_JIT_VERSIONS) {
        /* An SF_OP_LEAF site was quickened since compilation; upgrade to the
         * quickened opcode instead of repeatedly bailing for serial parity. */
        ((rb_jit_sf_meta *)loop->meta)->retry_send = (uint8_t)(relative + 1u);
        loop->misses = REBUILD;
        loop->retry = sf_retry(site, 1);
    }
    return ((uint64_t)steps << 32) | ret_flags | (start_ip + relative);
}

RB_NOINLINE uint64_t rb_jit_body(rb_state *s, const rb_frame *r) {
    rb_code *code = r->code;
    if (!s->fast_alloc || s->jit_mode != RB_JIT_DIRECT || !rb_direct_local(r) ||
        r->cref != code->cref || !can_run_sf(s, code)) return 0;
    uint32_t start_ip = code->seed_pc >> 2, end_ip = code->word_count >> 2;
    if (!(code->h.flags & RB_CODE_SEALED)) return 0;
    uint16_t hint = code->jit_slot;
    int want_callee = hint == RB_JIT_WANT_CALLEE;
    if ((code->flags & C_WORD_MASK) != C_COMPACT || end_ip <= start_ip ||
        (!want_callee && end_ip - start_ip <= RB_JIT_SF_MIN_WORK) ||
        end_ip - start_ip > RB_JIT_SF_INSNS) {
        code->jit_slot = want_callee ? RB_JIT_REJECTED_CALLEE : RB_JIT_REJECTED_BODY;
        return 0;
    }
    rb_jit_site *site = NULL;
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (RB_LIKELY(cache && hint && hint <= RB_JIT_CAPACITY)) {
        rb_jit_site *cand = &cache->profile.sites[hint - 1];
        if (RB_LIKELY(cand->code == code && cand->pc == RB_JIT_BODY)) {
            site = cand;
            if (site->hits != UINT32_MAX) ++site->hits;
        }
    }
    if (RB_UNLIKELY(!site)) {
        site = probe(s, code, RB_JIT_BODY, 1);
        if (!site) return 0;
        cache = (rb_jit_cache *)s->jit;
        code->jit_slot = (uint16_t)(1 + (site - cache->profile.sites));
        if (site->hits < RB_JIT_HOT) site->hits = RB_JIT_HOT;
    }
    rb_jit_loop *loop = &cache->loops[site - cache->profile.sites];
    if (!want_callee && (loop->retry == UINT32_MAX || site->hits < loop->retry)) return 0;
    if (RB_UNLIKELY(!loop->entry || loop->misses == REBUILD)) {
        unsigned max_ver = loop->t2_state == T2_PENDING ? (RB_JIT_VERSIONS + 1u) : RB_JIT_VERSIONS;
        if (loop->versions >= max_ver) return 0;
        /* A retry caused by a single unresolved send cannot advance past
         * it until its opcode changes. Recheck only at the usual deadline. */
        if (!want_callee && !loop->entry && loop->retry_send &&
            (code->words[start_ip + loop->retry_send - 1] & 255u) == OP_SEND) {
            loop->retry = sf_retry_analysis(site);
            ++cache->sf_waits;
#ifdef RB_JIT_DIAG
            if (cache->diag) ++cache->diag->sites[site - cache->profile.sites].waits;
#endif
            return 0;
        }
        /* The initial warmup of a new lookup epoch is a fresh analysis. */
        if (!want_callee && loop->t2_state != T2_PENDING && loop->retry > RB_JIT_HOT) ++cache->body_retries;
        jit_compile_safepoint(s, r, site, loop, want_callee ? 2 : 0);
        loop->misses = 0;
        if (!loop->entry) {
            if (loop->retry == UINT32_MAX)
                code->jit_slot = want_callee ? RB_JIT_REJECTED_CALLEE : RB_JIT_REJECTED_BODY;
            else if (want_callee)
                loop->misses = 1;
            return 0;
        }
    }
    if (loop->kind == RB_JIT_K_SF_CALLEE || r->nslot < code->register_count) return 0;
    return execute_safepoint(s, r, site, loop, start_ip);
}
#endif
#endif
