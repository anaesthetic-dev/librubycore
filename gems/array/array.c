/* Standard Array gem. Uses only the public opaque ruby_core.h C API.
 * Preserves Core hot primitives ([], []=, push, <<, pop, clear, length, size,
 * empty?, ==, each, map, collect, hash, eql?) so quickened & JIT paths stay intact. */
#include <ruby_core.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <ruby_gem.h>

static rb_status check_not_frozen(rb_handle_scope *sc, rb_handle arr) {
    int froz = 0;
    RB_TRY(rb_is_frozen(sc, arr, &froz));
    return froz ? rb_gem_raise(sc, "FrozenError", "can't modify frozen Array") : RB_OK;
}

/* ---- Construction & Fast Leaves ---- */

static rb_status arr_new_impl(rb_handle_scope *sc, uint32_t argc,
                              const rb_handle *args, rb_handle *out) {
    int has_blk = 0;
    if (argc > 2) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    if (argc == 0) return rb_make_array(sc, 0, NULL, out);
    rb_type_tag t0;
    RB_TRY(rb_value_type(sc, args[0], &t0));
    if (argc == 1 && t0 == RB_TYPE_ARRAY) {
        size_t len = 0; rb_handle res;
        RB_TRY(rb_array_length(sc, args[0], &len));
        RB_TRY(rb_make_array_cap(sc, len, &res));
        RB_TRY(rb_array_append_span(sc, res, args[0], 0, len, 1));
        *out = res;
        return RB_OK;
    }
    int64_t count = 0;
    RB_TRY(rb_to_integer(sc, args[0], &count));
    if (count < 0) return rb_gem_raise(sc, "ArgumentError", "negative array size");
    rb_handle res, def = {0};
    RB_TRY(rb_make_array_cap(sc, (size_t)count, &res));
    if (!has_blk) {
        if (argc == 2) def = args[1];
        else RB_TRY(rb_make_nil(sc, &def));
        RB_TRY(rb_array_fill_span(sc, res, 0, (size_t)count, def));
    } else {
        for (int64_t i = 0; i < count; ++i) {
            rb_handle_scope inner; rb_handle idx, v = {0}; rb_status st;
            RB_TRY(rb_scope_open(sc->state, &inner));
            st = rb_make_integer(&inner, i, &idx);
            if (st == RB_OK) st = rb_yield(&inner, 1, &idx, &v);
            if (st == RB_OK) st = rb_array_push(&inner, res, v);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
    }
    *out = res;
    return RB_OK;
}

static rb_status arr_new(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle arr_cls; int is_arr = 0;
    (void)ctx;
    RB_TRY(rb_get_constant(sc, NULL, "Array", &arr_cls));
    RB_TRY(rb_equal_identity(sc, self, arr_cls, &is_arr));
    if (!is_arr) return rb_gem_raise(sc, "TypeError", "subclassing Array is not supported");
    return arr_new_impl(sc, argc, args, out);
}

static rb_status arr_fill(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    int has_blk = 0;
    size_t len = 0, start = 0, count = 0;
    rb_handle val = {0};
    uint32_t arg_off = 0;
    (void)ctx;
    RB_TRY(rb_block_given(sc, &has_blk));
    RB_TRY(check_not_frozen(sc, self));
    RB_TRY(rb_array_length(sc, self, &len));
    if (!has_blk) {
        if (argc < 1 || argc > 3) return rb_gem_arity_error(sc);
        val = args[0];
        arg_off = 1;
    } else {
        if (argc > 2) return rb_gem_arity_error(sc);
    }
    uint32_t rem = argc - arg_off;
    if (rem == 0) {
        start = 0; count = len;
    } else {
        rb_type_tag rt;
        RB_TRY(rb_value_type(sc, args[arg_off], &rt));
        if (rem == 1 && rt == RB_TYPE_RANGE) {
            rb_gem_range r;
            RB_TRY(rb_gem_range_read(sc, args[arg_off], &r));
            RB_TRY(rb_array_length(sc, self, &len));
            if (r.begin < 0) r.begin += (int64_t)len;
            if (r.begin < 0) return rb_gem_raise(sc, "RangeError", "range out of bounds");
            start = (size_t)r.begin;
            if (r.endless) count = start < len ? len - start : 0;
            else {
                if (r.end < 0) r.end += (int64_t)len;
                if (r.end >= r.begin) count = (size_t)(r.end - r.begin) + (r.exclusive ? 0u : 1u);
            }
        } else {
            int64_t offset = 0, n = 0;
            rb_type_tag length_type = RB_TYPE_NIL;
            if (rt != RB_TYPE_NIL) RB_TRY(rb_to_integer(sc, args[arg_off], &offset));
            if (rem == 2) {
                RB_TRY(rb_value_type(sc, args[arg_off + 1], &length_type));
                if (length_type != RB_TYPE_NIL) RB_TRY(rb_to_integer(sc, args[arg_off + 1], &n));
            }
            RB_TRY(rb_array_length(sc, self, &len));
            if (offset < 0) offset += (int64_t)len;
            start = offset < 0 ? 0 : (size_t)offset;
            if (length_type == RB_TYPE_NIL) count = start < len ? len - start : 0;
            else count = n < 0 ? 0 : (size_t)n;
        }
    }
    if (count > 0) {
        if (count > UINT32_MAX || start > UINT32_MAX - count) return RB_LIMIT;
        if (!has_blk) {
            RB_TRY(rb_array_fill_span(sc, self, start, count, val));
        } else {
            size_t end = start + count;
            if (end > len) RB_TRY(rb_array_resize(sc, self, end));
            for (size_t i = start; i < end; ++i) {
                rb_handle_scope inner; rb_handle idx, v = {0}; rb_status st;
                RB_TRY(rb_scope_open(sc->state, &inner));
                st = rb_make_integer(&inner, (int64_t)i, &idx);
                if (st == RB_OK) st = rb_yield(&inner, 1, &idx, &v);
                if (st == RB_OK) st = rb_array_length(&inner, self, &len);
                if (st == RB_OK && i < len) st = rb_array_set(&inner, self, i, v);
                rb_scope_close(&inner);
                if (st != RB_OK) return st;
                if (i >= len) break;
            }
        }
    }
    *out = self;
    return RB_OK;
}

/* Track ancestors only. A shared subarray may occur in multiple siblings. */
typedef struct array_path {
    const struct array_path *parent;
    rb_handle array;
} array_path;

static rb_status check_path(rb_handle_scope *sc, const array_path *path, rb_handle array,
                            const char *message) {
    unsigned depth = 0;
    for (; path; path = path->parent) {
        int same = 0;
        RB_TRY(rb_equal_identity(sc, path->array, array, &same));
        if (same) return rb_gem_raise(sc, "ArgumentError", message);
        if (++depth >= 256) return RB_LIMIT;
    }
    return RB_OK;
}

static rb_status arr_join_impl(rb_handle_scope *sc, rb_handle self, const char *sep, size_t slen,
                               rb_handle *out, const array_path *parent) {
    array_path path = {parent, self};
    RB_TRY(check_path(sc, parent, self, "recursive array join"));
    size_t len = 0;
    rb_handle acc;
    RB_TRY(rb_array_length(sc, self, &len));
    RB_TRY(rb_make_string(sc, "", 0, &acc));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle elem, s = {0}; rb_status st;
        const char *ep = NULL; size_t elen = 0;
        if (i > 0 && slen > 0) RB_TRY(rb_string_append(sc, acc, sep, slen));
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &elem);
        if (st == RB_OK) {
            rb_type_tag et;
            st = rb_value_type(&inner, elem, &et);
            if (st == RB_OK && et == RB_TYPE_STRING) s = elem;
            else if (st == RB_OK && et == RB_TYPE_ARRAY) st = arr_join_impl(&inner, elem, sep, slen, &s, &path);
            else if (st == RB_OK) st = rb_call(&inner, elem, "to_s", 0, NULL, &s);
        }
        if (st == RB_OK) st = rb_string_view(&inner, s, &ep, &elen);
        if (st == RB_OK && elen) st = rb_string_append(&inner, acc, ep, elen);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    *out = acc;
    return RB_OK;
}

