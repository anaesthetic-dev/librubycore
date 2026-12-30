/* Keep profiling out of the public embedding ABI and normal tool output. */
#include <stdio.h>
#include <inttypes.h>
#include "../src/rb_internal.h"
#include "../src/rb_location.h"

static int jit_profile_start(rb_state *s) {
    const char *setting = getenv("RB_JIT_PROFILE");
#if RB_JIT_X64
    const char *mode = getenv("RB_JIT");
    unsigned backend = RB_JIT_OFF;
    if (mode && (!strcmp(mode, "direct") || !strcmp(mode, "on"))) backend = RB_JIT_DIRECT;
#if RB_JIT_TEMPLATES
    if (mode && !strcmp(mode, "copy")) backend = RB_JIT_COPY;
#endif
    if (backend) {
        const char *limit = getenv("RB_JIT_CODE_LIMIT");
        size_t bytes = RB_JIT_LIMIT;
        if (limit) {
            char *end;
            unsigned long n = strtoul(limit, &end, 10);
            bytes = *limit >= '0' && *limit <= '9' && !*end ? n : 0;
        }
        if (bytes && rb_set_jit_limit(s, bytes) == RB_OK) s->jit_mode = (uint8_t)backend;
    }
#endif
    s->jit_enabled = setting && !strcmp(setting, "1");
    return s->jit_enabled;
}

static void jit_profile_report(const rb_state *s) {
    const rb_jit_profile *profile = s->jit;
    unsigned used = 0, hot = 0;
    if (profile) for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        const rb_jit_site *site = &profile->sites[i];
        const char *path;
        size_t length;
        if (!site->code) continue;
        ++used;
        if (site->hits < RB_JIT_HOT) continue;
        ++hot;
        int method = site->pc == RB_JIT_ENTRY;
        int body = site->pc == RB_JIT_BODY;
        int iterator = site->pc == RB_JIT_ITER || site->pc == RB_JIT_YIELDED;
        uint32_t pc = method || body || iterator ? 0 : site->pc & ~3u;
        uint32_t location = pc;
        /* Argument setup and hoisted loads can precede the first source line. */
        if ((method || body || iterator) && site->code->linemap_offset) {
            rb_site first;
            memcpy(&first, site->code->metadata + (site->code->linemap_offset - 1), sizeof(first));
            location = first.selector;
        }
        int64_t line = rb_code_location(site->code, location, &path, &length);
        fprintf(stderr, "jit_site kind=%s pc=%" PRIu32 " hits=%" PRIu32 " source=%.*s:%" PRId64 "\n",
                method ? "method" : body ? "body" : iterator ? "iterator" :
                site->pc & RB_JIT_CALL ? "call" : "loop",
                pc, site->hits, (int)length, path, line);
    }
