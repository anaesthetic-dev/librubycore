#include "rb_internal.h"

#if RB_ENABLE_JIT
_Static_assert(sizeof(rb_jit_profile) <= 8192, "JIT profile budget");
_Static_assert(sizeof(rb_jit_cache) <= 16384, "JIT metadata budget");
_Static_assert(!(RB_JIT_CAPACITY & (RB_JIT_CAPACITY - 1)), "power of two");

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

/* Compiled loops are leaf functions with no callouts. Invalidation, sweep,
 * suspension and allocator callbacks can only occur after they return. */
static void retire(rb_state *s, unsigned i) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (s->jit_trace == &s->jit->sites[i]) s->jit_trace = NULL;
    if (cache->recorded == &s->jit->sites[i]) cache->recorded = NULL;
    rb_jit_loop *loop = &cache->loops[i];
#if RB_JIT_X64
    if (loop->page) rb_jit_unmap(s, loop);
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
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_site *site = &s->jit->sites[i];
        if (site->code && site->code->h.epoch != epoch) {
            if (s->jit_mode) retire(s, i);
            site->code = NULL;
        }
    }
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

enum { MISS_LIMIT = 4, MAX_MISSES = 10, REBUILD = MAX_MISSES + 1, MAX_SLICES = 64 };

/* Match the idle VM poll. A native leaf cannot allocate, call out or change
 * the current frame. A pending collection or epoch change requires the VM. */
static inline int can_run(const rb_state *s, const rb_code *code) {
    return !rb_gc_observed && s->gc.phase == RB_GC_IDLE && s->gc.debt < s->gc.threshold &&
        !(s->flags & (RB_STRESS | RB_BOOT)) && code->quick_epoch == s->lookup_epoch &&
        s->active_quick_epoch == s->lookup_epoch && s->lookup_epoch != UINT64_MAX &&
        s->next_identity <= UINT64_MAX - 512;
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
        rb_jit_compile(s, r, site, loop);
        if (!loop->page) return 0;
        loop->misses = 0;
    }
    if (r->handler != loop->handler || r->nslot < code->register_count) return 0;

    /* SysV AMD64: no C calls, no stack frame and no references into the VM
     * except this invocation's indexed window. No address survives the call. */
    typedef uint64_t (*native_loop)(rb_value *);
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
        result = run(values);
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
