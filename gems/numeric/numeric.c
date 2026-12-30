/* Standard Numeric & core Object gem. */
#include "rb_internal.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <ruby_gem.h>

/* ---- Integer fast leaves ---- */

static rb_value int_bit_value(rb_value self, const rb_value *args, uint32_t argc) {
    if (argc!=1 || !rb_is_fixnum(self) || !rb_is_fixnum(args[0])) return RB_UNDEF;
    int64_t bit=rb_fixnum_get(args[0]), n=rb_fixnum_get(self);
    if ((uint64_t)bit>=63u) return rb_fixnum(bit>=63 && n<0);
    return rb_fixnum((int64_t)(((uint64_t)n>>(unsigned)bit)&1u));
}

static rb_status int_bit_ref(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t n = 0;
    rb_type_tag t0;
    (void)ctx;
    if (argc < 1 || argc > 2) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_integer(sc, self, &n));
    RB_TRY(rb_value_type(sc, args[0], &t0));
    if (argc == 1 && t0 == RB_TYPE_RANGE) {
        rb_handle bh, eh;
        rb_type_tag bt, et;
        int excl = 0;
        int64_t b = 0, e = 0;
        RB_TRY(rb_range_parts(sc, args[0], &bh, &eh, &excl));
        RB_TRY(rb_value_type(sc, bh, &bt));
        RB_TRY(rb_value_type(sc, eh, &et));
        if (bt != RB_TYPE_NIL) RB_TRY(rb_to_integer(sc, bh, &b));
        if (et == RB_TYPE_NIL) {
            if (b < 0) b = 0;
            if (b >= 63) return rb_make_integer(sc, n < 0 ? -1 : 0, out);
            return rb_make_integer(sc, n >> b, out);
        }
        RB_TRY(rb_to_integer(sc, eh, &e));
        if (excl) --e;
        if (b < 0) b = 0;
        if (e < b) return rb_make_integer(sc, 0, out);
        int64_t len = e - b + 1;
        uint64_t shifted = (b >= 63) ? (n < 0 ? UINT64_MAX : 0u) : (uint64_t)(n >> b);
        if (len >= 63) return rb_make_integer(sc, (int64_t)(shifted & ((UINT64_C(1) << 62) - 1u)), out);
        uint64_t mask = (UINT64_C(1) << (unsigned)len) - 1u;
        return rb_make_integer(sc, (int64_t)(shifted & mask), out);
    }
    int64_t idx = 0;
    RB_TRY(rb_to_integer(sc, args[0], &idx));
    if (argc == 1) {
        if (idx < 0) return rb_make_integer(sc, 0, out);
        if (idx >= 63) return rb_make_integer(sc, n < 0 ? 1 : 0, out);
        return rb_make_integer(sc, (n >> idx) & 1, out);
    }
    int64_t len = 0;
    RB_TRY(rb_to_integer(sc, args[1], &len));
    if (len <= 0) return rb_make_integer(sc, 0, out);
    if (idx < 0) {
        if (len <= -idx) return rb_make_integer(sc, 0, out);
        int64_t shift_left = -idx;
        int64_t rem = len - shift_left;
        if (rem >= 62) rem = 62;
        uint64_t mask = (UINT64_C(1) << (unsigned)rem) - 1u;
        uint64_t bits = ((uint64_t)n & mask);
        if (shift_left >= 62) return rb_make_integer(sc, 0, out);
        return rb_make_integer(sc, (int64_t)(bits << (unsigned)shift_left), out);
    }
    uint64_t shifted = (idx >= 63) ? (n < 0 ? UINT64_MAX : 0u) : (uint64_t)(n >> idx);
    if (len >= 63) return rb_make_integer(sc, (int64_t)(shifted & ((UINT64_C(1) << 62) - 1u)), out);
    uint64_t mask = (UINT64_C(1) << (unsigned)len) - 1u;
    return rb_make_integer(sc, (int64_t)(shifted & mask), out);
}

static rb_status int_bit_length(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t n = 0;
    uint64_t u;
    int bits = 0;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_integer(sc, self, &n));
    u = n < 0 ? ~(uint64_t)n : (uint64_t)n;
    while (u) { u >>= 1; ++bits; }
    return rb_make_integer(sc, bits, out);
}

