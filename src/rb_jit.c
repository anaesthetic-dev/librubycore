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
    rb_jit_loop *loop = &((rb_jit_cache *)s->jit)->loops[i];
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
/* Enter at a taken JUMP or a warm LOOP_ENTER. The VM counts that instruction.
 * Return packed steps and the next directory index, or zero to interpret. */
RB_NOINLINE uint64_t rb_jit_run(rb_state *s, const rb_frame *r, uint32_t header, int backedge) {
    const rb_code *code = r->code;
    rb_jit_site *site = probe(s, code, header, backedge);
    if (!site || site->hits < RB_JIT_HOT || !s->fast_alloc || rb_gc_observed ||
        s->gc.phase != RB_GC_IDLE || s->gc.debt >= s->gc.threshold ||
        (s->flags & (RB_STRESS | RB_BOOT)) || !rb_direct_local(r) ||
        r->cref != code->cref || code->quick_epoch != s->lookup_epoch ||
        s->active_quick_epoch != s->lookup_epoch || s->lookup_epoch == UINT64_MAX ||
        s->next_identity > UINT64_MAX - 512) return 0;

    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    rb_jit_loop *loop = &cache->loops[site - cache->profile.sites];
    if (backedge && site->hits < loop->retry) return 0;
    if (RB_UNLIKELY(!loop->page)) {
        if (!backedge || loop->retry == UINT32_MAX) return 0;
        rb_jit_compile(s, r, site, loop);
        if (!loop->page) return 0;
    }
    if (r->handler != loop->handler || r->nslot < code->register_count) return 0;

    /* SysV AMD64: no C calls, no stack frame and no references into the VM
     * except this invocation's indexed window. No address survives the call. */
    typedef uint64_t (*native_loop)(rb_value *);
    native_loop run;
    _Static_assert(sizeof(run) == sizeof(loop->page), "native entry address size");
    memcpy(&run, &loop->page, sizeof(run));
    uint64_t result = run(s->current->values + r->base);
    unsigned trips = (unsigned)(result >> 48);
    unsigned steps = (unsigned)(result >> 32) & 0xffffu;
    unsigned reason = (unsigned)(result >> 16) & 0xffffu;
    unsigned relative = (unsigned)result & 0xffffu;
    ++cache->entries;
    cache->iterations += trips;
    cache->steps += steps;
    if (reason == RB_JIT_GUARD) ++cache->guards;
    if (reason == RB_JIT_OVERFLOW) ++cache->overflows;
    if (reason == RB_JIT_POLL) ++cache->yields;
    site->hits = UINT32_MAX - site->hits < trips ? UINT32_MAX : site->hits + trips;
    /* A changed operand often stays non-integer for the rest of this loop.
     * Throttle failed backedges but always try a new invocation immediately. */
    if (reason == RB_JIT_GUARD || reason == RB_JIT_OVERFLOW)
        loop->retry = site->hits > UINT32_MAX - RB_JIT_HOT ? UINT32_MAX : site->hits + RB_JIT_HOT;
    else loop->retry = 0;
    return (uint64_t)steps << 32 | ((header >> 2) + relative);
}
#endif
#endif
