/* Standard Array gem. Uses only the public opaque ruby_core.h C API.
 * Preserves Core hot primitives ([], []=, push, <<, pop, clear, length, size,
 * empty?, ==, each, map, collect, hash, eql?) so quickened & JIT paths stay intact. */
#include <ruby_core.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define TRY(expr) do { rb_status st_ = (expr); if (st_ != RB_OK) return st_; } while (0)

static rb_status raise_err(rb_handle_scope *sc, const char *name, const char *msg) {
    rb_handle cls;
    TRY(rb_get_constant(sc, NULL, name, &cls));
    return rb_raise(sc, cls, msg);
}

static rb_status check_not_frozen(rb_handle_scope *sc, rb_handle arr) {
    int froz = 0;
    TRY(rb_is_frozen(sc, arr, &froz));
    return froz ? raise_err(sc, "FrozenError", "can't modify frozen Array") : RB_OK;
}

static int resolve_arr_range(rb_handle_scope *sc, rb_handle rgh, size_t total,
                             size_t *out_start, size_t *out_len) {
    rb_handle bh, eh; rb_type_tag bt, et; int excl = 0;
    int64_t b = 0, e = (int64_t)total - 1;
    if (rb_range_parts(sc, rgh, &bh, &eh, &excl) != RB_OK) return -1;
    if (rb_value_type(sc, bh, &bt) != RB_OK || rb_value_type(sc, eh, &et) != RB_OK) return -1;
    if (bt != RB_TYPE_NIL) {
        if (rb_to_integer(sc, bh, &b) != RB_OK) return -1;
        if (b < 0) b += (int64_t)total;
    }
    if (et != RB_TYPE_NIL) {
        if (rb_to_integer(sc, eh, &e) != RB_OK) return -1;
        if (e < 0) e += (int64_t)total;
        if (excl) --e;
    }
    if (b < 0 || (uint64_t)b > total) return 0;
    if (e < b) { *out_start = (size_t)b; *out_len = 0; return 1; }
    if ((uint64_t)e >= total) e = (int64_t)total - 1;
    *out_start = (size_t)b;
    *out_len = (size_t)(e - b + 1);
    return 1;
}

/* ---- Construction & Fast Leaves ---- */