static rb_status int_abs(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t n = 0;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_integer(sc, self, &n));
    if (n == INT64_MIN) return rb_call(sc, self, "-@", 0, NULL, out);
    return rb_make_integer(sc, n < 0 ? -n : n, out);
}

enum { IP_EVEN, IP_ODD, IP_ZERO, IP_POS, IP_NEG, IP_NONZERO, IP_PRED, IP_SELF, IP_TILDE };

static rb_status int_unary(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t n = 0;
    int op = (int)(uintptr_t)ctx;
    (void)args;
    if (argc != 0) return rb_gem_arity_error(sc);
    if (op == IP_SELF) { *out = self; return RB_OK; }
    RB_TRY(rb_get_integer(sc, self, &n));
    switch (op) {
    case IP_EVEN: return rb_make_bool(sc, (n & 1) == 0, out);
    case IP_ODD:  return rb_make_bool(sc, (n & 1) != 0, out);
    case IP_ZERO: return rb_make_bool(sc, n == 0, out);
    case IP_POS:  return rb_make_bool(sc, n > 0, out);
    case IP_NEG:  return rb_make_bool(sc, n < 0, out);
    case IP_NONZERO:
        if (n == 0) return rb_make_nil(sc, out);
        *out = self;
        return RB_OK;
    case IP_PRED:
        if (n == INT64_MIN) return rb_gem_raise(sc, "RangeError", "integer underflow");
        return rb_make_integer(sc, n - 1, out);
    default: /* IP_TILDE */
        return rb_make_integer(sc, ~n, out);
    }
}

static rb_status int_chr(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t n = 0;
    char buf[4];
    size_t len = 0;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_integer(sc, self, &n));
    if (n < 0 || n > 0x10ffff || (n >= 0xd800 && n <= 0xdfff))
        return rb_gem_raise(sc, "RangeError", "integer out of char range");
    if (n < 0x100) {
        buf[0] = (char)(unsigned char)n;
        len = 1;
    } else if (n < 0x800) {
        buf[0] = (char)(0xc0 | (n >> 6));
        buf[1] = (char)(0x80 | (n & 0x3f));
        len = 2;
    } else if (n < 0x10000) {
        buf[0] = (char)(0xe0 | (n >> 12));
        buf[1] = (char)(0x80 | ((n >> 6) & 0x3f));
        buf[2] = (char)(0x80 | (n & 0x3f));
        len = 3;
    } else {
        buf[0] = (char)(0xf0 | (n >> 18));
        buf[1] = (char)(0x80 | ((n >> 12) & 0x3f));
        buf[2] = (char)(0x80 | ((n >> 6) & 0x3f));
        buf[3] = (char)(0x80 | (n & 0x3f));
        len = 4;
    }
    return rb_make_string(sc, buf, len, out);
}

static uint64_t u64_gcd(uint64_t a, uint64_t b) {
    while (b) { uint64_t t = a % b; a = b; b = t; }
    return a;
}

static rb_status int_gcd_lcm(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t a = 0, b = 0;
    uint64_t ua, ub, g;
    int is_lcm = (int)(uintptr_t)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_integer(sc, self, &a));
    RB_TRY(rb_get_integer(sc, args[0], &b));
    ua = a < 0 ? (uint64_t)(-(a + 1)) + 1u : (uint64_t)a;
    ub = b < 0 ? (uint64_t)(-(b + 1)) + 1u : (uint64_t)b;
    g = u64_gcd(ua, ub);
    if (!is_lcm) return rb_make_integer(sc, (int64_t)g, out);
    if (ua == 0 || ub == 0) return rb_make_integer(sc, 0, out);
    uint64_t q = ua / g;
    if (ub > (uint64_t)INT64_MAX / q) return rb_gem_raise(sc, "RangeError", "lcm overflow");
    return rb_make_integer(sc, (int64_t)(q * ub), out);
}

static rb_status int_to_s(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    int64_t n = 0, base = 10;
    char buf[72];
    size_t pos = sizeof(buf);
    uint64_t u;
    int neg;
    (void)ctx;
    if (argc > 1) return rb_gem_arity_error(sc);
    if (argc == 1) {
        RB_TRY(rb_to_integer(sc, args[0], &base));
        if (base < 2 || base > 36) return rb_gem_raise(sc, "ArgumentError", "invalid radix");
    }
    RB_TRY(rb_get_integer(sc, self, &n));
    neg = n < 0;
    u = neg ? (uint64_t)(-(n + 1)) + 1u : (uint64_t)n;
    if (u == 0) {
        buf[--pos] = '0';
    } else {
        while (u) {
            buf[--pos] = digits[u % (uint64_t)base];
            u /= (uint64_t)base;
        }
        if (neg) buf[--pos] = '-';
    }
    return rb_make_string(sc, buf + pos, sizeof(buf) - pos, out);
}