static rb_status arr_join(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    const char *sep = ""; size_t slen = 0;
    (void)ctx;
    if (argc > 1) return rb_gem_arity_error(sc);
    if (argc == 1) {
        rb_type_tag t;
        RB_TRY(rb_value_type(sc, args[0], &t));
        if (t != RB_TYPE_NIL) {
            rb_handle sh;
            RB_TRY(rb_to_string(sc, args[0], &sh));
            RB_TRY(rb_string_view(sc, sh, &sep, &slen));
            /* Copy small separator or re-view? Use stack/malloc copy so GC can't move it. */
            char *sbuf = slen ? malloc(slen) : NULL;
            if (slen && !sbuf) return RB_OOM;
            if (slen) memcpy(sbuf, sep, slen);
            rb_status st = arr_join_impl(sc, self, sbuf ? sbuf : "", slen, out, NULL);
            free(sbuf);
            return st;
        }
    }
    return arr_join_impl(sc, self, "", 0, out, NULL);
}

static rb_status arr_mul(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_type_tag tag;
    (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_value_type(sc, args[0], &tag));
    if (tag == RB_TYPE_STRING) return arr_join(sc, self, 1, args, out, NULL);
    int64_t times = 0;
    RB_TRY(rb_to_integer(sc, args[0], &times));
    if (times < 0) return rb_gem_raise(sc, "ArgumentError", "negative argument");
    size_t len = 0;
    RB_TRY(rb_array_length(sc, self, &len));
    if (times == 0 || len == 0) return rb_make_array(sc, 0, NULL, out);
    if ((uint64_t)times > (uint64_t)UINT32_MAX / len) return RB_LIMIT;
    size_t total = (size_t)times * len;
    rb_handle res;
    RB_TRY(rb_make_array_cap(sc, total, &res));
    RB_TRY(rb_array_append_span(sc, res, self, 0, len, (size_t)times));
    *out = res;
    return RB_OK;
}

