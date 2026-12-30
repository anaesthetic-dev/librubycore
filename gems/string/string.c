/* Standard String gem. Uses only the public opaque ruby_core.h C API.
 * Preserves Core hot primitives (+, ==, ===, bytesize, empty?, <=>, to_s, hash, eql?). */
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

static const char *memfind(const char *hay, size_t hlen, const char *ndl, size_t nlen) {
    if (nlen == 0) return hay;
    if (nlen > hlen) return NULL;
    const char *p = hay, *end = hay + (hlen - nlen);
    unsigned char first = (unsigned char)ndl[0];
    while (p <= end) {
        const char *hit = memchr(p, first, (size_t)(end - p) + 1u);
        if (!hit) return NULL;
        if (nlen == 1 || memcmp(hit + 1, ndl + 1, nlen - 1u) == 0) return hit;
        p = hit + 1;
    }
    return NULL;
}

static const char *memrfind(const char *hay, size_t hlen, const char *ndl, size_t nlen, size_t max_pos) {
    if (nlen > hlen) return NULL;
    if (max_pos > hlen - nlen) max_pos = hlen - nlen;
    if (nlen == 0) return hay + max_pos;
    for (size_t i = max_pos + 1u; i-- > 0; ) {
        if (hay[i] == ndl[0] && (nlen == 1 || memcmp(hay + i + 1, ndl + 1, nlen - 1u) == 0))
            return hay + i;
    }
    return NULL;
}

/* ---- Fast leaves ---- */