static rb_status int_digits(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t n = 0, base = 10;
    rb_handle arr, d;
    (void)ctx;
    if (argc > 1) return rb_gem_arity_error(sc);
    if (argc == 1) {
        RB_TRY(rb_to_integer(sc, args[0], &base));
        if (base < 2) return rb_gem_raise(sc, "ArgumentError", "invalid radix");
    }
    RB_TRY(rb_get_integer(sc, self, &n));
    if (n < 0) return rb_gem_raise(sc, "RangeError", "out of range for digits");
    RB_TRY(rb_make_array_cap(sc, 16, &arr));
    if (n == 0) {
        RB_TRY(rb_make_integer(sc, 0, &d));
        RB_TRY(rb_array_push(sc, arr, d));
    } else {
        uint64_t u = (uint64_t)n;
        while (u) {
            RB_TRY(rb_make_integer(sc, (int64_t)(u % (uint64_t)base), &d));
            RB_TRY(rb_array_push(sc, arr, d));
            u /= (uint64_t)base;
        }
    }
    *out = arr;
    return RB_OK;
}

static rb_status int_upto_downto(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                 const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t cur = 0, limit = 0;
    int down = (int)(uintptr_t)ctx;
    int has_blk = 0;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    if (!has_blk) {
        rb_handle sym, eargs[2];
        const char *m = down ? "downto" : "upto";
        RB_TRY(rb_make_symbol(sc, m, strlen(m), &sym));
        eargs[0] = sym; eargs[1] = args[0];
        return rb_call(sc, self, "to_enum", 2, eargs, out);
    }
    RB_TRY(rb_get_integer(sc, self, &cur));
    RB_TRY(rb_to_integer(sc, args[0], &limit));
    while (down ? (cur >= limit) : (cur <= limit)) {
        rb_handle_scope inner;
        rb_handle iv, res;
        rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_make_integer(&inner, cur, &iv);
        if (st == RB_OK) st = rb_yield(&inner, 1, &iv, &res);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        if (down) { if (cur == INT64_MIN) break; --cur; }
        else      { if (cur == INT64_MAX) break; ++cur; }
    }
    *out = self;
    return RB_OK;
}

static rb_status int_step(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t cur = 0, limit = 0, step = 1;
    int has_blk = 0;
    (void)ctx;
    if (argc < 1 || argc > 2) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    if (!has_blk) {
        rb_handle sym, eargs[3];
        RB_TRY(rb_make_symbol(sc, "step", 4, &sym));
        eargs[0] = sym; eargs[1] = args[0];
        if (argc == 2) eargs[2] = args[1];
        return rb_call(sc, self, "to_enum", argc + 1, eargs, out);
    }
    RB_TRY(rb_get_integer(sc, self, &cur));
    RB_TRY(rb_to_integer(sc, args[0], &limit));
    if (argc == 2) RB_TRY(rb_to_integer(sc, args[1], &step));
    if (step == 0) return rb_gem_raise(sc, "ArgumentError", "step can't be 0");
    while (step > 0 ? (cur <= limit) : (cur >= limit)) {
        rb_handle_scope inner;
        rb_handle iv, res;
        rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_make_integer(&inner, cur, &iv);
        if (st == RB_OK) st = rb_yield(&inner, 1, &iv, &res);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        if ((step > 0 && cur > INT64_MAX - step) || (step < 0 && cur < INT64_MIN - step)) break;
        cur += step;
    }
    *out = self;
    return RB_OK;
}

/* ---- Float rounding leaves ---- */

enum { FR_FLOOR, FR_CEIL, FR_ROUND, FR_TRUNC };