static rb_status arr_slice_common(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                  const rb_handle *args, rb_handle *out, int bang) {
    size_t len = 0, s0 = 0, slen = 0;
    rb_type_tag t0;
    int single = 0;
    if (argc < 1 || argc > 2) return rb_gem_arity_error(sc);
    if (bang) RB_TRY(check_not_frozen(sc, self));
    RB_TRY(rb_array_length(sc, self, &len));
    RB_TRY(rb_value_type(sc, args[0], &t0));
    if (argc == 1 && t0 == RB_TYPE_RANGE) {
        rb_gem_range range;
        RB_TRY(rb_gem_range_read(sc, args[0], &range));
        RB_TRY(rb_array_length(sc, self, &len));
        if (!rb_gem_slice(range, len, &s0, &slen)) return rb_make_nil(sc, out);
    } else {
        int64_t start = 0, cnt = 1;
        RB_TRY(rb_to_integer(sc, args[0], &start));
        if (argc == 2) RB_TRY(rb_to_integer(sc, args[1], &cnt));
        RB_TRY(rb_array_length(sc, self, &len));
        if (start < 0) start += (int64_t)len;
        if (argc == 1) {
            if (start < 0 || (uint64_t)start >= len) return rb_make_nil(sc, out);
            single = 1; s0 = (size_t)start; slen = 1;
        } else {
            if (cnt < 0 || start < 0 || (uint64_t)start > len) return rb_make_nil(sc, out);
            s0 = (size_t)start;
            slen = (uint64_t)cnt > len - s0 ? len - s0 : (size_t)cnt;
        }
    }
    if (single) {
        RB_TRY(rb_array_get(sc, self, s0, out));
    } else {
        rb_handle res;
        RB_TRY(rb_make_array_cap(sc, slen, &res));
        RB_TRY(rb_array_append_span(sc, res, self, s0, slen, 1));
        *out = res;
    }
    if (bang && slen > 0) {
        for (size_t i = s0 + slen; i < len; ++i) {
            rb_handle_scope inner; rb_handle v; rb_status st;
            RB_TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, self, i, &v);
            if (st == RB_OK) st = rb_array_set(&inner, self, i - slen, v);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
        RB_TRY(rb_array_resize(sc, self, len - slen));
    }
    return RB_OK;
}

static rb_status arr_slice(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    return arr_slice_common(sc, self, argc, args, out, (int)(uintptr_t)ctx);
}

static rb_status arr_first_last(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *ctx) {
    size_t len = 0;
    int is_last = (int)(uintptr_t)ctx;
    if (argc > 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_array_length(sc, self, &len));
    if (argc == 0) {
        if (len == 0) return rb_make_nil(sc, out);
        return rb_array_get(sc, self, is_last ? len - 1 : 0, out);
    }
    int64_t n = 0;
    RB_TRY(rb_to_integer(sc, args[0], &n));
    if (n < 0) return rb_gem_raise(sc, "ArgumentError", "negative array size");
    RB_TRY(rb_array_length(sc, self, &len));
    size_t take = (uint64_t)n > len ? len : (size_t)n;
    size_t start = is_last ? len - take : 0;
    rb_handle res;
    RB_TRY(rb_make_array_cap(sc, take, &res));
    RB_TRY(rb_array_append_span(sc, res, self, start, take, 1));
    *out = res;
    return RB_OK;
}

static rb_status arr_unshift(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    size_t len = 0;
    (void)ctx;
    RB_TRY(check_not_frozen(sc, self));
    if (argc == 0) { *out = self; return RB_OK; }
    RB_TRY(rb_array_length(sc, self, &len));
    RB_TRY(rb_array_resize(sc, self, len + argc));
    for (size_t i = len; i-- > 0; ) {
        rb_handle_scope inner; rb_handle v; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) st = rb_array_set(&inner, self, i + argc, v);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    for (uint32_t i = 0; i < argc; ++i) RB_TRY(rb_array_set(sc, self, i, args[i]));
    *out = self;
    return RB_OK;
}

static rb_status arr_shift(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    (void)ctx;
    if (argc > 1) return rb_gem_arity_error(sc);
    RB_TRY(check_not_frozen(sc, self));
    if (argc == 0) {
        rb_handle zero;
        RB_TRY(rb_make_integer(sc, 0, &zero));
        return arr_slice_common(sc, self, 1, &zero, out, 1);
    }
    int64_t n = 0;
    RB_TRY(rb_to_integer(sc, args[0], &n));
    if (n < 0) return rb_gem_raise(sc, "ArgumentError", "negative array size");
    rb_handle sargs[2];
    RB_TRY(rb_make_integer(sc, 0, &sargs[0]));
    sargs[1] = args[0];
    return arr_slice_common(sc, self, 2, sargs, out, 1);
}

static rb_status arr_concat_plus(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                 const rb_handle *args, rb_handle *out, void *ctx) {
    int plus = (int)(uintptr_t)ctx;
    if (plus && argc != 1) return rb_gem_arity_error(sc);
    if (!plus) RB_TRY(check_not_frozen(sc, self));
    rb_handle dst = self;
    if (plus) {
        size_t l0 = 0, l1 = 0;
        RB_TRY(rb_array_length(sc, self, &l0));
        RB_TRY(rb_array_length(sc, args[0], &l1));
        if (l1 > UINT32_MAX - l0) return RB_LIMIT;
        RB_TRY(rb_make_array_cap(sc, l0 + l1, &dst));
        RB_TRY(rb_array_append_span(sc, dst, self, 0, l0, 1));
        RB_TRY(rb_array_append_span(sc, dst, args[0], 0, l1, 1));
    } else {
        for (uint32_t a = 0; a < argc; ++a) {
            size_t alen = 0;
            RB_TRY(rb_array_length(sc, args[a], &alen));
            RB_TRY(rb_array_append_span(sc, dst, args[a], 0, alen, 1));
        }
    }
    *out = dst;
    return RB_OK;
}