#if RB_JIT_X64
    if (profile && s->jit_mode) {
        const rb_jit_cache *cache = (const rb_jit_cache *)profile;
        fprintf(stderr, "jit_native backend=%s attempts=%" PRIu64 " compiled=%" PRIu64
                " retired=%" PRIu64 " denied=%" PRIu64 " compile_ns=%" PRIu64
                " entries=%" PRIu64 " iterations=%" PRIu64 " steps=%" PRIu64
                " guards=%" PRIu64 " overflows=%" PRIu64 " polls=%" PRIu64
                " side_exits=%" PRIu64 " recompiled=%" PRIu64 " evicted=%" PRIu64
                " backoffs=%" PRIu64 " ranked=%" PRIu64 " mismatches=%" PRIu64 " skipped=%" PRIu64
                " guard_tests=%" PRIu64 " combined=%" PRIu64 " forwarded=%" PRIu64
                " call_compiled=%" PRIu64 " call_hits=%" PRIu64 " call_frames=%" PRIu64
                " call_steps=%" PRIu64 " call_exits=%" PRIu64 " inlined=%" PRIu64
                " scheduled=%" PRIu64 " wrapped=%" PRIu64
                " iter_batches=%" PRIu64 " iter_steps=%" PRIu64 " iter_exits=%" PRIu64
                " body_compiled=%" PRIu64 " body_hits=%" PRIu64 " body_steps=%" PRIu64
                " safepoint_calls=%" PRIu64
                " body_retries=%" PRIu64 " body_finishes=%" PRIu64
                " body_side_exits=%" PRIu64 " body_polls=%" PRIu64
                " sf_pauses=%" PRIu64 " sf_resumes=%" PRIu64 " sf_waits=%" PRIu64
                " code_bytes=%u committed=%u peak=%u limit=%u metadata=%zu scratch=%zu templates=%zu\n",
                s->jit_mode == RB_JIT_COPY ? "copy" : "direct", cache->attempts, cache->compiled,
                cache->retired, cache->denied, cache->compile_ns, cache->entries, cache->iterations,
                cache->steps, cache->guards, cache->overflows, cache->yields, cache->side_exits,
                cache->recompiled, cache->evicted, cache->backoffs, cache->ranked, cache->mismatches,
                cache->skipped, cache->guard_tests, cache->combined, cache->forwarded,
                cache->call_compiled, cache->call_hits, cache->call_frames, cache->call_steps,
                cache->call_exits, cache->inlined, cache->scheduled, cache->wrapped,
                cache->iter_batches, cache->iter_steps, cache->iter_exits,
                cache->body_compiled, cache->body_hits, cache->body_steps, cache->safepoint_calls,
                cache->body_retries, cache->body_finishes, cache->body_side_exits, cache->body_polls,
                cache->sf_pauses, cache->sf_resumes, cache->sf_waits,
                cache->used,
                cache->committed, cache->peak, s->jit_limit,
                sizeof(*cache) - sizeof(*profile) + cache->meta_bytes,
                rb_jit_scratch_bytes(), rb_jit_template_bytes());
#ifdef RB_JIT_DIAG
        const rb_jit_diag *diag = rb_jit_diagnostics(s);
        if (diag) {
            fprintf(stderr, "jit_diag_summary edge_hits=%" PRIu64 " edge_misses=%" PRIu64
                    " edge_inlined=%" PRIu64 " call_entries=%" PRIu64 " call_regs_copied=%" PRIu64
                    " invalidations=%" PRIu64 "\n",
                    diag->edge_hits, diag->edge_misses, diag->edge_inlined,
                    diag->call_entries, diag->call_regs_copied, diag->invalidations);
            for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
                const rb_jit_site *site = &profile->sites[i];
                const rb_jit_loop *lp = &cache->loops[i];
                const rb_jit_diag_site *ds = &diag->sites[i];
                if (!site->code || site->pc == RB_JIT_ENTRY) continue;
                if (!ds->entries && !ds->reject_reason && !lp->entry && site->hits < RB_JIT_HOT) continue;
                const char *path = "<unknown>";
                size_t length = 9;
                uint32_t loc = ds->start_pc;
                if ((site->pc == RB_JIT_BODY || site->pc == RB_JIT_ITER || site->pc == RB_JIT_YIELDED) &&
                    site->code->linemap_offset) {
                    rb_site first;
                    memcpy(&first, site->code->metadata + (site->code->linemap_offset - 1), sizeof(first));
                    loc = first.selector;
                }
                int64_t line = rb_code_location(site->code, loc, &path, &length);
                const char *epath = "";
                size_t elen = 0;
                int64_t eline = ds->last_exit_op ? rb_code_location(site->code, ds->last_exit_pc, &epath, &elen) : 0;
                int64_t rline = ds->reject_op ? rb_code_location(site->code, ds->reject_pc, &epath, &elen) : 0;
                const char *skind = site->pc == RB_JIT_BODY ? "body" :
                    (site->pc == RB_JIT_ITER || site->pc == RB_JIT_YIELDED) ? "iterator" :
                    (site->pc & RB_JIT_CALL) ? "call" : "loop";
                fprintf(stderr, "jit_diag kind=%s lk=%u source=%.*s:%" PRId64 " start_pc=%u hits=%u"
                        " code=%u ver=%u entries=%" PRIu64 " trips=%" PRIu64 " zero_trip=%" PRIu64
                        " steps=%" PRIu64 " fin=%" PRIu64 " side=%" PRIu64 " guard=%" PRIu64
                        " poll=%" PRIu64 " unwind=%" PRIu64 " helpers=%" PRIu64
                        " nested=%" PRIu64 " pauses=%" PRIu64 " resumes=%" PRIu64 " waits=%" PRIu64
                        " exit_pc=%u exit_line=%" PRId64 " exit_op=%s"
                        " reject=%s reject_pc=%u reject_line=%" PRId64 " reject_op=%s\n",
                        skind, (unsigned)lp->kind, (int)length, path, line, ds->start_pc, site->hits,
                        (unsigned)lp->size, (unsigned)lp->versions, ds->entries, ds->trips,
                        ds->zero_trip_exits, ds->steps, ds->finishes, ds->side_exits,
                        ds->guard_exits, ds->poll_exits, ds->unwind_exits, ds->helpers,
                        ds->nested_hits + ds->nested_inlined, ds->pauses, ds->resumes, ds->waits,
                        ds->last_exit_pc, eline,
                        ds->last_exit_op ? rb_jit_opcode_name(ds->last_exit_op - 1u) : "NONE",
                        rb_jit_reject_name(ds->reject_reason), ds->reject_pc, rline,
                        ds->reject_op ? rb_jit_opcode_name(ds->reject_op - 1u) : "NONE");
            }
        }
#endif
    }
#endif
    fprintf(stderr, "jit_profile enabled=%u bytes=%zu capacity=%u used=%u hot=%u threshold=%u"
            " dropped=%" PRIu64 " native_available=%u heap_peak=%zu\n",
            (unsigned)s->jit_enabled, profile ? sizeof(*profile) : 0, RB_JIT_CAPACITY,
            used, hot, RB_JIT_HOT, profile ? profile->dropped : UINT64_C(0),
            (unsigned)(RB_JIT_X64 && s->fast_alloc && !rb_gc_observed), s->peak_bytes);
}