static rb_status flt_round_op(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    double x = 0.0, y;
    int64_t ndigits = 0;
    int op = (int)(uintptr_t)ctx;
    if (argc > 1) return rb_gem_arity_error(sc);
    if (argc == 1) RB_TRY(rb_to_integer(sc, args[0], &ndigits));
    RB_TRY(rb_get_float(sc, self, &x));
    if (ndigits == 0) {
        if (isnan(x) || isinf(x)) return rb_gem_raise(sc, "FloatDomainError", "NaN or Infinity");
        switch (op) {
        case FR_FLOOR: y = floor(x); break;
        case FR_CEIL:  y = ceil(x); break;
        case FR_ROUND: y = x >= 0.0 ? floor(x + 0.5) : ceil(x - 0.5); break;
        default:       y = trunc(x); break;
        }
        if (y < (double)INT64_MIN || y >= 9223372036854775808.0)
            return rb_gem_raise(sc, "RangeError", "float out of int64 range");
        return rb_make_integer(sc, (int64_t)y, out);
    }
    if (isnan(x) || isinf(x)) { *out = self; return RB_OK; }
    double scale = pow(10.0, (double)(ndigits > 0 ? ndigits : -ndigits));
    if (ndigits > 0) {
        double scaled = x * scale;
        switch (op) {
        case FR_FLOOR: y = floor(scaled) / scale; break;
        case FR_CEIL:  y = ceil(scaled) / scale; break;
        case FR_ROUND: y = (scaled >= 0.0 ? floor(scaled + 0.5) : ceil(scaled - 0.5)) / scale; break;
        default:       y = trunc(scaled) / scale; break;
        }
        return rb_make_float(sc, y, out);
    } else {
        double scaled = x / scale;
        switch (op) {
        case FR_FLOOR: y = floor(scaled) * scale; break;
        case FR_CEIL:  y = ceil(scaled) * scale; break;
        case FR_ROUND: y = (scaled >= 0.0 ? floor(scaled + 0.5) : ceil(scaled - 0.5)) * scale; break;
        default:       y = trunc(scaled) * scale; break;
        }
        return rb_make_integer(sc, (int64_t)y, out);
    }
}

static rb_status flt_nonzero(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    double x = 0.0;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_float(sc, self, &x));
    if (x == 0.0) return rb_make_nil(sc, out);
    *out = self;
    return RB_OK;
}

/* ---- Core Object & Kernel helpers ---- */

static rb_status obj_freeze(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_freeze(sc, self));
    *out = self;
    return RB_OK;
}

static rb_status obj_nil_p(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    rb_type_tag tag;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_value_type(sc, self, &tag));
    return rb_make_bool(sc, tag == RB_TYPE_NIL, out);
}

static rb_status obj_itself(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    *out = self;
    return RB_OK;
}

static rb_status obj_tap(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle ignored;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_yield(sc, 1, &self, &ignored));
    *out = self;
    return RB_OK;
}

static rb_status obj_is_a(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_type_tag t;
    (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_value_type(sc, args[0], &t));
    if (t != RB_TYPE_CLASS && t != RB_TYPE_MODULE)
        return rb_gem_raise(sc, "TypeError", "class or module required");
    return rb_call(sc, args[0], "===", 1, &self, out);
}

static rb_status obj_instance_of(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                 const rb_handle *args, rb_handle *out, void *ctx) {
    rb_type_tag t;
    rb_handle cls;
    int eq = 0;
    (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_value_type(sc, args[0], &t));
    if (t != RB_TYPE_CLASS && t != RB_TYPE_MODULE)
        return rb_gem_raise(sc, "TypeError", "class or module required");
    RB_TRY(rb_call(sc, self, "class", 0, NULL, &cls));
    RB_TRY(rb_equal_identity(sc, cls, args[0], &eq));
    return rb_make_bool(sc, eq, out);
}

