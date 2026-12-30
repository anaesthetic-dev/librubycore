#include "rb_internal.h"

#ifndef RB_GENERATED_GEMS
/* Fallback registry for direct cc builds and host prelude compiler. */
const rb_gem_desc rb_builtin_gems[] = {
    {NULL, NULL, NULL, NULL, 0}
};
#endif

#ifndef RB_NO_GEMS
static const rb_gem_desc *active_gems(const rb_state *s) {
    return s->gem_table ? s->gem_table : rb_builtin_gems;
}
#endif

rb_status rb_gems_install(rb_state *s) {
#ifdef RB_NO_GEMS
    (void)s;
    return RB_OK;
#else
    const rb_gem_desc *g;
    for (g = active_gems(s); g->name; ++g) {
        rb_status status;
        if (!(g->flags & RB_GEM_STARTUP)) continue;
        if (g->init) {
            status = rb_install_builtin(s, g->init);
            if (status != RB_OK) return status;
        }
        if (g->image && g->image_size && *g->image_size) {
            status = rb_image_exec(s, g->image, *g->image_size);
            if (status != RB_OK) return status;
        }
    }
    return RB_OK;
#endif
}

const rb_gem_desc *rb_gems_find(const rb_state *s, const char *name, size_t length) {
#ifdef RB_NO_GEMS
    (void)s; (void)name; (void)length;
    return NULL;
#else
    const rb_gem_desc *g;
    for (g = active_gems(s); g->name; ++g) {
        if ((g->flags & RB_GEM_REQUIRE) &&
            strlen(g->name) == length && !memcmp(g->name, name, length))
            return g;
    }
    return NULL;
#endif
}
