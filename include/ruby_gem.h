#ifndef RUBY_GEM_H
#define RUBY_GEM_H
#include "ruby_core.h"

/* Use only where an immediate return owns no cleanup. In particular, propagate
 * nonlocal Ruby control flow without converting it into an exception. */
#define RB_TRY(expr) do {                         \
    rb_status rb_gem_status_ = (expr);             \
    if (rb_gem_status_ != RB_OK) return rb_gem_status_; \
} while (0)

static inline rb_status rb_gem_raise(rb_handle_scope *sc, const char *name, const char *message) {
    rb_handle klass;
    RB_TRY(rb_get_constant(sc, NULL, name, &klass));
    return rb_raise(sc, klass, message);
}

static inline rb_status rb_gem_arity_error(rb_handle_scope *sc) {
    return rb_gem_raise(sc, "ArgumentError", "wrong number of arguments");
}

/* Coerce before reading the receiver length: to_int may mutate it. */
typedef struct rb_gem_range {
    int64_t begin, end;
    int endless, exclusive;
} rb_gem_range;

static inline rb_status rb_gem_range_read(rb_handle_scope *sc, rb_handle range, rb_gem_range *r) {
    rb_handle first, last;
    rb_type_tag type;
    RB_TRY(rb_range_parts(sc, range, &first, &last, &r->exclusive));
    RB_TRY(rb_value_type(sc, first, &type));
    r->begin = r->end = 0;
    if (type != RB_TYPE_NIL) RB_TRY(rb_to_integer(sc, first, &r->begin));
    RB_TRY(rb_value_type(sc, last, &type));
    r->endless = type == RB_TYPE_NIL;
    if (!r->endless) return rb_to_integer(sc, last, &r->end);
    return RB_OK;
}

/* Core collection lengths fit uint32_t. An out-of-bounds start yields nil. */
static inline int rb_gem_slice(rb_gem_range r, size_t size, size_t *start, size_t *count) {
    int64_t len = (int64_t)size;
    if (r.begin < 0) r.begin += len;
    if (r.begin < 0 || r.begin > len) return 0;
    if (r.end < 0) r.end += len;
    if (r.endless || r.end >= len) r.end = len;
    else if (!r.exclusive) ++r.end;
    *start = (size_t)r.begin;
    *count = r.end > r.begin ? (size_t)(r.end - r.begin) : 0;
    return 1;
}
#endif