static int parse_int_strict(const char *s, size_t len, int base, int64_t *out) {
    size_t i = 0;
    int neg = 0, any = 0;
    uint64_t acc = 0, limit;
    while (i < len && isspace((unsigned char)s[i])) ++i;
    if (i < len && (s[i] == '+' || s[i] == '-')) { neg = (s[i] == '-'); ++i; }
    if (base == 0) {
        if (i + 1 < len && s[i] == '0') {
            char c = (char)tolower((unsigned char)s[i + 1]);
            if (c == 'x') { base = 16; i += 2; }
            else if (c == 'b') { base = 2; i += 2; }
            else if (c == 'o') { base = 8; i += 2; }
            else if (c == 'd') { base = 10; i += 2; }
            else if (isdigit((unsigned char)s[i + 1]) || s[i + 1] == '_') { base = 8; ++i; }
            else base = 10;
        } else base = 10;
    } else if (i + 1 < len && s[i] == '0') {
        char c = (char)tolower((unsigned char)s[i + 1]);
        if ((base == 16 && c == 'x') || (base == 2 && c == 'b') ||
            (base == 8 && c == 'o') || (base == 10 && c == 'd')) i += 2;
    }
    if (base < 2 || base > 36) return 0;
    limit = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
    for (; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        int d;
        if (c == '_') {
            if (!any || i + 1 >= len || s[i + 1] == '_') return 0;
            continue;
        }
        if (isspace(c)) {
            while (i < len && isspace((unsigned char)s[i])) ++i;
            break;
        }
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
        else return 0;
        if (d >= base) return 0;
        if (acc > (limit - (uint64_t)d) / (uint64_t)base) return -1;
        acc = acc * (uint64_t)base + (uint64_t)d;
        any = 1;
    }
    if (!any || i != len) return 0;
    *out = neg ? (acc == (uint64_t)INT64_MAX + 1u ? INT64_MIN : -(int64_t)acc) : (int64_t)acc;
    return 1;
}

static rb_status kernel_integer(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *ctx) {
    rb_type_tag tag;
    int64_t base = 0, val = 0;
    (void)self; (void)ctx;
    if (argc < 1 || argc > 2) return rb_gem_arity_error(sc);
    if (argc == 2) RB_TRY(rb_to_integer(sc, args[1], &base));
    RB_TRY(rb_value_type(sc, args[0], &tag));
    if (tag == RB_TYPE_INTEGER && argc == 1) { *out = args[0]; return RB_OK; }
    if (tag == RB_TYPE_FLOAT && argc == 1) {
        double d = 0.0;
        RB_TRY(rb_get_float(sc, args[0], &d));
        if (isnan(d) || isinf(d)) return rb_gem_raise(sc, "FloatDomainError", "NaN or Infinity");
        return rb_make_integer(sc, (int64_t)d, out);
    }
    if (tag == RB_TYPE_STRING) {
        const char *p; size_t len;
        RB_TRY(rb_string_view(sc, args[0], &p, &len));
        int ok = parse_int_strict(p, len, (int)base, &val);
        if (ok < 0) return rb_gem_raise(sc, "RangeError", "integer out of range");
        if (!ok) return rb_gem_raise(sc, "ArgumentError", "invalid value for Integer()");
        return rb_make_integer(sc, val, out);
    }
    if (argc == 2) return rb_gem_raise(sc, "ArgumentError", "base specified for non string value");
    RB_TRY(rb_to_integer(sc, args[0], &val));
    return rb_make_integer(sc, val, out);
}

static rb_status kernel_float(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    rb_type_tag tag;
    (void)self; (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_value_type(sc, args[0], &tag));
    if (tag == RB_TYPE_FLOAT) { *out = args[0]; return RB_OK; }
    if (tag == RB_TYPE_INTEGER) {
        int64_t n = 0;
        RB_TRY(rb_get_integer(sc, args[0], &n));
        return rb_make_float(sc, (double)n, out);
    }
    if (tag == RB_TYPE_STRING) {
        const char *p; size_t len;
        char buf[128];
        size_t j = 0;
        RB_TRY(rb_string_view(sc, args[0], &p, &len));
        for (size_t i = 0; i < len && j + 1 < sizeof(buf); ++i)
            if (p[i] != '_') buf[j++] = p[i];
        buf[j] = '\0';
        char *end = NULL;
        errno = 0;
        double d = strtod(buf, &end);
        while (end && *end && isspace((unsigned char)*end)) ++end;
        if (!end || end == buf || *end != '\0' || errno == ERANGE)
            return rb_gem_raise(sc, "ArgumentError", "invalid value for Float()");
        return rb_make_float(sc, d, out);
    }
    return rb_call(sc, args[0], "to_f", 0, NULL, out);
}