static rb_status arr_reverse(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    int bang = (int)(uintptr_t)ctx;
    size_t len = 0;
    (void)args;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_array_length(sc, self, &len));
    if (bang) {
        RB_TRY(check_not_frozen(sc, self));
        for (size_t i = 0; i < len / 2; ++i) {
            rb_handle_scope inner; rb_handle a, b = {0}; rb_status st;
            RB_TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, self, i, &a);
            if (st == RB_OK) st = rb_array_get(&inner, self, len - 1 - i, &b);
            if (st == RB_OK) st = rb_array_set(&inner, self, i, b);
            if (st == RB_OK) st = rb_array_set(&inner, self, len - 1 - i, a);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
        *out = self;
        return RB_OK;
    }
    rb_handle res;
    RB_TRY(rb_make_array_cap(sc, len, &res));
    for (size_t i = len; i-- > 0; ) {
        rb_handle_scope inner; rb_handle v; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) st = rb_array_push(&inner, res, v);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    *out = res;
    return RB_OK;
}

static rb_status arr_dup(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    return arr_new_impl(sc, 1, &self, out);
}

static rb_status arr_compact(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    int bang = (int)(uintptr_t)ctx;
    size_t len = 0;
    (void)args;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_array_length(sc, self, &len));
    if (bang) {
        RB_TRY(check_not_frozen(sc, self));
        size_t w = 0;
        for (size_t i = 0; i < len; ++i) {
            rb_handle_scope inner; rb_handle v; rb_type_tag tag = RB_TYPE_NIL; rb_status st;
            RB_TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, self, i, &v);
            if (st == RB_OK) st = rb_value_type(&inner, v, &tag);
            if (st == RB_OK && tag != RB_TYPE_NIL) {
                if (w != i) st = rb_array_set(&inner, self, w, v);
                ++w;
            }
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
        if (w == len) return rb_make_nil(sc, out);
        RB_TRY(rb_array_resize(sc, self, w));
        *out = self;
        return RB_OK;
    }
    rb_handle res;
    RB_TRY(rb_make_array_cap(sc, len, &res));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v; rb_type_tag tag = RB_TYPE_NIL; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) st = rb_value_type(&inner, v, &tag);
        if (st == RB_OK && tag != RB_TYPE_NIL) st = rb_array_push(&inner, res, v);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    *out = res;
    return RB_OK;
}

static rb_status arr_delete_at(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    return arr_slice_common(sc, self, 1, args, out, 1);
}

static rb_status eq_ruby(rb_handle_scope *sc, rb_handle a, rb_handle b, int *eq_out) {
    int id = 0;
    RB_TRY(rb_equal_identity(sc, a, b, &id));
    if (id) { *eq_out = 1; return RB_OK; }
    rb_handle r;
    RB_TRY(rb_call(sc, a, "==", 1, &b, &r));
    return rb_is_truthy(sc, r, eq_out);
}

static rb_status arr_include(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    size_t len = 0;
    (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_array_length(sc, self, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v; int eq = 0; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) st = eq_ruby(&inner, v, args[0], &eq);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        if (eq) return rb_make_bool(sc, 1, out);
    }
    return rb_make_bool(sc, 0, out);
}

static rb_status arr_index(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    int rev = (int)(uintptr_t)ctx;
    int has_blk = 0;
    size_t len = 0;
    RB_TRY(rb_block_given(sc, &has_blk));
    if (argc > 1) return rb_gem_arity_error(sc);
    if (argc == 0 && !has_blk) {
        rb_handle sym;
        const char *m = rev ? "rindex" : "index";
        RB_TRY(rb_make_symbol(sc, m, strlen(m), &sym));
        return rb_call(sc, self, "to_enum", 1, &sym, out);
    }
    RB_TRY(rb_array_length(sc, self, &len));
    for (size_t k = 0; k < len; ++k) {
        size_t i = rev ? (len - 1 - k) : k;
        rb_handle_scope inner; rb_handle v, r = {0}; int hit = 0; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) {
            if (argc == 1) st = eq_ruby(&inner, v, args[0], &hit);
            else {
                st = rb_yield(&inner, 1, &v, &r);
                if (st == RB_OK) st = rb_is_truthy(&inner, r, &hit);
            }
        }
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        if (hit) return rb_make_integer(sc, (int64_t)i, out);
    }
    return rb_make_nil(sc, out);
}

