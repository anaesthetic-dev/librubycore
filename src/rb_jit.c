#include "rb_internal.h"

#if RB_ENABLE_JIT
_Static_assert(sizeof(rb_jit_profile) <= 8192, "JIT profile budget");
_Static_assert(!(RB_JIT_CAPACITY & (RB_JIT_CAPACITY - 1)), "power of two");

static RB_NOINLINE rb_jit_profile *profile_new(rb_state *s) {
    rb_value pending = s->pending_error;
    uint64_t debt = s->gc.debt;
    rb_jit_profile *profile = rb_mem(s, NULL, 0, sizeof(*profile));
    if (!profile) {
        /* Optional metadata must never inject an exception into the VM. */
        rb_root_store(s, &s->pending_error, pending);
        s->jit_enabled = 0;
        return NULL;
    }
    s->gc.debt = debt; /* Fixed storage, not garbage the next cycle can reclaim. */
    memset(profile, 0, sizeof(*profile));
    s->jit = profile;
    return profile;
}

void rb_jit_release(rb_state *s) {
    rb_jit_profile *profile = s->jit;
    s->jit_enabled = 0;
    s->jit = NULL;
    if (profile) rb_mem(s, profile, sizeof(*profile), 0);
}

void rb_jit_prune(rb_jit_profile *profile, uint8_t epoch) {
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_site *site = &profile->sites[i];
        if (site->code && site->code->h.epoch != epoch) site->code = NULL;
    }
}

RB_NOINLINE void rb_jit_record(rb_state *s, const rb_code *code, uint32_t pc) {
    rb_jit_profile *profile = s->jit;
    rb_jit_site *empty = NULL;
    unsigned start = (unsigned)((uintptr_t)code >> 4) + (pc >> 2) * 37u;
    if (RB_UNLIKELY(!profile)) {
        profile = profile_new(s);
        if (!profile) return;
    }
    /* Sweep can leave holes. Probe past them before inserting a new key. */
    for (unsigned i = 0; i < RB_JIT_PROBES; ++i) {
        rb_jit_site *site = &profile->sites[(start + i) & (RB_JIT_CAPACITY - 1)];
        if (site->code == code && site->pc == pc) {
            if (site->hits != UINT32_MAX) ++site->hits;
            return;
        }
        if (!site->code && !empty) empty = site;
    }
    if (empty) *empty = (rb_jit_site){code, pc, 1};
    else if (profile->dropped != UINT64_MAX) ++profile->dropped;
}
#endif
