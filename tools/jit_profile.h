/* Keep profiling out of the public embedding ABI and normal tool output. */
#include <stdio.h>
#include <inttypes.h>
#include "../src/rb_internal.h"
#include "../src/rb_location.h"

static int jit_profile_start(rb_state *s) {
    const char *setting = getenv("RB_JIT_PROFILE");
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
        uint32_t pc = method ? 0 : site->pc;
        uint32_t location = pc;
        /* Argument setup and hoisted loads can precede the first source line. */
        if (method && site->code->linemap_offset) {
            rb_site first;
            memcpy(&first, site->code->metadata + (site->code->linemap_offset - 1), sizeof(first));
            location = first.selector;
        }
        int64_t line = rb_code_location(site->code, location, &path, &length);
        fprintf(stderr, "jit_site kind=%s pc=%" PRIu32 " hits=%" PRIu32 " source=%.*s:%" PRId64 "\n",
                method ? "method" : "loop", pc, site->hits, (int)length, path, line);
    }
    fprintf(stderr, "jit_profile enabled=%u bytes=%zu capacity=%u used=%u hot=%u threshold=%u"
            " dropped=%" PRIu64 " heap_peak=%zu\n",
            (unsigned)s->jit_enabled, profile ? sizeof(*profile) : 0, RB_JIT_CAPACITY,
            used, hot, RB_JIT_HOT, profile ? profile->dropped : UINT64_C(0), s->peak_bytes);
}