static rb_status str_getbyte(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len; int64_t idx = 0;
    (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    TRY(rb_to_integer(sc, args[0], &idx));
    if (idx < 0) idx += (int64_t)len;
    if (idx < 0 || (uint64_t)idx >= len) return rb_make_nil(sc, out);
    return rb_make_integer(sc, (unsigned char)p[idx], out);
}

static rb_status str_setbyte(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len; int64_t idx = 0, val = 0;
    (void)ctx;
    if (argc != 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    TRY(rb_to_integer(sc, args[0], &idx));
    TRY(rb_to_integer(sc, args[1], &val));
    if (idx < 0) idx += (int64_t)len;
    if (idx < 0 || (uint64_t)idx >= len) return raise_err(sc, "IndexError", "index out of string");
    TRY(rb_string_set_byte(sc, self, (size_t)idx, (unsigned char)(val & 0xff)));
    return rb_make_integer(sc, val, out);
}

static rb_status str_ord(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len;
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    if (len == 0) return raise_err(sc, "ArgumentError", "empty string");
    unsigned char b0 = (unsigned char)p[0];
    if (b0 < 0x80) return rb_make_integer(sc, b0, out);
    if ((b0 & 0xe0) == 0xc0 && len >= 2 && ((unsigned char)p[1] & 0xc0) == 0x80)
        return rb_make_integer(sc, ((b0 & 0x1f) << 6) | ((unsigned char)p[1] & 0x3f), out);
    if ((b0 & 0xf0) == 0xe0 && len >= 3 && ((unsigned char)p[1] & 0xc0) == 0x80 && ((unsigned char)p[2] & 0xc0) == 0x80)
        return rb_make_integer(sc, ((b0 & 0x0f) << 12) | (((unsigned char)p[1] & 0x3f) << 6) | ((unsigned char)p[2] & 0x3f), out);
    if ((b0 & 0xf8) == 0xf0 && len >= 4 && ((unsigned char)p[1] & 0xc0) == 0x80 && ((unsigned char)p[2] & 0xc0) == 0x80 && ((unsigned char)p[3] & 0xc0) == 0x80)
        return rb_make_integer(sc, ((b0 & 0x07) << 18) | (((unsigned char)p[1] & 0x3f) << 12) | (((unsigned char)p[2] & 0x3f) << 6) | ((unsigned char)p[3] & 0x3f), out);
    return rb_make_integer(sc, b0, out);
}

static rb_status str_length(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len, count = 0;
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    for (size_t i = 0; i < len; ++i) {
        if (((unsigned char)p[i] & 0xc0) != 0x80) ++count;
    }
    return rb_make_integer(sc, (int64_t)count, out);
}

static rb_status str_ascii_only(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len;
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    for (size_t i = 0; i < len; ++i)
        if ((unsigned char)p[i] >= 0x80) return rb_make_bool(sc, 0, out);
    return rb_make_bool(sc, 1, out);
}

static int resolve_slice_range(rb_handle_scope *sc, rb_handle rgh, size_t total,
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

static rb_status str_byteslice(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len, s0 = 0, slen = 0;
    rb_type_tag t0;
    (void)ctx;
    if (argc < 1 || argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    TRY(rb_value_type(sc, args[0], &t0));
    if (argc == 1 && t0 == RB_TYPE_RANGE) {
        int r = resolve_slice_range(sc, args[0], len, &s0, &slen);
        if (r < 0) return RB_EXCEPTION;
        if (r == 0) return rb_make_nil(sc, out);
        TRY(rb_string_view(sc, self, &p, &len));
        return rb_make_string(sc, p + s0, slen, out);
    }
    if (argc == 1 && t0 == RB_TYPE_STRING) {
        const char *q; size_t qlen;
        TRY(rb_string_view(sc, args[0], &q, &qlen));
        if (!memfind(p, len, q, qlen)) return rb_make_nil(sc, out);
        return rb_make_string(sc, q, qlen, out);
    }
    int64_t start = 0, cnt = 1;
    TRY(rb_to_integer(sc, args[0], &start));
    if (argc == 2) TRY(rb_to_integer(sc, args[1], &cnt));
    TRY(rb_string_view(sc, self, &p, &len));
    if (start < 0) start += (int64_t)len;
    if (argc == 1) {
        if (start < 0 || (uint64_t)start >= len) return rb_make_nil(sc, out);
        return rb_make_string(sc, p + start, 1, out);
    }
    if (cnt < 0 || start < 0 || (uint64_t)start > len) return rb_make_nil(sc, out);
    s0 = (size_t)start;
    slen = (uint64_t)cnt > len - s0 ? len - s0 : (size_t)cnt;
    return rb_make_string(sc, p + s0, slen, out);
}

static rb_status str_include(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p, *q; size_t len, qlen;
    (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    TRY(rb_string_view(sc, args[0], &q, &qlen));
    return rb_make_bool(sc, memfind(p, len, q, qlen) != NULL, out);
}

static rb_status str_start_end_with(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                    const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len;
    int is_end = (int)(uintptr_t)ctx;
    TRY(rb_string_view(sc, self, &p, &len));
    for (uint32_t i = 0; i < argc; ++i) {
        const char *q; size_t qlen;
        TRY(rb_string_view(sc, args[i], &q, &qlen));
        if (qlen <= len && memcmp(is_end ? (p + len - qlen) : p, q, qlen) == 0)
            return rb_make_bool(sc, 1, out);
    }
    return rb_make_bool(sc, 0, out);
}

static rb_status str_index(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p, *q, *hit; size_t len, qlen;
    int rev = (int)(uintptr_t)ctx;
    int64_t off;
    if (argc < 1 || argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    TRY(rb_string_view(sc, args[0], &q, &qlen));
    off = rev ? (int64_t)len : 0;
    if (argc == 2) {
        TRY(rb_to_integer(sc, args[1], &off));
        if (off < 0) off += (int64_t)len;
    }
    if (off < 0) return rb_make_nil(sc, out);
    if (!rev) {
        if ((uint64_t)off > len) return rb_make_nil(sc, out);
        hit = memfind(p + off, len - (size_t)off, q, qlen);
    } else {
        hit = memrfind(p, len, q, qlen, (uint64_t)off > len ? len : (size_t)off);
    }
    if (!hit) return rb_make_nil(sc, out);
    return rb_make_integer(sc, (int64_t)(hit - p), out);
}

static rb_status str_casecmp(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p, *q; size_t plen, qlen;
    int pred = (int)(uintptr_t)ctx;
    rb_type_tag tag;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_value_type(sc, args[0], &tag));
    if (tag != RB_TYPE_STRING) return rb_make_nil(sc, out);
    TRY(rb_string_view(sc, self, &p, &plen));
    TRY(rb_string_view(sc, args[0], &q, &qlen));
    size_t n = plen < qlen ? plen : qlen;
    for (size_t i = 0; i < n; ++i) {
        int a = tolower((unsigned char)p[i]), b = tolower((unsigned char)q[i]);
        if (a != b) return pred ? rb_make_bool(sc, 0, out) : rb_make_integer(sc, a < b ? -1 : 1, out);
    }
    if (plen != qlen) return pred ? rb_make_bool(sc, 0, out) : rb_make_integer(sc, plen < qlen ? -1 : 1, out);
    return pred ? rb_make_bool(sc, 1, out) : rb_make_integer(sc, 0, out);
}

static rb_status str_dup(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len;
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    return rb_make_string(sc, p, len, out);
}

static rb_status str_mul(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len; int64_t times = 0;
    char *dst = NULL;
    (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_to_integer(sc, args[0], &times));
    if (times < 0) return raise_err(sc, "ArgumentError", "negative argument");
    TRY(rb_string_view(sc, self, &p, &len));
    if (times == 0 || len == 0) return rb_make_string(sc, "", 0, out);
    if ((uint64_t)times > (uint64_t)UINT32_MAX / len) return RB_LIMIT;
    size_t total = (size_t)times * len;
    TRY(rb_make_string_uninit(sc, total, &dst, out));
    TRY(rb_string_view(sc, self, &p, &len));
    if (len == 1) {
        memset(dst, (unsigned char)p[0], total);
    } else {
        for (size_t off = 0; off < total; off += len) memcpy(dst + off, p, len);
    }
    return RB_OK;
}

static rb_status str_append_one(rb_handle_scope *sc, rb_handle self, rb_handle arg) {
    rb_type_tag tag;
    TRY(rb_value_type(sc, arg, &tag));
    if (tag == RB_TYPE_INTEGER) {
        int64_t cp = 0;
        TRY(rb_get_integer(sc, arg, &cp));
        if (cp < 0 || cp > 0x10ffff) return raise_err(sc, "RangeError", "codepoint out of range");
        char b = (char)(unsigned char)cp;
        if (cp < 0x100) return rb_string_append(sc, self, &b, 1);
        rb_handle ch; const char *p; size_t len;
        TRY(rb_call(sc, arg, "chr", 0, NULL, &ch));
        TRY(rb_string_view(sc, ch, &p, &len));
        return rb_string_append(sc, self, p, len);
    }
    rb_handle sarg;
    TRY(rb_to_string(sc, arg, &sarg));
    int same = 0;
    TRY(rb_equal_identity(sc, self, sarg, &same));
    if (same) {
        const char *p; size_t len;
        TRY(rb_string_view(sc, self, &p, &len));
        rb_handle copy;
        TRY(rb_make_string(sc, p, len, &copy));
        TRY(rb_string_view(sc, copy, &p, &len));
        return rb_string_append(sc, self, p, len);
    }
    const char *p; size_t len;
    TRY(rb_string_view(sc, sarg, &p, &len));
    return rb_string_append(sc, self, p, len);
}

static rb_status str_lshift(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(str_append_one(sc, self, args[0]));
    *out = self;
    return RB_OK;
}

static rb_status str_concat(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    (void)ctx;
    for (uint32_t i = 0; i < argc; ++i) TRY(str_append_one(sc, self, args[i]));
    *out = self;
    return RB_OK;
}

enum { SC_UP, SC_DOWN, SC_CAP, SC_SWAP, SC_REV };

static rb_status str_transform(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    int spec = (int)(uintptr_t)ctx;
    int bang = (spec & 16) != 0;
    int op = spec & 15;
    const char *p; size_t len;
    char *dst = NULL;
    int changed = 0;
    (void)args;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    if (bang) {
        TRY(rb_string_resize(sc, self, len, &dst));
        p = dst;
    } else {
        TRY(rb_make_string_uninit(sc, len, &dst, out));
        TRY(rb_string_view(sc, self, &p, &len));
    }
    if (op == SC_REV) {
        for (size_t i = 0; i < len / 2; ++i) {
            char a = p[i], b = p[len - 1 - i];
            dst[i] = b; dst[len - 1 - i] = a;
            if (a != b) changed = 1;
        }
        if (len & 1u) dst[len / 2] = p[len / 2];
        if (bang) { *out = self; return RB_OK; }
        return RB_OK;
    }
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)p[i], n = c;
        if (op == SC_UP) { if (c >= 'a' && c <= 'z') n = (unsigned char)(c - 32); }
        else if (op == SC_DOWN) { if (c >= 'A' && c <= 'Z') n = (unsigned char)(c + 32); }
        else if (op == SC_CAP) {
            if (i == 0) { if (c >= 'a' && c <= 'z') n = (unsigned char)(c - 32); }
            else { if (c >= 'A' && c <= 'Z') n = (unsigned char)(c + 32); }
        } else {
            if (c >= 'a' && c <= 'z') n = (unsigned char)(c - 32);
            else if (c >= 'A' && c <= 'Z') n = (unsigned char)(c + 32);
        }
        if (n != c) changed = 1;
        dst[i] = (char)n;
    }
    if (bang) {
        if (!changed) return rb_make_nil(sc, out);
        *out = self;
    }
    return RB_OK;
}

static int is_strip_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == '\0';
}

enum { ST_BOTH = 3, ST_LEFT = 1, ST_RIGHT = 2 };

static rb_status str_strip(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    int spec = (int)(uintptr_t)ctx;
    int bang = (spec & 16) != 0, mode = spec & 3;
    const char *p; size_t len, a = 0, b;
    (void)args;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    b = len;
    if (mode & ST_LEFT)  while (a < b && is_strip_ws((unsigned char)p[a]) && p[a] != '\0') ++a;
    if (mode & ST_RIGHT) while (b > a && is_strip_ws((unsigned char)p[b - 1])) --b;
    if (bang) {
        char *dst;
        TRY(rb_string_resize(sc, self, len, &dst));
        if (a == 0 && b == len) return rb_make_nil(sc, out);
        if (b > a && a > 0) memmove(dst, dst + a, b - a);
        TRY(rb_string_resize(sc, self, b - a, NULL));
        *out = self;
        return RB_OK;
    }
    return rb_make_string(sc, p + a, b - a, out);
}

static rb_status str_chomp(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    int bang = (int)(uintptr_t)ctx;
    const char *p; size_t len, nlen;
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    nlen = len;
    if (argc == 0) {
        if (nlen > 0 && p[nlen - 1] == '\n') {
            --nlen;
            if (nlen > 0 && p[nlen - 1] == '\r') --nlen;
        } else if (nlen > 0 && p[nlen - 1] == '\r') {
            --nlen;
        }
    } else {
        rb_type_tag tag;
        TRY(rb_value_type(sc, args[0], &tag));
        if (tag != RB_TYPE_NIL) {
            const char *sep; size_t slen;
            TRY(rb_string_view(sc, args[0], &sep, &slen));
            if (slen == 0) {
                while (nlen > 0 && p[nlen - 1] == '\n') {
                    --nlen;
                    if (nlen > 0 && p[nlen - 1] == '\r') --nlen;
                }
            } else if (slen == 1 && sep[0] == '\n') {
                if (nlen > 0 && p[nlen - 1] == '\n') {
                    --nlen;
                    if (nlen > 0 && p[nlen - 1] == '\r') --nlen;
                } else if (nlen > 0 && p[nlen - 1] == '\r') --nlen;
            } else if (slen <= nlen && memcmp(p + nlen - slen, sep, slen) == 0) {
                nlen -= slen;
            }
        }
    }
    if (bang) {
        TRY(rb_string_resize(sc, self, nlen, NULL));
        if (nlen == len) return rb_make_nil(sc, out);
        *out = self;
        return RB_OK;
    }
    return rb_make_string(sc, p, nlen, out);
}

static rb_status str_chop(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    int bang = (int)(uintptr_t)ctx;
    const char *p; size_t len, nlen;
    (void)args;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    nlen = len;
    if (nlen >= 2 && p[nlen - 2] == '\r' && p[nlen - 1] == '\n') nlen -= 2;
    else if (nlen > 0) --nlen;
    if (bang) {
        TRY(rb_string_resize(sc, self, nlen, NULL));
        if (nlen == len) return rb_make_nil(sc, out);
        *out = self;
        return RB_OK;
    }
    return rb_make_string(sc, p, nlen, out);
}

static rb_status str_to_i(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len, i = 0;
    int64_t base = (int64_t)(uintptr_t)ctx;
    int neg = 0;
    uint64_t acc = 0;
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    if (argc == 1) {
        TRY(rb_to_integer(sc, args[0], &base));
        if (base != 0 && (base < 2 || base > 36))
            return raise_err(sc, "ArgumentError", "invalid radix");
    }
    TRY(rb_string_view(sc, self, &p, &len));
    while (i < len && isspace((unsigned char)p[i])) ++i;
    if (i < len && (p[i] == '+' || p[i] == '-')) { neg = (p[i] == '-'); ++i; }
    if (base == 0) {
        if (i + 1 < len && p[i] == '0') {
            char c = (char)tolower((unsigned char)p[i + 1]);
            if (c == 'x') { base = 16; i += 2; }
            else if (c == 'b') { base = 2; i += 2; }
            else if (c == 'o') { base = 8; i += 2; }
            else if (c == 'd') { base = 10; i += 2; }
            else base = 8;
        } else base = 10;
    } else if (i + 1 < len && p[i] == '0') {
        char c = (char)tolower((unsigned char)p[i + 1]);
        if ((base == 16 && c == 'x') || (base == 2 && c == 'b') ||
            (base == 8 && c == 'o') || (base == 10 && c == 'd')) i += 2;
    }
    int prev_us = 0, any = 0;
    for (; i < len; ++i) {
        unsigned char c = (unsigned char)p[i];
        int d;
        if (c == '_') {
            if (!any || prev_us) break;
            prev_us = 1;
            continue;
        }
        prev_us = 0;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
        else break;
        if (d >= base) break;
        acc = acc * (uint64_t)base + (uint64_t)d;
        any = 1;
    }
    int64_t res = neg ? -(int64_t)acc : (int64_t)acc;
    return rb_make_integer(sc, res, out);
}

static rb_status str_to_f(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len, j = 0;
    char buf[128];
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    for (size_t i = 0; i < len && j + 1 < sizeof(buf); ++i)
        if (p[i] != '_') buf[j++] = p[i];
    buf[j] = '\0';
    return rb_make_float(sc, strtod(buf, NULL), out);
}

static rb_status str_to_sym(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len;
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &len));
    return rb_make_symbol(sc, p, len, out);
}