static rb_status kernel_string(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    (void)self; (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    return rb_call(sc, args[0], "to_s", 0, NULL, out);
}

static rb_status kernel_array(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    rb_type_tag tag;
    (void)self; (void)ctx;
    if (argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_value_type(sc, args[0], &tag));
    if (tag == RB_TYPE_ARRAY) { *out = args[0]; return RB_OK; }
    if (tag == RB_TYPE_NIL) return rb_make_array(sc, 0, NULL, out);
    rb_handle sym, has_h; int has = 0;
    RB_TRY(rb_make_symbol(sc, "to_a", 4, &sym));
    RB_TRY(rb_call(sc, args[0], "respond_to?", 1, &sym, &has_h));
    RB_TRY(rb_is_truthy(sc, has_h, &has));
    if (has) return rb_call(sc, args[0], "to_a", 0, NULL, out);
    return rb_make_array(sc, 1, args, out);
}

static rb_status float_power(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    double x=0,y=0;
    (void)ctx;
    if (argc!=1) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_float(sc,self,&x));
    RB_TRY(rb_get_number(sc,args[0],&y));
    return rb_make_float(sc,pow(x,y),out);
}

rb_status rb_gem_numeric_init(rb_handle_scope *sc) {
    rb_handle integer, flt, obj;
    RB_TRY(rb_get_constant(sc, NULL, "Integer", &integer));
    RB_TRY(rb_get_constant(sc, NULL, "Float", &flt));
    RB_TRY(rb_get_constant(sc, NULL, "Object", &obj));

    static rb_leaf_primitive bit_ref = {int_bit_value};
    RB_TRY(rb_define_primitive(sc, integer, "[]", int_bit_ref, &bit_ref, 1, 2, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "bit_length", int_bit_length, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "abs", int_abs, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "magnitude", int_abs, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "even?", int_unary, (void *)(uintptr_t)IP_EVEN, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "odd?", int_unary, (void *)(uintptr_t)IP_ODD, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "zero?", int_unary, (void *)(uintptr_t)IP_ZERO, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "positive?", int_unary, (void *)(uintptr_t)IP_POS, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "negative?", int_unary, (void *)(uintptr_t)IP_NEG, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "nonzero?", int_unary, (void *)(uintptr_t)IP_NONZERO, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "pred", int_unary, (void *)(uintptr_t)IP_PRED, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "to_i", int_unary, (void *)(uintptr_t)IP_SELF, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "to_int", int_unary, (void *)(uintptr_t)IP_SELF, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "ord", int_unary, (void *)(uintptr_t)IP_SELF, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "~", int_unary, (void *)(uintptr_t)IP_TILDE, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "chr", int_chr, NULL, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "gcd", int_gcd_lcm, (void *)(uintptr_t)0, 1, 1, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "lcm", int_gcd_lcm, (void *)(uintptr_t)1, 1, 1, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "to_s", int_to_s, NULL, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    RB_TRY(rb_define_leaf_method(sc, integer, "digits", int_digits, NULL, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_method(sc, integer, "upto", int_upto_downto, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, integer, "downto", int_upto_downto, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, integer, "step", int_step, NULL));

    RB_TRY(rb_define_method(sc,flt,"**",float_power,NULL));
    RB_TRY(rb_define_leaf_method(sc, flt, "floor", flt_round_op, (void *)(uintptr_t)FR_FLOOR, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, flt, "ceil", flt_round_op, (void *)(uintptr_t)FR_CEIL, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, flt, "round", flt_round_op, (void *)(uintptr_t)FR_ROUND, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, flt, "truncate", flt_round_op, (void *)(uintptr_t)FR_TRUNC, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, flt, "nonzero?", flt_nonzero, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));

    RB_TRY(rb_define_leaf_method(sc, obj, "freeze", obj_freeze, NULL, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, obj, "nil?", obj_nil_p, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, obj, "itself", obj_itself, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_method(sc, obj, "tap", obj_tap, NULL));
    RB_TRY(rb_define_method(sc, obj, "is_a?", obj_is_a, NULL));
    RB_TRY(rb_define_method(sc, obj, "kind_of?", obj_is_a, NULL));
    RB_TRY(rb_define_method(sc, obj, "instance_of?", obj_instance_of, NULL));
    RB_TRY(rb_define_method(sc, obj, "Integer", kernel_integer, NULL));
    RB_TRY(rb_define_method(sc, obj, "Float", kernel_float, NULL));
    RB_TRY(rb_define_method(sc, obj, "String", kernel_string, NULL));
    return rb_define_method(sc, obj, "Array", kernel_array, NULL);
}