static rb_status arr_delete(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    int has_blk = 0, removed = 0;
    size_t len = 0, w = 0;
    rb_handle last = {0};
    (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(check_not_frozen(sc, self));
    RB_TRY(rb_block_given(sc, &has_blk));
    RB_TRY(rb_array_length(sc, self, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle v; int eq = 0;
        RB_TRY(rb_array_get(sc, self, i, &v));
        RB_TRY(eq_ruby(sc, v, args[0], &eq));
        if (eq) { last = v; removed = 1; }
        else {
            if (w != i) RB_TRY(rb_array_set(sc, self, w, v));
            ++w;
        }
    }
    if (removed) {
        RB_TRY(rb_array_resize(sc, self, w));
        *out = last;
        return RB_OK;
    }
    if (has_blk) return rb_yield(sc, 0, NULL, out);
    return rb_make_nil(sc, out);
}

static rb_status arr_select_reject(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                   const rb_handle *args, rb_handle *out, void *ctx) {
    int spec = (int)(uintptr_t)ctx; /* bit0: reject, bit1: inplace */
    int is_rej = (spec & 1) != 0, inplace = (spec & 2) != 0;
    int has_blk = 0;
    size_t len = 0;
    (void)args;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    if (!has_blk) {
        rb_handle sym;
        const char *m = is_rej ? "reject" : "select";
        RB_TRY(rb_make_symbol(sc, m, strlen(m), &sym));
        return rb_call(sc, self, "to_enum", 1, &sym, out);
    }
    if (inplace) RB_TRY(check_not_frozen(sc, self));
    RB_TRY(rb_array_length(sc, self, &len));
    if (inplace) {
        size_t w = 0;
        for (size_t i = 0; i < len; ++i) {
            rb_handle_scope inner; rb_handle v, r = {0}; int keep = 0; rb_status st;
            RB_TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, self, i, &v);
            if (st == RB_OK) st = rb_yield(&inner, 1, &v, &r);
            if (st == RB_OK) st = rb_is_truthy(&inner, r, &keep);
            if (st == RB_OK) {
                if (is_rej) keep = !keep;
                if (keep) {
                    if (w != i) st = rb_array_set(&inner, self, w, v);
                    ++w;
                }
            }
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
        RB_TRY(rb_array_resize(sc, self, w));
        *out = self;
        return RB_OK;
    }
    rb_handle res;
    RB_TRY(rb_make_array_cap(sc, len, &res));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v, r = {0}; int keep = 0; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) st = rb_yield(&inner, 1, &v, &r);
        if (st == RB_OK) st = rb_is_truthy(&inner, r, &keep);
        if (st == RB_OK) {
            if (is_rej) keep = !keep;
            if (keep) st = rb_array_push(&inner, res, v);
        }
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    *out = res;
    return RB_OK;
}

enum { AP_ANY, AP_ALL, AP_NONE, AP_ONE };

static rb_status arr_pred(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    int op = (int)(uintptr_t)ctx;
    int has_blk = 0;
    size_t len = 0, matches = 0;
    if (argc > 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    RB_TRY(rb_array_length(sc, self, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v, r = {0}; int truth = 0; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) {
            if (argc == 1) { st = rb_call(&inner, args[0], "===", 1, &v, &r); if (st == RB_OK) st = rb_is_truthy(&inner, r, &truth); }
            else if (has_blk) { st = rb_yield(&inner, 1, &v, &r); if (st == RB_OK) st = rb_is_truthy(&inner, r, &truth); }
            else st = rb_is_truthy(&inner, v, &truth);
        }
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        if (op == AP_ANY && truth) return rb_make_bool(sc, 1, out);
        if (op == AP_ALL && !truth) return rb_make_bool(sc, 0, out);
        if (op == AP_NONE && truth) return rb_make_bool(sc, 0, out);
        if (op == AP_ONE && truth) { if (++matches > 1) return rb_make_bool(sc, 0, out); }
    }
    return rb_make_bool(sc, op == AP_ANY ? 0 : (op == AP_ONE ? (matches == 1) : 1), out);
}

static rb_status arr_count(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    int has_blk = 0;
    size_t len = 0, cnt = 0;
    (void)ctx;
    if (argc > 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    RB_TRY(rb_array_length(sc, self, &len));
    if (argc == 0 && !has_blk) return rb_make_integer(sc, (int64_t)len, out);
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v, r = {0}; int hit = 0; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) {
            if (argc == 1) st = eq_ruby(&inner, v, args[0], &hit);
            else { st = rb_yield(&inner, 1, &v, &r); if (st == RB_OK) st = rb_is_truthy(&inner, r, &hit); }
        }
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        if (hit) ++cnt;
    }
    return rb_make_integer(sc, (int64_t)cnt, out);
}

static rb_status arr_flatten_rec(rb_handle_scope *sc, rb_handle src, rb_handle dst, int64_t depth,
                                 const array_path *parent) {
    array_path path = {parent, src};
    RB_TRY(check_path(sc, parent, src, "tried to flatten recursive array"));
    size_t len = 0;
    RB_TRY(rb_array_length(sc, src, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v; rb_type_tag tag = RB_TYPE_NIL; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, src, i, &v);
        if (st == RB_OK) st = rb_value_type(&inner, v, &tag);
        if (st == RB_OK) {
            if (tag == RB_TYPE_ARRAY && depth != 0)
                st = arr_flatten_rec(&inner, v, dst, depth < 0 ? -1 : depth - 1, &path);
            else
                st = rb_array_push(&inner, dst, v);
        }
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    return RB_OK;
}

static rb_status arr_flatten(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t depth = -1;
    rb_handle res;
    (void)ctx;
    if (argc > 1) return rb_gem_arity_error(sc);
    if (argc == 1) RB_TRY(rb_to_integer(sc, args[0], &depth));
    RB_TRY(rb_make_array_cap(sc, 8, &res));
    RB_TRY(arr_flatten_rec(sc, self, res, depth, NULL));
    *out = res;
    return RB_OK;
}

static rb_status arr_rotate(rb_handle_scope *sc,rb_handle self,uint32_t argc,
                            const rb_handle *args,rb_handle *out,void *ctx) {
    int64_t offset=1;
    size_t n;
    rb_handle copy;
    if (argc>1) return rb_gem_arity_error(sc);
    if (argc) RB_TRY(rb_to_integer(sc,args[0],&offset));
    if (ctx) RB_TRY(check_not_frozen(sc,self));
    RB_TRY(rb_array_length(sc,self,&n));
    if (n) { offset%=(int64_t)n; if (offset<0) offset+=(int64_t)n; }
    else offset=0;
    RB_TRY(rb_make_array_cap(sc,n,&copy));
    RB_TRY(rb_array_append_span(sc,copy,self,(size_t)offset,n-(size_t)offset,1));
    RB_TRY(rb_array_append_span(sc,copy,self,0,(size_t)offset,1));
    if (ctx) {
        RB_TRY(rb_array_resize(sc,self,0));
        RB_TRY(rb_array_append_span(sc,self,copy,0,n,1));
    }
    *out=ctx ? self : copy;
    return RB_OK;
}

static rb_status arr_uniq(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    size_t len = 0;
    rb_handle seen, res;
    int block=0;
    (void)args;
    RB_TRY(rb_block_given(sc,&block));
    if (ctx) RB_TRY(check_not_frozen(sc,self));
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_array_length(sc, self, &len));
    RB_TRY(rb_make_hash(sc, &seen));
    RB_TRY(rb_make_array_cap(sc, len, &res));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v, prev, t, key; int found = 0; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st==RB_OK) {
            if (block) st=rb_yield(&inner,1,&v,&key);
            else key=v;
        }
        if (st == RB_OK) st = rb_hash_get(&inner, seen, key, &prev, &found);
        if (st == RB_OK && !found) {
            st = rb_make_bool(&inner, 1, &t);
            if (st == RB_OK) st = rb_hash_set(&inner, seen, key, t);
            if (st == RB_OK) st = rb_array_push(&inner, res, v);
        }
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    if (ctx) {
        size_t count;
        RB_TRY(rb_array_length(sc,res,&count));
        if (count==len) return rb_make_nil(sc,out);
        RB_TRY(rb_array_ensure(sc,self,count));
        RB_TRY(rb_array_resize(sc,self,0));
        RB_TRY(rb_array_append_span(sc,self,res,0,count,1));
        res=self;
    }
    *out = res;
    return RB_OK;
}