static rb_status str_del_affix(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p, *q; size_t plen, qlen;
    int is_suffix = (int)(uintptr_t)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &p, &plen));
    TRY(rb_string_view(sc, args[0], &q, &qlen));
    if (qlen > 0 && qlen <= plen) {
        if (!is_suffix && memcmp(p, q, qlen) == 0)
            return rb_make_string(sc, p + qlen, plen - qlen, out);
        if (is_suffix && memcmp(p + plen - qlen, q, qlen) == 0)
            return rb_make_string(sc, p, plen - qlen, out);
    }
    return rb_make_string(sc, p, plen, out);
}

static rb_status str_pad(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p, *pad = " "; size_t plen, padlen = 1;
    int64_t width = 0;
    int mode = (int)(uintptr_t)ctx; /* 0=ljust, 1=rjust, 2=center */
    char *dst = NULL;
    if (argc < 1 || argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_to_integer(sc, args[0], &width));
    if (argc == 2) {
        TRY(rb_string_view(sc, args[1], &pad, &padlen));
        if (padlen == 0) return raise_err(sc, "ArgumentError", "zero width padding");
    }
    TRY(rb_string_view(sc, self, &p, &plen));
    if (width <= 0 || (uint64_t)width <= plen) return rb_make_string(sc, p, plen, out);
    size_t w = (size_t)width, extra = w - plen;
    size_t left = mode == 0 ? 0 : (mode == 1 ? extra : extra / 2);
    size_t right = extra - left;
    TRY(rb_make_string_uninit(sc, w, &dst, out));
    TRY(rb_string_view(sc, self, &p, &plen));
    if (argc == 2) TRY(rb_string_view(sc, args[1], &pad, &padlen));
    for (size_t i = 0; i < left; ++i) dst[i] = pad[i % padlen];
    memcpy(dst + left, p, plen);
    for (size_t i = 0; i < right; ++i) dst[left + plen + i] = pad[i % padlen];
    return RB_OK;
}