static rb_status arr_new_impl(rb_handle_scope *sc, uint32_t argc,
                              const rb_handle *args, rb_handle *out) {
    int has_blk = 0;
    if (argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    if (argc == 0) return rb_make_array(sc, 0, NULL, out);
    rb_type_tag t0;
    TRY(rb_value_type(sc, args[0], &t0));
    if (argc == 1 && t0 == RB_TYPE_ARRAY) {
        size_t len = 0; rb_handle res;
        TRY(rb_array_length(sc, args[0], &len));
        TRY(rb_make_array_cap(sc, len, &res));
        for (size_t i = 0; i < len; ++i) {
            rb_handle_scope inner; rb_handle v; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, args[0], i, &v);
            if (st == RB_OK) st = rb_array_push(&inner, res, v);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
        *out = res;
        return RB_OK;
    }
    int64_t count = 0;
    TRY(rb_to_integer(sc, args[0], &count));
    if (count < 0) return raise_err(sc, "ArgumentError", "negative array size");
    rb_handle res, def = {0};
    TRY(rb_make_array_cap(sc, (size_t)count, &res));
    if (!has_blk) {
        if (argc == 2) def = args[1];
        else TRY(rb_make_nil(sc, &def));
        for (int64_t i = 0; i < count; ++i) TRY(rb_array_push(sc, res, def));
    } else {
        for (int64_t i = 0; i < count; ++i) {
            rb_handle_scope inner; rb_handle idx, v = {0}; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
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
    TRY(rb_get_constant(sc, NULL, "Array", &arr_cls));
    TRY(rb_equal_identity(sc, self, arr_cls, &is_arr));
    if (!is_arr) return raise_err(sc, "TypeError", "subclassing Array is not supported");
    return arr_new_impl(sc, argc, args, out);
}

static rb_status arr_fill(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    int has_blk = 0;
    size_t len = 0, start = 0, count = 0;
    rb_handle val = {0};
    uint32_t arg_off = 0;
    (void)ctx;
    TRY(rb_block_given(sc, &has_blk));
    TRY(check_not_frozen(sc, self));
    TRY(rb_array_length(sc, self, &len));
    if (!has_blk) {
        if (argc < 1 || argc > 3) return raise_err(sc, "ArgumentError", "wrong number of arguments");
        val = args[0];
        arg_off = 1;
    } else {
        if (argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    }
    uint32_t rem = argc - arg_off;
    if (rem == 0) {
        start = 0; count = len;
    } else {
        rb_type_tag rt;
        TRY(rb_value_type(sc, args[arg_off], &rt));
        if (rem == 1 && rt == RB_TYPE_RANGE) {
            rb_handle bh, eh; rb_type_tag bt, et; int excl = 0;
            int64_t b = 0, e = (int64_t)len - 1;
            TRY(rb_range_parts(sc, args[arg_off], &bh, &eh, &excl));
            TRY(rb_value_type(sc, bh, &bt));
            TRY(rb_value_type(sc, eh, &et));
            if (bt != RB_TYPE_NIL) {
                TRY(rb_to_integer(sc, bh, &b));
                if (b < 0) { b += (int64_t)len; if (b < 0) return raise_err(sc, "RangeError", "range out of bounds"); }
            }
            if (et != RB_TYPE_NIL) {
                TRY(rb_to_integer(sc, eh, &e));
                if (e < 0) e += (int64_t)len;
                if (excl) --e;
            }
            start = (size_t)b;
            count = e < b ? 0 : (size_t)(e - b + 1);
        } else {
            int64_t s = 0, n = -1;
            rb_type_tag st0;
            TRY(rb_value_type(sc, args[arg_off], &st0));
            if (st0 != RB_TYPE_NIL) {
                TRY(rb_to_integer(sc, args[arg_off], &s));
                if (s < 0) { s += (int64_t)len; if (s < 0) s = 0; }
            }
            start = (size_t)s;
            if (rem == 2) {
                rb_type_tag st1;
                TRY(rb_value_type(sc, args[arg_off + 1], &st1));
                if (st1 != RB_TYPE_NIL) {
                    TRY(rb_to_integer(sc, args[arg_off + 1], &n));
                    count = n < 0 ? 0 : (size_t)n;
                } else {
                    count = start < len ? len - start : 0;
                }
            } else {
                count = start < len ? len - start : 0;
            }
        }
    }
    if (count > 0) {
        if (start > (size_t)UINT32_MAX - count) return RB_LIMIT;
        size_t end = start + count;
        if (end > len) TRY(rb_array_ensure(sc, self, end));
        for (size_t i = start; i < end; ++i) {
            if (!has_blk) {
                TRY(rb_array_set(sc, self, i, val));
            } else {
                rb_handle_scope inner; rb_handle idx, v = {0}; rb_status st;
                TRY(rb_scope_open(sc->state, &inner));
                st = rb_make_integer(&inner, (int64_t)i, &idx);
                if (st == RB_OK) st = rb_yield(&inner, 1, &idx, &v);
                if (st == RB_OK) st = rb_array_set(&inner, self, i, v);
                rb_scope_close(&inner);
                if (st != RB_OK) return st;
            }
        }
    }
    *out = self;
    return RB_OK;
}

static rb_status arr_join_impl(rb_handle_scope *sc, rb_handle self, const char *sep, size_t slen, rb_handle *out) {
    size_t len = 0;
    rb_handle acc;
    TRY(rb_array_length(sc, self, &len));
    TRY(rb_make_string(sc, "", 0, &acc));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle elem, s = {0}; rb_status st;
        const char *ep = NULL; size_t elen = 0;
        if (i > 0 && slen > 0) TRY(rb_string_append(sc, acc, sep, slen));
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &elem);
        if (st == RB_OK) {
            rb_type_tag et;
            st = rb_value_type(&inner, elem, &et);
            if (st == RB_OK && et == RB_TYPE_STRING) s = elem;
            else if (st == RB_OK && et == RB_TYPE_ARRAY) st = arr_join_impl(&inner, elem, sep, slen, &s);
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
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    if (argc == 1) {
        rb_type_tag t;
        TRY(rb_value_type(sc, args[0], &t));
        if (t != RB_TYPE_NIL) {
            rb_handle sh;
            TRY(rb_to_string(sc, args[0], &sh));
            TRY(rb_string_view(sc, sh, &sep, &slen));
            /* Copy small separator or re-view? Use stack/malloc copy so GC can't move it. */
            char *sbuf = slen ? malloc(slen) : NULL;
            if (slen && !sbuf) return RB_OOM;
            if (slen) memcpy(sbuf, sep, slen);
            rb_status st = arr_join_impl(sc, self, sbuf ? sbuf : "", slen, out);
            free(sbuf);
            return st;
        }
    }
    return arr_join_impl(sc, self, "", 0, out);
}

static rb_status arr_mul(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_type_tag tag;
    (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_value_type(sc, args[0], &tag));
    if (tag == RB_TYPE_STRING) return arr_join(sc, self, 1, args, out, NULL);
    int64_t times = 0;
    TRY(rb_to_integer(sc, args[0], &times));
    if (times < 0) return raise_err(sc, "ArgumentError", "negative argument");
    size_t len = 0;
    TRY(rb_array_length(sc, self, &len));
    if (times == 0 || len == 0) return rb_make_array(sc, 0, NULL, out);
    if ((uint64_t)times > (uint64_t)UINT32_MAX / len) return RB_LIMIT;
    size_t total = (size_t)times * len;
    rb_handle res;
    TRY(rb_make_array_cap(sc, total, &res));
    for (int64_t t = 0; t < times; ++t) {
        for (size_t i = 0; i < len; ++i) {
            rb_handle_scope inner; rb_handle v; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, self, i, &v);
            if (st == RB_OK) st = rb_array_push(&inner, res, v);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
    }
    *out = res;
    return RB_OK;
}

static rb_status arr_slice_common(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                  const rb_handle *args, rb_handle *out, int bang) {
    size_t len = 0, s0 = 0, slen = 0;
    rb_type_tag t0;
    int single = 0;
    if (argc < 1 || argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    if (bang) TRY(check_not_frozen(sc, self));
    TRY(rb_array_length(sc, self, &len));
    TRY(rb_value_type(sc, args[0], &t0));
    if (argc == 1 && t0 == RB_TYPE_RANGE) {
        int r = resolve_arr_range(sc, args[0], len, &s0, &slen);
        if (r < 0) return RB_EXCEPTION;
        if (r == 0) return rb_make_nil(sc, out);
    } else {
        int64_t start = 0, cnt = 1;
        TRY(rb_to_integer(sc, args[0], &start));
        if (argc == 2) TRY(rb_to_integer(sc, args[1], &cnt));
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
        TRY(rb_array_get(sc, self, s0, out));
    } else {
        rb_handle res;
        TRY(rb_make_array_cap(sc, slen, &res));
        for (size_t i = 0; i < slen; ++i) {
            rb_handle_scope inner; rb_handle v; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, self, s0 + i, &v);
            if (st == RB_OK) st = rb_array_push(&inner, res, v);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
        *out = res;
    }
    if (bang && slen > 0) {
        for (size_t i = s0 + slen; i < len; ++i) {
            rb_handle_scope inner; rb_handle v; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, self, i, &v);
            if (st == RB_OK) st = rb_array_set(&inner, self, i - slen, v);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
        TRY(rb_array_resize(sc, self, len - slen));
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
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_array_length(sc, self, &len));
    if (argc == 0) {
        if (len == 0) return rb_make_nil(sc, out);
        return rb_array_get(sc, self, is_last ? len - 1 : 0, out);
    }
    int64_t n = 0;
    TRY(rb_to_integer(sc, args[0], &n));
    if (n < 0) return raise_err(sc, "ArgumentError", "negative array size");
    size_t take = (uint64_t)n > len ? len : (size_t)n;
    size_t start = is_last ? len - take : 0;
    rb_handle res;
    TRY(rb_make_array_cap(sc, take, &res));
    for (size_t i = 0; i < take; ++i) {
        rb_handle_scope inner; rb_handle v; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, start + i, &v);
        if (st == RB_OK) st = rb_array_push(&inner, res, v);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    *out = res;
    return RB_OK;
}

static rb_status arr_unshift(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    size_t len = 0;
    (void)ctx;
    TRY(check_not_frozen(sc, self));
    if (argc == 0) { *out = self; return RB_OK; }
    TRY(rb_array_length(sc, self, &len));
    TRY(rb_array_resize(sc, self, len + argc));
    for (size_t i = len; i-- > 0; ) {
        rb_handle_scope inner; rb_handle v; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) st = rb_array_set(&inner, self, i + argc, v);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    for (uint32_t i = 0; i < argc; ++i) TRY(rb_array_set(sc, self, i, args[i]));
    *out = self;
    return RB_OK;
}

static rb_status arr_shift(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    (void)ctx;
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(check_not_frozen(sc, self));
    if (argc == 0) {
        rb_handle zero;
        TRY(rb_make_integer(sc, 0, &zero));
        return arr_slice_common(sc, self, 1, &zero, out, 1);
    }
    int64_t n = 0;
    TRY(rb_to_integer(sc, args[0], &n));
    if (n < 0) return raise_err(sc, "ArgumentError", "negative array size");
    rb_handle sargs[2];
    TRY(rb_make_integer(sc, 0, &sargs[0]));
    sargs[1] = args[0];
    return arr_slice_common(sc, self, 2, sargs, out, 1);
}

static rb_status arr_concat_plus(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                 const rb_handle *args, rb_handle *out, void *ctx) {
    int plus = (int)(uintptr_t)ctx;
    if (plus && argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    if (!plus) TRY(check_not_frozen(sc, self));
    rb_handle dst = self;
    if (plus) {
        size_t l0 = 0, l1 = 0;
        TRY(rb_array_length(sc, self, &l0));
        TRY(rb_array_length(sc, args[0], &l1));
        TRY(rb_make_array_cap(sc, l0 + l1, &dst));
        for (size_t i = 0; i < l0; ++i) {
            rb_handle_scope inner; rb_handle v; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, self, i, &v);
            if (st == RB_OK) st = rb_array_push(&inner, dst, v);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
    }
    for (uint32_t a = 0; a < argc; ++a) {
        size_t alen = 0;
        TRY(rb_array_length(sc, args[a], &alen));
        for (size_t i = 0; i < alen; ++i) {
            rb_handle_scope inner; rb_handle v; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, args[a], i, &v);
            if (st == RB_OK) st = rb_array_push(&inner, dst, v);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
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
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_array_length(sc, self, &len));
    if (bang) {
        TRY(check_not_frozen(sc, self));
        for (size_t i = 0; i < len / 2; ++i) {
            rb_handle_scope inner; rb_handle a, b = {0}; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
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
    TRY(rb_make_array_cap(sc, len, &res));
    for (size_t i = len; i-- > 0; ) {
        rb_handle_scope inner; rb_handle v; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    return arr_new_impl(sc, 1, &self, out);
}

static rb_status arr_compact(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    int bang = (int)(uintptr_t)ctx;
    size_t len = 0;
    (void)args;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_array_length(sc, self, &len));
    if (bang) {
        TRY(check_not_frozen(sc, self));
        size_t w = 0;
        for (size_t i = 0; i < len; ++i) {
            rb_handle_scope inner; rb_handle v; rb_type_tag tag = RB_TYPE_NIL; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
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
        TRY(rb_array_resize(sc, self, w));
        *out = self;
        return RB_OK;
    }
    rb_handle res;
    TRY(rb_make_array_cap(sc, len, &res));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v; rb_type_tag tag = RB_TYPE_NIL; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    return arr_slice_common(sc, self, 1, args, out, 1);
}

static rb_status eq_ruby(rb_handle_scope *sc, rb_handle a, rb_handle b, int *eq_out) {
    int id = 0;
    TRY(rb_equal_identity(sc, a, b, &id));
    if (id) { *eq_out = 1; return RB_OK; }
    rb_handle r;
    TRY(rb_call(sc, a, "==", 1, &b, &r));
    return rb_is_truthy(sc, r, eq_out);
}

static rb_status arr_include(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    size_t len = 0;
    (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_array_length(sc, self, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v; int eq = 0; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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
    TRY(rb_block_given(sc, &has_blk));
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    if (argc == 0 && !has_blk) {
        rb_handle sym;
        const char *m = rev ? "rindex" : "index";
        TRY(rb_make_symbol(sc, m, strlen(m), &sym));
        return rb_call(sc, self, "to_enum", 1, &sym, out);
    }
    TRY(rb_array_length(sc, self, &len));
    for (size_t k = 0; k < len; ++k) {
        size_t i = rev ? (len - 1 - k) : k;
        rb_handle_scope inner; rb_handle v, r = {0}; int hit = 0; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(check_not_frozen(sc, self));
    TRY(rb_block_given(sc, &has_blk));
    TRY(rb_array_length(sc, self, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle v; int eq = 0;
        TRY(rb_array_get(sc, self, i, &v));
        TRY(eq_ruby(sc, v, args[0], &eq));
        if (eq) { last = v; removed = 1; }
        else {
            if (w != i) TRY(rb_array_set(sc, self, w, v));
            ++w;
        }
    }
    if (removed) {
        TRY(rb_array_resize(sc, self, w));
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
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    if (!has_blk) {
        rb_handle sym;
        const char *m = is_rej ? "reject" : "select";
        TRY(rb_make_symbol(sc, m, strlen(m), &sym));
        return rb_call(sc, self, "to_enum", 1, &sym, out);
    }
    if (inplace) TRY(check_not_frozen(sc, self));
    TRY(rb_array_length(sc, self, &len));
    if (inplace) {
        size_t w = 0;
        for (size_t i = 0; i < len; ++i) {
            rb_handle_scope inner; rb_handle v, r = {0}; int keep = 0; rb_status st;
            TRY(rb_scope_open(sc->state, &inner));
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
        TRY(rb_array_resize(sc, self, w));
        *out = self;
        return RB_OK;
    }
    rb_handle res;
    TRY(rb_make_array_cap(sc, len, &res));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v, r = {0}; int keep = 0; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    TRY(rb_array_length(sc, self, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v, r = {0}; int truth = 0; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    TRY(rb_array_length(sc, self, &len));
    if (argc == 0 && !has_blk) return rb_make_integer(sc, (int64_t)len, out);
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v, r = {0}; int hit = 0; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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

static rb_status arr_flatten_rec(rb_handle_scope *sc, rb_handle src, rb_handle dst, int64_t depth) {
    size_t len = 0;
    TRY(rb_array_length(sc, src, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v; rb_type_tag tag = RB_TYPE_NIL; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, src, i, &v);
        if (st == RB_OK) st = rb_value_type(&inner, v, &tag);
        if (st == RB_OK) {
            if (tag == RB_TYPE_ARRAY && depth != 0)
                st = arr_flatten_rec(&inner, v, dst, depth < 0 ? -1 : depth - 1);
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
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    if (argc == 1) TRY(rb_to_integer(sc, args[0], &depth));
    TRY(rb_make_array_cap(sc, 8, &res));
    TRY(arr_flatten_rec(sc, self, res, depth));
    *out = res;
    return RB_OK;
}

static rb_status arr_uniq(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    size_t len = 0;
    rb_handle seen, res;
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_array_length(sc, self, &len));
    TRY(rb_make_hash(sc, &seen));
    TRY(rb_make_array_cap(sc, len, &res));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle v, prev, t; int found = 0; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, self, i, &v);
        if (st == RB_OK) st = rb_hash_get(&inner, seen, v, &prev, &found);
        if (st == RB_OK && !found) {
            st = rb_make_bool(&inner, 1, &t);
            if (st == RB_OK) st = rb_hash_set(&inner, seen, v, t);
            if (st == RB_OK) st = rb_array_push(&inner, res, v);
        }
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    *out = res;
    return RB_OK;
}

static rb_status cmp_elems(rb_handle_scope *sc, rb_handle a, rb_handle b, int has_blk, int *out_cmp) {
    if (!has_blk) {
        rb_type_tag ta, tb;
        TRY(rb_value_type(sc, a, &ta));
        TRY(rb_value_type(sc, b, &tb));
        if (ta == RB_TYPE_INTEGER && tb == RB_TYPE_INTEGER) {
            int64_t ia = 0, ib = 0;
            TRY(rb_get_integer(sc, a, &ia));
            TRY(rb_get_integer(sc, b, &ib));
            *out_cmp = ia < ib ? -1 : (ia > ib ? 1 : 0);
            return RB_OK;
        }
        rb_handle r; int64_t c = 0;
        TRY(rb_call(sc, a, "<=>", 1, &b, &r));
        rb_type_tag rt; TRY(rb_value_type(sc, r, &rt));
        if (rt == RB_TYPE_NIL) return raise_err(sc, "ArgumentError", "comparison failed");
        TRY(rb_to_integer(sc, r, &c));
        *out_cmp = c < 0 ? -1 : (c > 0 ? 1 : 0);
        return RB_OK;
    }
    rb_handle args[2] = {a, b}, r; int64_t c = 0;
    TRY(rb_yield(sc, 2, args, &r));
    TRY(rb_to_integer(sc, r, &c));
    *out_cmp = c < 0 ? -1 : (c > 0 ? 1 : 0);
    return RB_OK;
}

static rb_status mergesort_arr(rb_handle_scope *sc, rb_handle arr, rb_handle tmp,
                               size_t lo, size_t hi, int has_blk) {
    if (hi - lo <= 1) return RB_OK;
    size_t mid = lo + (hi - lo) / 2;
    TRY(mergesort_arr(sc, arr, tmp, lo, mid, has_blk));
    TRY(mergesort_arr(sc, arr, tmp, mid, hi, has_blk));
    size_t i = lo, j = mid, k = lo;
    while (i < mid && j < hi) {
        rb_handle_scope inner; rb_handle a, b = {0}; int cmp = 0; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, arr, i++, &a);
        if (st == RB_OK) st = rb_array_set(&inner, tmp, k++, a);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    while (j < hi) {
        rb_handle_scope inner; rb_handle b; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_array_get(&inner, arr, j++, &b);
        if (st == RB_OK) st = rb_array_set(&inner, tmp, k++, b);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    for (size_t p = lo; p < hi; ++p) {
        rb_handle_scope inner; rb_handle v; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    rb_handle target = self;
    if (bang) TRY(check_not_frozen(sc, self));
    else TRY(arr_dup(sc, self, 0, NULL, &target, NULL));
    TRY(rb_array_length(sc, target, &len));
    if (len > 1) {
        rb_handle tmp;
        TRY(rb_make_array_cap(sc, len, &tmp));
        TRY(rb_array_resize(sc, tmp, len));
        TRY(mergesort_arr(sc, target, tmp, 0, len, has_blk));
    }
    *out = target;
    return RB_OK;
}

static rb_status arr_each_with_index(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                     const rb_handle *args, rb_handle *out, void *ctx) {
    int has_blk = 0;
    size_t len = 0;
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    if (!has_blk) {
        rb_handle sym;
        TRY(rb_make_symbol(sc, "each_with_index", 15, &sym));
        return rb_call(sc, self, "to_enum", 1, &sym, out);
    }
    for (size_t i = 0; ; ++i) {
        TRY(rb_array_length(sc, self, &len));
        if (i >= len) break;
        rb_handle_scope inner; rb_handle yargs[2], res; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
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
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    if (argc == 1) acc = args[0];
    else TRY(rb_make_integer(sc, 0, &acc));
    TRY(rb_array_length(sc, self, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle v, item, next_acc;
        TRY(rb_array_get(sc, self, i, &v));
        if (has_blk) TRY(rb_yield(sc, 1, &v, &item));
        else item = v;
        TRY(rb_call(sc, acc, "+", 1, &item, &next_acc));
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
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, args[0], &fmt, &flen));
    TRY(rb_array_length(sc, self, &alen));
    TRY(rb_make_string(sc, "", 0, &res));
    while (fi < flen) {
        TRY(rb_string_view(sc, args[0], &fmt, &flen));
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
            for (size_t k = 0; k < count; ++k) { char z = 0; TRY(rb_string_append(sc, res, &z, 1)); }
            continue;
        }
        if (d == 'a' || d == 'A' || d == 'Z') {
            if (ai >= alen) return raise_err(sc, "ArgumentError", "too few arguments");
            rb_handle item, sh; const char *sp; size_t sl;
            TRY(rb_array_get(sc, self, ai++, &item));
            TRY(rb_to_string(sc, item, &sh));
            TRY(rb_string_view(sc, sh, &sp, &sl));
            size_t take = star ? sl : (count < sl ? count : sl);
            if (take) TRY(rb_string_append(sc, res, sp, take));
            if (!star && count > sl) {
                char pad = d == 'A' ? ' ' : '\0';
                for (size_t k = sl; k < count; ++k) TRY(rb_string_append(sc, res, &pad, 1));
            } else if (star && d == 'Z') {
                char z = '\0'; TRY(rb_string_append(sc, res, &z, 1));
            }
            continue;
        }
        size_t n = star ? (ai < alen ? alen - ai : 0) : count;
        for (size_t k = 0; k < n; ++k) {
            if (ai >= alen) return raise_err(sc, "ArgumentError", "too few arguments");
            rb_handle item; int64_t v = 0; unsigned char b[8]; size_t w = 0;
            TRY(rb_array_get(sc, self, ai++, &item));
            TRY(rb_to_integer(sc, item, &v));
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
            } else return raise_err(sc, "ArgumentError", "unsupported pack directive");
            TRY(rb_string_append(sc, res, (const char *)b, w));
        }
    }
    *out = res;
    return RB_OK;
}

rb_status rb_gem_array_init(rb_handle_scope *sc) {
    rb_handle arr;
    TRY(rb_get_constant(sc, NULL, "Array", &arr));

    TRY(rb_define_singleton_method(sc, arr, "new", arr_new, NULL));
    TRY(rb_define_leaf_method(sc, arr, "fill", arr_fill, NULL, 1, 3, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "*", arr_mul, NULL, 1, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "slice", arr_slice, (void *)(uintptr_t)0, 1, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "slice!", arr_slice, (void *)(uintptr_t)1, 1, 2, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "first", arr_first_last, (void *)(uintptr_t)0, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "last", arr_first_last, (void *)(uintptr_t)1, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "reverse", arr_reverse, (void *)(uintptr_t)0, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "reverse!", arr_reverse, (void *)(uintptr_t)1, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "dup", arr_dup, NULL, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "compact", arr_compact, (void *)(uintptr_t)0, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "compact!", arr_compact, (void *)(uintptr_t)1, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "delete_at", arr_delete_at, NULL, 1, 1, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, arr, "+", arr_concat_plus, (void *)(uintptr_t)1, 1, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));

    TRY(rb_define_method(sc, arr, "unshift", arr_unshift, NULL));
    TRY(rb_define_method(sc, arr, "prepend", arr_unshift, NULL));
    TRY(rb_define_method(sc, arr, "shift", arr_shift, NULL));
    TRY(rb_define_method(sc, arr, "concat", arr_concat_plus, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, arr, "join", arr_join, NULL));
    TRY(rb_define_method(sc, arr, "include?", arr_include, NULL));
    TRY(rb_define_method(sc, arr, "index", arr_index, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, arr, "rindex", arr_index, (void *)(uintptr_t)1));
    TRY(rb_define_method(sc, arr, "delete", arr_delete, NULL));
    TRY(rb_define_method(sc, arr, "select", arr_select_reject, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, arr, "filter", arr_select_reject, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, arr, "reject", arr_select_reject, (void *)(uintptr_t)1));
    TRY(rb_define_method(sc, arr, "keep_if", arr_select_reject, (void *)(uintptr_t)2));
    TRY(rb_define_method(sc, arr, "delete_if", arr_select_reject, (void *)(uintptr_t)3));
    TRY(rb_define_method(sc, arr, "any?", arr_pred, (void *)(uintptr_t)AP_ANY));
    TRY(rb_define_method(sc, arr, "all?", arr_pred, (void *)(uintptr_t)AP_ALL));
    TRY(rb_define_method(sc, arr, "none?", arr_pred, (void *)(uintptr_t)AP_NONE));
    TRY(rb_define_method(sc, arr, "one?", arr_pred, (void *)(uintptr_t)AP_ONE));
    TRY(rb_define_method(sc, arr, "count", arr_count, NULL));
    TRY(rb_define_method(sc, arr, "flatten", arr_flatten, NULL));
    TRY(rb_define_method(sc, arr, "uniq", arr_uniq, NULL));
    TRY(rb_define_method(sc, arr, "sort", arr_sort, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, arr, "sort!", arr_sort, (void *)(uintptr_t)1));
    TRY(rb_define_method(sc, arr, "each_with_index", arr_each_with_index, NULL));
    TRY(rb_define_method(sc, arr, "sum", arr_sum, NULL));
    TRY(rb_define_method(sc, arr, "pack", arr_pack, NULL));
    return RB_OK;
}