static rb_status cmp_elems(rb_handle_scope *sc, rb_handle a, rb_handle b, int has_blk, int *out_cmp) {
    if (!has_blk) {
        rb_type_tag ta, tb;
        RB_TRY(rb_value_type(sc, a, &ta));
        RB_TRY(rb_value_type(sc, b, &tb));
        if (ta == RB_TYPE_INTEGER && tb == RB_TYPE_INTEGER) {
            int64_t ia = 0, ib = 0;
            RB_TRY(rb_get_integer(sc, a, &ia));
            RB_TRY(rb_get_integer(sc, b, &ib));
            *out_cmp = ia < ib ? -1 : (ia > ib ? 1 : 0);
            return RB_OK;
        }
        rb_handle r; int64_t c = 0;
        RB_TRY(rb_call(sc, a, "<=>", 1, &b, &r));
        rb_type_tag rt; RB_TRY(rb_value_type(sc, r, &rt));
        if (rt == RB_TYPE_NIL) return rb_gem_raise(sc, "ArgumentError", "comparison failed");
        RB_TRY(rb_to_integer(sc, r, &c));
        *out_cmp = c < 0 ? -1 : (c > 0 ? 1 : 0);
        return RB_OK;
    }
    rb_handle args[2] = {a, b}, r; int64_t c = 0;
    RB_TRY(rb_yield(sc, 2, args, &r));
    RB_TRY(rb_to_integer(sc, r, &c));
    *out_cmp = c < 0 ? -1 : (c > 0 ? 1 : 0);
    return RB_OK;
}

static rb_status mergesort_arr(rb_handle_scope *sc, rb_handle arr, rb_handle tmp,
                               size_t lo, size_t hi, int has_blk) {
    if (hi - lo <= 1) return RB_OK;
    size_t mid = lo + (hi - lo) / 2;
    RB_TRY(mergesort_arr(sc, arr, tmp, lo, mid, has_blk));
    RB_TRY(mergesort_arr(sc, arr, tmp, mid, hi, has_blk));
    size_t i = lo, j = mid, k = lo;
    while (i < mid && j < hi) {
        rb_handle_scope inner; rb_handle a, b = {0}; int cmp = 0; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, arr, i, &a);
        if (st == RB_OK) st = rb_array_get(&inner, arr, j, &b);
        if (st == RB_OK) st = cmp_elems(&inner, a, b, has_blk, &cmp);
        if (st == RB_OK) {
            if (cmp <= 0) { st = rb_array_set(&inner, tmp, k++, a); ++i; }
            else          { st = rb_array_set(&inner, tmp, k++, b); ++j; }
        }
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    while (i < mid) {
        rb_handle_scope inner; rb_handle a; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, arr, i++, &a);
        if (st == RB_OK) st = rb_array_set(&inner, tmp, k++, a);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    while (j < hi) {
        rb_handle_scope inner; rb_handle b; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, arr, j++, &b);
        if (st == RB_OK) st = rb_array_set(&inner, tmp, k++, b);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    for (size_t p = lo; p < hi; ++p) {
        rb_handle_scope inner; rb_handle v; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, tmp, p, &v);
        if (st == RB_OK) st = rb_array_set(&inner, arr, p, v);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    return RB_OK;
}

static rb_status arr_sort(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    int bang = (int)(uintptr_t)ctx, has_blk = 0;
    size_t len = 0;
    (void)args;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    rb_handle target = self;
    if (bang) RB_TRY(check_not_frozen(sc, self));
    else RB_TRY(arr_dup(sc, self, 0, NULL, &target, NULL));
    RB_TRY(rb_array_length(sc, target, &len));
    if (len > 1) {
        rb_handle tmp;
        RB_TRY(rb_make_array_cap(sc, len, &tmp));
        RB_TRY(rb_array_resize(sc, tmp, len));
        RB_TRY(mergesort_arr(sc, target, tmp, 0, len, has_blk));
    }
    *out = target;
    return RB_OK;
}