/* ---- Full String methods (allocations / blocks / unpack) ---- */

static rb_status str_new(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    (void)self; (void)ctx;
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    if (argc == 0) return rb_make_string(sc, "", 0, out);
    rb_handle s; const char *p; size_t len;
    TRY(rb_to_string(sc, args[0], &s));
    TRY(rb_string_view(sc, s, &p, &len));
    return rb_make_string(sc, p, len, out);
}

static rb_status str_bytes(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len;
    int has_blk = 0, each_mode = (int)(uintptr_t)ctx;
    (void)args;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    if (each_mode && !has_blk) {
        rb_handle sym;
        TRY(rb_make_symbol(sc, "each_byte", 9, &sym));
        return rb_call(sc, self, "to_enum", 1, &sym, out);
    }
    TRY(rb_string_view(sc, self, &p, &len));
    if (has_blk) {
        for (size_t i = 0; i < len; ++i) {
            rb_handle_scope inner;
            rb_handle b, res; rb_status st;
            TRY(rb_string_view(sc, self, &p, &len));
            if (i >= len) break;
            TRY(rb_scope_open(sc->state, &inner));
            st = rb_make_integer(&inner, (unsigned char)p[i], &b);
            if (st == RB_OK) st = rb_yield(&inner, 1, &b, &res);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
        *out = self;
        return RB_OK;
    }
    rb_handle arr;
    TRY(rb_make_array_cap(sc, len, &arr));
    TRY(rb_string_view(sc, self, &p, &len));
    for (size_t i = 0; i < len; ++i) {
        rb_handle_scope inner; rb_handle b; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_make_integer(&inner, (unsigned char)p[i], &b);
        if (st == RB_OK) st = rb_array_push(&inner, arr, b);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        TRY(rb_string_view(sc, self, &p, &len));
    }
    *out = arr;
    return RB_OK;
}

static rb_status str_chars(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len;
    int has_blk = 0, each_mode = (int)(uintptr_t)ctx;
    (void)args;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    if (each_mode && !has_blk) {
        rb_handle sym;
        TRY(rb_make_symbol(sc, "each_char", 9, &sym));
        return rb_call(sc, self, "to_enum", 1, &sym, out);
    }
    rb_handle arr = {0};
    TRY(rb_string_view(sc, self, &p, &len));
    if (!has_blk) TRY(rb_make_array_cap(sc, len, &arr));
    size_t i = 0;
    while (1) {
        TRY(rb_string_view(sc, self, &p, &len));
        if (i >= len) break;
        unsigned char c = (unsigned char)p[i];
        size_t step = 1;
        if (c >= 0xf0 && i + 4 <= len) step = 4;
        else if (c >= 0xe0 && i + 3 <= len) step = 3;
        else if (c >= 0xc0 && i + 2 <= len) step = 2;
        rb_handle_scope inner; rb_handle ch, res; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_make_string(&inner, p + i, step, &ch);
        if (st == RB_OK) st = has_blk ? rb_yield(&inner, 1, &ch, &res) : rb_array_push(&inner, arr, ch);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        i += step;
    }
    *out = has_blk ? self : arr;
    return RB_OK;
}

static rb_status str_lines(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p, *sep = "\n"; size_t len, slen = 1;
    int has_blk = 0, each_mode = (int)(uintptr_t)ctx;
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    if (argc == 1) TRY(rb_string_view(sc, args[0], &sep, &slen));
    if (each_mode && !has_blk) {
        rb_handle sym, eargs[2];
        TRY(rb_make_symbol(sc, "each_line", 9, &sym));
        eargs[0] = sym;
        if (argc == 1) eargs[1] = args[0];
        return rb_call(sc, self, "to_enum", argc + 1, eargs, out);
    }
    rb_handle arr = {0};
    if (!has_blk) TRY(rb_make_array_cap(sc, 8, &arr));
    size_t pos = 0;
    while (1) {
        TRY(rb_string_view(sc, self, &p, &len));
        if (argc == 1) TRY(rb_string_view(sc, args[0], &sep, &slen));
        if (pos >= len) break;
        const char *hit = slen ? memfind(p + pos, len - pos, sep, slen) : NULL;
        size_t end = hit ? (size_t)(hit - p) + slen : len;
        rb_handle_scope inner; rb_handle line, res; rb_status st;
        TRY(rb_scope_open(sc->state, &inner));
        st = rb_make_string(&inner, p + pos, end - pos, &line);
        if (st == RB_OK) st = has_blk ? rb_yield(&inner, 1, &line, &res) : rb_array_push(&inner, arr, line);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        pos = end;
    }
    *out = has_blk ? self : arr;
    return RB_OK;
}

static rb_status str_split(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p, *sep = NULL; size_t len, slen = 0;
    int64_t limit = 0;
    int ws_mode = 1;
    rb_handle arr;
    (void)ctx;
    if (argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    if (argc >= 1) {
        rb_type_tag tag;
        TRY(rb_value_type(sc, args[0], &tag));
        if (tag != RB_TYPE_NIL) {
            TRY(rb_string_view(sc, args[0], &sep, &slen));
            ws_mode = (slen == 1 && sep[0] == ' ');
        }
    }
    if (argc == 2) TRY(rb_to_integer(sc, args[1], &limit));
    TRY(rb_make_array_cap(sc, 8, &arr));
    TRY(rb_string_view(sc, self, &p, &len));
    if (len == 0) { *out = arr; return RB_OK; }
    if (limit == 1) {
        rb_handle item;
        TRY(rb_make_string(sc, p, len, &item));
        TRY(rb_array_push(sc, arr, item));
        *out = arr;
        return RB_OK;
    }
    size_t count = 0;
    if (ws_mode) {
        size_t i = 0;
        while (i < len && isspace((unsigned char)p[i])) ++i;
        while (i < len) {
            if (limit > 0 && count + 1 == (size_t)limit) {
                size_t end = len;
                while (end > i && isspace((unsigned char)p[end - 1])) --end;
                rb_handle item;
                TRY(rb_make_string(sc, p + i, end - i, &item));
                TRY(rb_array_push(sc, arr, item));
                break;
            }
            size_t start = i;
            while (i < len && !isspace((unsigned char)p[i])) ++i;
            rb_handle item;
            TRY(rb_make_string(sc, p + start, i - start, &item));
            TRY(rb_array_push(sc, arr, item));
            ++count;
            TRY(rb_string_view(sc, self, &p, &len));
            while (i < len && isspace((unsigned char)p[i])) ++i;
        }
        *out = arr;
        return RB_OK;
    }
    if (slen == 0) {
        size_t i = 0;
        while (i < len) {
            if (limit > 0 && count + 1 == (size_t)limit) {
                rb_handle item;
                TRY(rb_make_string(sc, p + i, len - i, &item));
                TRY(rb_array_push(sc, arr, item));
                break;
            }
            rb_handle item;
            TRY(rb_make_string(sc, p + i, 1, &item));
            TRY(rb_array_push(sc, arr, item));
            ++count; ++i;
            TRY(rb_string_view(sc, self, &p, &len));
        }
        if (limit < 0) {
            rb_handle empty;
            TRY(rb_make_string(sc, "", 0, &empty));
            TRY(rb_array_push(sc, arr, empty));
        }
        *out = arr;
        return RB_OK;
    }
    size_t pos = 0;
    while (1) {
        TRY(rb_string_view(sc, self, &p, &len));
        TRY(rb_string_view(sc, args[0], &sep, &slen));
        if (limit > 0 && count + 1 == (size_t)limit) {
            rb_handle item;
            TRY(rb_make_string(sc, p + pos, len - pos, &item));
            TRY(rb_array_push(sc, arr, item));
            break;
        }
        const char *hit = memfind(p + pos, len - pos, sep, slen);
        if (!hit) {
            rb_handle item;
            TRY(rb_make_string(sc, p + pos, len - pos, &item));
            TRY(rb_array_push(sc, arr, item));
            break;
        }
        rb_handle item;
        TRY(rb_make_string(sc, p + pos, (size_t)(hit - (p + pos)), &item));
        TRY(rb_array_push(sc, arr, item));
        ++count;
        pos = (size_t)(hit - p) + slen;
    }
    if (limit == 0) {
        size_t alen = 0;
        TRY(rb_array_length(sc, arr, &alen));
        while (alen > 0) {
            rb_handle last; size_t llen = 0;
            TRY(rb_array_get(sc, arr, alen - 1, &last));
            TRY(rb_string_view(sc, last, NULL, &llen));
            if (llen != 0) break;
            --alen;
        }
        TRY(rb_array_resize(sc, arr, alen));
    }
    *out = arr;
    return RB_OK;
}

static rb_status str_sub_gsub(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    int spec = (int)(uintptr_t)ctx;
    int global = (spec & 1) != 0, bang = (spec & 2) != 0;
    int has_blk = 0;
    const char *p, *pat; size_t len, patlen;
    TRY(rb_block_given(sc, &has_blk));
    if (argc != (has_blk ? 1u : 2u))
        return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, args[0], &pat, &patlen));
    rb_handle acc;
    TRY(rb_make_string(sc, "", 0, &acc));
    size_t pos = 0;
    int replaced = 0;
    while (1) {
        TRY(rb_string_view(sc, self, &p, &len));
        TRY(rb_string_view(sc, args[0], &pat, &patlen));
        const char *hit = pos <= len ? memfind(p + pos, len - pos, pat, patlen) : NULL;
        if (!hit) {
            if (pos < len) TRY(rb_string_append(sc, acc, p + pos, len - pos));
            break;
        }
        size_t hpos = (size_t)(hit - p);
        if (hpos > pos) TRY(rb_string_append(sc, acc, p + pos, hpos - pos));
        replaced = 1;
        if (has_blk) {
            rb_handle_scope inner; rb_handle m, rv, rstr; rb_status st;
            const char *rp; size_t rlen;
            TRY(rb_scope_open(sc->state, &inner));
            st = rb_make_string(&inner, hit, patlen, &m);
            if (st == RB_OK) st = rb_yield(&inner, 1, &m, &rv);
            if (st == RB_OK) st = rb_call(&inner, rv, "to_s", 0, NULL, &rstr);
            if (st == RB_OK) st = rb_string_view(&inner, rstr, &rp, &rlen);
            if (st == RB_OK) st = rb_string_append(&inner, acc, rp, rlen);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        } else {
            const char *rp; size_t rlen;
            TRY(rb_string_view(sc, args[1], &rp, &rlen));
            TRY(rb_string_append(sc, acc, rp, rlen));
        }
        pos = hpos + patlen;
        if (patlen == 0) {
            TRY(rb_string_view(sc, self, &p, &len));
            if (pos < len) {
                TRY(rb_string_append(sc, acc, p + pos, 1));
                ++pos;
            } else break;
        }
        if (!global) {
            TRY(rb_string_view(sc, self, &p, &len));
            if (pos < len) TRY(rb_string_append(sc, acc, p + pos, len - pos));
            break;
        }
    }
    if (bang) {
        if (!replaced) {
            /* Still enforce frozen check on bang methods. */
            TRY(rb_string_view(sc, self, &p, &len));
            TRY(rb_string_resize(sc, self, len, NULL));
            return rb_make_nil(sc, out);
        }
        const char *ap; size_t alen; char *dst;
        TRY(rb_string_view(sc, acc, &ap, &alen));
        TRY(rb_string_resize(sc, self, alen, &dst));
        TRY(rb_string_view(sc, acc, &ap, &alen));
        if (alen) memcpy(dst, ap, alen);
        *out = self;
        return RB_OK;
    }
    *out = acc;
    return RB_OK;
}

static rb_status str_tr(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                        const rb_handle *args, rb_handle *out, void *ctx) {
    int bang = (int)(uintptr_t)ctx;
    const char *from, *to, *p; size_t flen, tlen, plen;
    unsigned char map[256];
    int negate = 0;
    if (argc != 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, args[0], &from, &flen));
    TRY(rb_string_view(sc, args[1], &to, &tlen));
    unsigned char fexp[512], texp[512];
    size_t fn = 0, tn = 0, fi = 0;
    if (flen > 1 && from[0] == '^') { negate = 1; fi = 1; }
    for (; fi < flen && fn < sizeof(fexp); ++fi) {
        if (fi + 2 < flen && from[fi + 1] == '-') {
            unsigned char a = (unsigned char)from[fi], b = (unsigned char)from[fi + 2];
            for (int c = a; c <= b && fn < sizeof(fexp); ++c) fexp[fn++] = (unsigned char)c;
            fi += 2;
        } else fexp[fn++] = (unsigned char)from[fi];
    }
    for (size_t ti = 0; ti < tlen && tn < sizeof(texp); ++ti) {
        if (ti + 2 < tlen && to[ti + 1] == '-') {
            unsigned char a = (unsigned char)to[ti], b = (unsigned char)to[ti + 2];
            for (int c = a; c <= b && tn < sizeof(texp); ++c) texp[tn++] = (unsigned char)c;
            ti += 2;
        } else texp[tn++] = (unsigned char)to[ti];
    }
    for (int i = 0; i < 256; ++i) map[i] = (unsigned char)i;
    unsigned char del[256];
    memset(del, 0, sizeof(del));
    if (negate) {
        unsigned char in_f[256];
        memset(in_f, 0, sizeof(in_f));
        for (size_t i = 0; i < fn; ++i) in_f[fexp[i]] = 1;
        for (int i = 0; i < 256; ++i) {
            if (!in_f[i]) {
                if (tn == 0) del[i] = 1;
                else map[i] = texp[tn - 1];
            }
        }
    } else {
        for (size_t i = 0; i < fn; ++i) {
            if (tn == 0) del[fexp[i]] = 1;
            else map[fexp[i]] = texp[i < tn ? i : tn - 1];
        }
    }
    TRY(rb_string_view(sc, self, &p, &plen));
    char *dst = NULL;
    rb_handle res;
    TRY(rb_make_string_uninit(sc, plen, &dst, &res));
    TRY(rb_string_view(sc, self, &p, &plen));
    size_t out_n = 0;
    int changed = 0;
    for (size_t i = 0; i < plen; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (del[c]) { changed = 1; continue; }
        unsigned char m = map[c];
        if (m != c) changed = 1;
        dst[out_n++] = (char)m;
    }
    if (out_n != plen) TRY(rb_string_resize(sc, res, out_n, NULL));
    if (bang) {
        if (!changed) {
            TRY(rb_string_resize(sc, self, plen, NULL));
            return rb_make_nil(sc, out);
        }
        const char *rp; size_t rlen; char *sdst;
        TRY(rb_string_view(sc, res, &rp, &rlen));
        TRY(rb_string_resize(sc, self, rlen, &sdst));
        TRY(rb_string_view(sc, res, &rp, &rlen));
        if (rlen) memcpy(sdst, rp, rlen);
        *out = self;
        return RB_OK;
    }
    *out = res;
    return RB_OK;
}