static rb_status arr_each_with_index(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                     const rb_handle *args, rb_handle *out, void *ctx) {
    int has_blk = 0;
    size_t len = 0;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    if (!has_blk) {
        rb_handle sym;
        RB_TRY(rb_make_symbol(sc, "each_with_index", 15, &sym));
        return rb_call(sc, self, "to_enum", 1, &sym, out);
    }
    for (size_t i = 0; ; ++i) {
        RB_TRY(rb_array_length(sc, self, &len));
        if (i >= len) break;
        rb_handle_scope inner; rb_handle yargs[2], res; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &yargs[0]);
        if (st == RB_OK) st = rb_make_integer(&inner, (int64_t)i, &yargs[1]);
        if (st == RB_OK) st = rb_yield(&inner, 2, yargs, &res);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    *out = self;
    return RB_OK;
}

static rb_status arr_sum(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    int has_blk = 0;
    size_t len = 0;
    rb_handle acc;
    (void)ctx;
    if (argc > 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    if (argc == 1) acc = args[0];
    else RB_TRY(rb_make_integer(sc, 0, &acc));
    RB_TRY(rb_array_length(sc, self, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle v, item, next_acc;
        RB_TRY(rb_array_get(sc, self, i, &v));
        if (has_blk) RB_TRY(rb_yield(sc, 1, &v, &item));
        else item = v;
        RB_TRY(rb_call(sc, acc, "+", 1, &item, &next_acc));
        acc = next_acc;
    }
    *out = acc;
    return RB_OK;
}

static rb_status arr_pack(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    const char *fmt; size_t flen, alen = 0, ai = 0, fi = 0;
    rb_handle res;
    (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_string_view(sc, args[0], &fmt, &flen));
    RB_TRY(rb_array_length(sc, self, &alen));
    RB_TRY(rb_make_string(sc, "", 0, &res));
    while (fi < flen) {
        RB_TRY(rb_string_view(sc, args[0], &fmt, &flen));
        char d = fmt[fi++];
        if (isspace((unsigned char)d)) continue;
        size_t count = 1; int star = 0;
        if (fi < flen && fmt[fi] == '*') { star = 1; ++fi; }
        else if (fi < flen && isdigit((unsigned char)fmt[fi])) {
            count = 0;
            while (fi < flen && isdigit((unsigned char)fmt[fi]))
                count = count * 10u + (size_t)(fmt[fi++] - '0');
        }
        if (d == 'x') {
            for (size_t k = 0; k < count; ++k) { char z = 0; RB_TRY(rb_string_append(sc, res, &z, 1)); }
            continue;
        }
        if (d == 'a' || d == 'A' || d == 'Z') {
            if (ai >= alen) return rb_gem_raise(sc, "ArgumentError", "too few arguments");
            rb_handle item, sh; const char *sp; size_t sl;
            RB_TRY(rb_array_get(sc, self, ai++, &item));
            RB_TRY(rb_to_string(sc, item, &sh));
            RB_TRY(rb_string_view(sc, sh, &sp, &sl));
            size_t take = star ? sl : (count < sl ? count : sl);
            if (take) RB_TRY(rb_string_append(sc, res, sp, take));
            if (!star && count > sl) {
                char pad = d == 'A' ? ' ' : '\0';
                for (size_t k = sl; k < count; ++k) RB_TRY(rb_string_append(sc, res, &pad, 1));
            } else if (star && d == 'Z') {
                char z = '\0'; RB_TRY(rb_string_append(sc, res, &z, 1));
            }
            continue;
        }
        size_t n = star ? (ai < alen ? alen - ai : 0) : count;
        for (size_t k = 0; k < n; ++k) {
            if (ai >= alen) return rb_gem_raise(sc, "ArgumentError", "too few arguments");
            rb_handle item; int64_t v = 0; unsigned char b[8]; size_t w = 0;
            RB_TRY(rb_array_get(sc, self, ai++, &item));
            RB_TRY(rb_to_integer(sc, item, &v));
            uint64_t u = (uint64_t)v;
            if (d == 'C' || d == 'c') { b[0] = (unsigned char)u; w = 1; }
            else if (d == 'S' || d == 's' || d == 'v') { b[0] = (unsigned char)u; b[1] = (unsigned char)(u >> 8); w = 2; }
            else if (d == 'n') { b[0] = (unsigned char)(u >> 8); b[1] = (unsigned char)u; w = 2; }
            else if (d == 'L' || d == 'l' || d == 'V') {
                b[0] = (unsigned char)u; b[1] = (unsigned char)(u >> 8);
                b[2] = (unsigned char)(u >> 16); b[3] = (unsigned char)(u >> 24); w = 4;
            } else if (d == 'N') {
                b[0] = (unsigned char)(u >> 24); b[1] = (unsigned char)(u >> 16);
                b[2] = (unsigned char)(u >> 8); b[3] = (unsigned char)u; w = 4;
            } else if (d == 'Q' || d == 'q') {
                for (int j = 0; j < 8; ++j) b[j] = (unsigned char)(u >> (j * 8));
                w = 8;
            } else return rb_gem_raise(sc, "ArgumentError", "unsupported pack directive");
            RB_TRY(rb_string_append(sc, res, (const char *)b, w));
        }
    }
    *out = res;
    return RB_OK;
}

static rb_status arr_transpose(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    size_t rows=0,width=0;
    (void)args; (void)ctx;
    if (argc) return rb_gem_arity_error(sc);
    RB_TRY(rb_array_length(sc,self,&rows));
    RB_TRY(rb_make_array_cap(sc,0,out));
    for (size_t i=0;i<rows;++i) {
        rb_handle_scope inner;
        rb_handle row;
        size_t n=0;
        RB_TRY(rb_scope_open(sc->state,&inner));
        rb_status status=rb_array_get(&inner,self,i,&row);
        if (status==RB_OK) status=rb_array_length(&inner,row,&n);
        if (!i) width=n;
        if (status==RB_OK && width!=n) status=rb_gem_raise(&inner,"IndexError","element size differs");
        for (size_t j=0;j<width && status==RB_OK;++j) {
            rb_handle_scope cell;
            rb_handle dest,item;
            status=rb_scope_open(sc->state,&cell);
            if (status!=RB_OK) break;
            if (!i) {
                status=rb_make_array_cap(&cell,rows,&dest);
                if (status==RB_OK) status=rb_array_push(&cell,*out,dest);
            } else status=rb_array_get(&cell,*out,j,&dest);
            if (status==RB_OK) status=rb_array_get(&cell,row,j,&item);
            if (status==RB_OK) status=rb_array_push(&cell,dest,item);
            rb_scope_close(&cell);
        }
        rb_scope_close(&inner);
        if (status!=RB_OK) return status;
    }
    return RB_OK;
}

rb_status rb_gem_array_init(rb_handle_scope *sc) {
    rb_handle arr;
    RB_TRY(rb_get_constant(sc, NULL, "Array", &arr));

    RB_TRY(rb_define_singleton_method(sc, arr, "new", arr_new, NULL));
    RB_TRY(rb_define_leaf_method(sc, arr, "fill", arr_fill, NULL, 1, 3, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "*", arr_mul, NULL, 1, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "slice", arr_slice, (void *)(uintptr_t)0, 1, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "slice!", arr_slice, (void *)(uintptr_t)1, 1, 2, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "first", arr_first_last, (void *)(uintptr_t)0, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "last", arr_first_last, (void *)(uintptr_t)1, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "reverse", arr_reverse, (void *)(uintptr_t)0, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "reverse!", arr_reverse, (void *)(uintptr_t)1, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "dup", arr_dup, NULL, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "compact", arr_compact, (void *)(uintptr_t)0, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "compact!", arr_compact, (void *)(uintptr_t)1, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "delete_at", arr_delete_at, NULL, 1, 1, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, arr, "+", arr_concat_plus, (void *)(uintptr_t)1, 1, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));

    RB_TRY(rb_define_method(sc, arr, "unshift", arr_unshift, NULL));
    RB_TRY(rb_define_method(sc, arr, "prepend", arr_unshift, NULL));
    RB_TRY(rb_define_method(sc, arr, "shift", arr_shift, NULL));
    RB_TRY(rb_define_method(sc, arr, "concat", arr_concat_plus, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, arr, "join", arr_join, NULL));
    RB_TRY(rb_define_method(sc, arr, "include?", arr_include, NULL));
    RB_TRY(rb_define_method(sc, arr, "index", arr_index, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, arr, "rindex", arr_index, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, arr, "delete", arr_delete, NULL));
    RB_TRY(rb_define_method(sc, arr, "select", arr_select_reject, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, arr, "filter", arr_select_reject, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, arr, "reject", arr_select_reject, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, arr, "keep_if", arr_select_reject, (void *)(uintptr_t)2));
    RB_TRY(rb_define_method(sc, arr, "delete_if", arr_select_reject, (void *)(uintptr_t)3));
    RB_TRY(rb_define_method(sc, arr, "any?", arr_pred, (void *)(uintptr_t)AP_ANY));
    RB_TRY(rb_define_method(sc, arr, "all?", arr_pred, (void *)(uintptr_t)AP_ALL));
    RB_TRY(rb_define_method(sc, arr, "none?", arr_pred, (void *)(uintptr_t)AP_NONE));
    RB_TRY(rb_define_method(sc, arr, "one?", arr_pred, (void *)(uintptr_t)AP_ONE));
    RB_TRY(rb_define_method(sc, arr, "count", arr_count, NULL));
    RB_TRY(rb_define_method(sc, arr, "uniq!", arr_uniq, (void *)1));
    RB_TRY(rb_define_method(sc, arr, "rotate!", arr_rotate, (void *)1));
    RB_TRY(rb_define_method(sc, arr, "rotate", arr_rotate, NULL));
    RB_TRY(rb_define_method(sc, arr, "transpose", arr_transpose, NULL));
    RB_TRY(rb_define_method(sc, arr, "flatten", arr_flatten, NULL));
    RB_TRY(rb_define_method(sc, arr, "uniq", arr_uniq, NULL));
    RB_TRY(rb_define_method(sc, arr, "sort", arr_sort, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, arr, "sort!", arr_sort, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, arr, "each_with_index", arr_each_with_index, NULL));
    RB_TRY(rb_define_method(sc, arr, "sum", arr_sum, NULL));
    return rb_define_method(sc, arr, "pack", arr_pack, NULL);
}