static rb_status str_unpack(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    const char *src, *fmt; size_t slen, flen, pos = 0, fi = 0;
    int one = (int)(uintptr_t)ctx;
    rb_handle arr;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, self, &src, &slen));
    TRY(rb_string_view(sc, args[0], &fmt, &flen));
    TRY(rb_make_array_cap(sc, one ? 1 : 8, &arr));
    while (fi < flen) {
        char d = fmt[fi++];
        if (isspace((unsigned char)d)) continue;
        size_t count = 1;
        int star = 0;
        if (fi < flen && fmt[fi] == '*') { star = 1; ++fi; }
        else if (fi < flen && isdigit((unsigned char)fmt[fi])) {
            count = 0;
            while (fi < flen && isdigit((unsigned char)fmt[fi]))
                count = count * 10u + (size_t)(fmt[fi++] - '0');
        }
        TRY(rb_string_view(sc, self, &src, &slen));
        if (d == 'x') { pos = (star || count > slen - pos) ? slen : pos + count; continue; }
        if (d == 'X') { pos = count > pos ? 0 : pos - count; continue; }
        if (d == '@') { pos = count > slen ? slen : count; continue; }
        if (d == 'a' || d == 'A' || d == 'Z') {
            size_t avail = slen - pos;
            size_t take = (star || count > avail) ? avail : count;
            size_t kept = take;
            if (d == 'A') {
                while (kept > 0 && (src[pos + kept - 1] == ' ' || src[pos + kept - 1] == '\0')) --kept;
            } else if (d == 'Z') {
                const char *nul = memchr(src + pos, '\0', take);
                if (nul) kept = (size_t)(nul - (src + pos));
            }
            rb_handle item;
            TRY(rb_make_string(sc, src + pos, kept, &item));
            TRY(rb_array_push(sc, arr, item));
            pos += take;
            if (one) break;
            continue;
        }
        if (d == 'H' || d == 'h') {
            static const char hx[] = "0123456789abcdef";
            size_t avail_nib = (slen - pos) * 2u;
            size_t nibs = star ? avail_nib : (count > avail_nib ? avail_nib : count);
            char *dst = NULL; rb_handle item;
            TRY(rb_make_string_uninit(sc, nibs, &dst, &item));
            TRY(rb_string_view(sc, self, &src, &slen));
            for (size_t k = 0; k < nibs; ++k) {
                unsigned char b = (unsigned char)src[pos + k / 2];
                unsigned n = (d == 'H') ? ((k & 1u) ? (b & 15u) : (b >> 4))
                                        : ((k & 1u) ? (b >> 4) : (b & 15u));
                dst[k] = hx[n];
            }
            pos += (nibs + 1u) / 2u;
            TRY(rb_array_push(sc, arr, item));
            if (one) break;
            continue;
        }
        size_t width = (d == 'C' || d == 'c') ? 1 :
                       (d == 'S' || d == 's' || d == 'n' || d == 'v') ? 2 :
                       (d == 'L' || d == 'l' || d == 'N' || d == 'V') ? 4 :
                       (d == 'Q' || d == 'q') ? 8 : 0;
        if (!width) return raise_err(sc, "ArgumentError", "unsupported unpack directive");
        size_t n = star ? (slen - pos) / width : count;
        for (size_t k = 0; k < n; ++k) {
            rb_handle item;
            TRY(rb_string_view(sc, self, &src, &slen));
            if (pos + width > slen) {
                TRY(rb_make_nil(sc, &item));
            } else {
                const unsigned char *u = (const unsigned char *)(src + pos);
                int64_t v = 0;
                if (d == 'C') v = u[0];
                else if (d == 'c') v = (int8_t)u[0];
                else if (d == 'v' || d == 'S') v = (int64_t)((uint16_t)u[0] | ((uint16_t)u[1] << 8));
                else if (d == 's') v = (int16_t)((uint16_t)u[0] | ((uint16_t)u[1] << 8));
                else if (d == 'n') v = (int64_t)(((uint16_t)u[0] << 8) | (uint16_t)u[1]);
                else if (d == 'V' || d == 'L') v = (int64_t)((uint32_t)u[0] | ((uint32_t)u[1] << 8) | ((uint32_t)u[2] << 16) | ((uint32_t)u[3] << 24));
                else if (d == 'l') v = (int32_t)((uint32_t)u[0] | ((uint32_t)u[1] << 8) | ((uint32_t)u[2] << 16) | ((uint32_t)u[3] << 24));
                else if (d == 'N') v = (int64_t)(((uint32_t)u[0] << 24) | ((uint32_t)u[1] << 16) | ((uint32_t)u[2] << 8) | (uint32_t)u[3]);
                else {
                    uint64_t qv = 0;
                    for (int b = 0; b < 8; ++b) qv |= (uint64_t)u[b] << (b * 8);
                    v = (int64_t)qv;
                }
                pos += width;
                TRY(rb_make_integer(sc, v, &item));
            }
            TRY(rb_array_push(sc, arr, item));
            if (one) break;
        }
        if (one) break;
        TRY(rb_string_view(sc, args[0], &fmt, &flen));
    }
    if (one) {
        size_t alen = 0;
        TRY(rb_array_length(sc, arr, &alen));
        if (alen == 0) return rb_make_nil(sc, out);
        return rb_array_get(sc, arr, 0, out);
    }
    *out = arr;
    return RB_OK;
}

rb_status rb_gem_string_init(rb_handle_scope *sc) {
    rb_handle str;
    TRY(rb_get_constant(sc, NULL, "String", &str));

    TRY(rb_define_singleton_method(sc, str, "new", str_new, NULL));
    TRY(rb_define_leaf_method(sc, str, "getbyte", str_getbyte, NULL, 1, 1, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "setbyte", str_setbyte, NULL, 2, 2, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, str, "ord", str_ord, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, str, "length", str_length, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, str, "size", str_length, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, str, "ascii_only?", str_ascii_only, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, str, "byteslice", str_byteslice, NULL, 1, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "slice", str_byteslice, NULL, 1, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "[]", str_byteslice, NULL, 1, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "include?", str_include, NULL, 1, 1, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, str, "start_with?", str_start_end_with, (void *)(uintptr_t)0, 0, 3, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, str, "end_with?", str_start_end_with, (void *)(uintptr_t)1, 0, 3, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, str, "index", str_index, (void *)(uintptr_t)0, 1, 2, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "byteindex", str_index, (void *)(uintptr_t)0, 1, 2, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "rindex", str_index, (void *)(uintptr_t)1, 1, 2, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "casecmp", str_casecmp, (void *)(uintptr_t)0, 1, 1, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "casecmp?", str_casecmp, (void *)(uintptr_t)1, 1, 1, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "dup", str_dup, NULL, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "*", str_mul, NULL, 1, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "<<", str_lshift, NULL, 1, 1, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_method(sc, str, "concat", str_concat, NULL));

    TRY(rb_define_leaf_method(sc, str, "upcase", str_transform, (void *)(uintptr_t)SC_UP, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "upcase!", str_transform, (void *)(uintptr_t)(SC_UP | 16), 0, 0, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "downcase", str_transform, (void *)(uintptr_t)SC_DOWN, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "downcase!", str_transform, (void *)(uintptr_t)(SC_DOWN | 16), 0, 0, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "capitalize", str_transform, (void *)(uintptr_t)SC_CAP, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "capitalize!", str_transform, (void *)(uintptr_t)(SC_CAP | 16), 0, 0, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "swapcase", str_transform, (void *)(uintptr_t)SC_SWAP, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "reverse", str_transform, (void *)(uintptr_t)SC_REV, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "reverse!", str_transform, (void *)(uintptr_t)(SC_REV | 16), 0, 0, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));

    TRY(rb_define_leaf_method(sc, str, "strip", str_strip, (void *)(uintptr_t)ST_BOTH, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "strip!", str_strip, (void *)(uintptr_t)(ST_BOTH | 16), 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "lstrip", str_strip, (void *)(uintptr_t)ST_LEFT, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "lstrip!", str_strip, (void *)(uintptr_t)(ST_LEFT | 16), 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "rstrip", str_strip, (void *)(uintptr_t)ST_RIGHT, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "rstrip!", str_strip, (void *)(uintptr_t)(ST_RIGHT | 16), 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "chomp", str_chomp, (void *)(uintptr_t)0, 0, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "chomp!", str_chomp, (void *)(uintptr_t)1, 0, 1, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "chop", str_chop, (void *)(uintptr_t)0, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "chop!", str_chop, (void *)(uintptr_t)1, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));

    TRY(rb_define_leaf_method(sc, str, "to_i", str_to_i, (void *)(uintptr_t)10, 0, 1, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, str, "hex", str_to_i, (void *)(uintptr_t)16, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, str, "oct", str_to_i, (void *)(uintptr_t)8, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, str, "to_f", str_to_f, NULL, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_FLT_VAL));
    TRY(rb_define_leaf_method(sc, str, "to_sym", str_to_sym, NULL, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "intern", str_to_sym, NULL, 0, 0, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, str, "delete_prefix", str_del_affix, (void *)(uintptr_t)0, 1, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "delete_suffix", str_del_affix, (void *)(uintptr_t)1, 1, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "ljust", str_pad, (void *)(uintptr_t)0, 1, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "rjust", str_pad, (void *)(uintptr_t)1, 1, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "center", str_pad, (void *)(uintptr_t)2, 1, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "tr", str_tr, (void *)(uintptr_t)0, 2, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_method(sc, str, "tr!", str_tr, (void *)(uintptr_t)1, 2, 2, RB_LEAF_MUTATES_SELF | RB_LEAF_MAY_ALLOC, RB_LEAF_RET_ANY_VAL));

    TRY(rb_define_method(sc, str, "bytes", str_bytes, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, str, "each_byte", str_bytes, (void *)(uintptr_t)1));
    TRY(rb_define_method(sc, str, "chars", str_chars, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, str, "each_char", str_chars, (void *)(uintptr_t)1));
    TRY(rb_define_method(sc, str, "lines", str_lines, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, str, "each_line", str_lines, (void *)(uintptr_t)1));
    TRY(rb_define_method(sc, str, "split", str_split, NULL));
    TRY(rb_define_method(sc, str, "sub", str_sub_gsub, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, str, "gsub", str_sub_gsub, (void *)(uintptr_t)1));
    TRY(rb_define_method(sc, str, "sub!", str_sub_gsub, (void *)(uintptr_t)2));
    TRY(rb_define_method(sc, str, "gsub!", str_sub_gsub, (void *)(uintptr_t)3));
    TRY(rb_define_method(sc, str, "unpack", str_unpack, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, str, "unpack1", str_unpack, (void *)(uintptr_t)1));
    return RB_OK;
}
