/* Demand-loaded StringIO gem (`require "stringio"`). Pure ruby_core.h API. */
#include <ruby_core.h>
#include <stdlib.h>
#include <string.h>

#define TRY(expr) do { rb_status st_ = (expr); if (st_ != RB_OK) return st_; } while (0)

static rb_status raise_err(rb_handle_scope *sc, const char *name, const char *msg) {
    rb_handle cls;
    TRY(rb_get_constant(sc, NULL, name, &cls));
    return rb_raise(sc, cls, msg);
}

typedef struct rb_sio {
    size_t pos;
    int closed;
} rb_sio;

static void sio_release(void *p) { free(p); }
static const rb_data_type sio_type = { sio_release, NULL };

static rb_status sio_get(rb_handle_scope *sc, rb_handle self, rb_sio **out_sio, rb_handle *out_str, int require_open) {
    void *ptr = NULL;
    TRY(rb_get_data(sc, self, &sio_type, &ptr, out_str));
    rb_sio *sio = (rb_sio *)ptr;
    if (require_open && (!sio || sio->closed)) return raise_err(sc, "IOError", "closed stream");
    *out_sio = sio;
    return RB_OK;
}

static rb_status sio_new(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    int open_blk = (int)(uintptr_t)ctx;
    int has_blk = 0;
    rb_handle str;
    if (argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    if (argc >= 1) TRY(rb_to_string(sc, args[0], &str));
    else TRY(rb_make_string(sc, "", 0, &str));
    rb_sio *sio = (rb_sio *)calloc(1, sizeof(*sio));
    if (!sio) return RB_OOM;
    rb_handle obj;
    rb_status st = rb_wrap_data(sc, self, &sio_type, sio, &str, &obj);
    if (st != RB_OK) { free(sio); return st; }
    if (open_blk && has_blk) {
        st = rb_yield(sc, 1, &obj, out);
        sio->closed = 1;
        return st;
    }
    *out = obj;
    return RB_OK;
}

static rb_status sio_string(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    rb_sio *sio = NULL;
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    return sio_get(sc, self, &sio, out, 0);
}

static rb_status sio_read(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_sio *sio = NULL; rb_handle str;
    const char *p; size_t len; int64_t want = -1;
    (void)ctx;
    if (argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(sio_get(sc, self, &sio, &str, 1));
    if (argc >= 1) {
        rb_type_tag t; TRY(rb_value_type(sc, args[0], &t));
        if (t != RB_TYPE_NIL) {
            TRY(rb_to_integer(sc, args[0], &want));
            if (want < 0) return raise_err(sc, "ArgumentError", "negative length");
        }
    }
    TRY(rb_string_view(sc, str, &p, &len));
    if (want == 0) return rb_make_string(sc, "", 0, out);
    if (sio->pos >= len) {
        if (want >= 0) return rb_make_nil(sc, out);
        return rb_make_string(sc, "", 0, out);
    }
    size_t avail = len - sio->pos;
    size_t take = (want >= 0 && (uint64_t)want < avail) ? (size_t)want : avail;
    rb_status st = rb_make_string(sc, p + sio->pos, take, out);
    if (st == RB_OK) sio->pos += take;
    return st;
}

static rb_status sio_write(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    rb_sio *sio = NULL; rb_handle str;
    int lshift = (int)(uintptr_t)ctx;
    size_t total = 0;
    if (lshift && argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(sio_get(sc, self, &sio, &str, 1));
    for (uint32_t i = 0; i < argc; ++i) {
        rb_type_tag t; rb_handle s; const char *dp; size_t dlen, cur_len;
        TRY(rb_value_type(sc, args[i], &t));
        if (t == RB_TYPE_STRING) s = args[i];
        else TRY(rb_call(sc, args[i], "to_s", 0, NULL, &s));
        TRY(rb_string_view(sc, s, &dp, &dlen));
        TRY(rb_string_view(sc, str, NULL, &cur_len));
        size_t end = sio->pos + dlen;
        if (sio->pos == cur_len) {
            TRY(rb_string_append(sc, str, dp, dlen));
        } else {
            char *dst = NULL;
            size_t new_len = end > cur_len ? end : cur_len;
            TRY(rb_string_resize(sc, str, new_len, &dst));
            if (sio->pos > cur_len) memset(dst + cur_len, 0, sio->pos - cur_len);
            TRY(rb_string_view(sc, s, &dp, &dlen));
            if (dlen) memcpy(dst + sio->pos, dp, dlen);
        }
        sio->pos = end;
        total += dlen;
    }
    if (lshift) { *out = self; return RB_OK; }
    return rb_make_integer(sc, (int64_t)total, out);
}

static rb_status sio_puts(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle nl, ignored;
    (void)ctx;
    TRY(rb_make_string(sc, "\n", 1, &nl));
    if (argc == 0) { TRY(sio_write(sc, self, 1, &nl, &ignored, NULL)); return rb_make_nil(sc, out); }
    for (uint32_t i = 0; i < argc; ++i) {
        rb_type_tag t; rb_handle s; const char *p; size_t len;
        TRY(rb_value_type(sc, args[i], &t));
        if (t == RB_TYPE_NIL) { TRY(sio_write(sc, self, 1, &nl, &ignored, NULL)); continue; }
        if (t == RB_TYPE_STRING) s = args[i];
        else TRY(rb_call(sc, args[i], "to_s", 0, NULL, &s));
        TRY(rb_string_view(sc, s, &p, &len));
        if (len) TRY(sio_write(sc, self, 1, &s, &ignored, NULL));
        if (!len || p[len - 1] != '\n') TRY(sio_write(sc, self, 1, &nl, &ignored, NULL));
    }
    return rb_make_nil(sc, out);
}

static rb_status sio_gets(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_sio *sio = NULL; rb_handle str;
    const char *p, *sep = "\n"; size_t len, slen = 1;
    int raise_eof = (int)(uintptr_t)ctx;
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(sio_get(sc, self, &sio, &str, 1));
    if (argc == 1) TRY(rb_string_view(sc, args[0], &sep, &slen));
    TRY(rb_string_view(sc, str, &p, &len));
    if (sio->pos >= len) {
        if (raise_eof) return raise_err(sc, "EOFError", "end of file reached");
        return rb_make_nil(sc, out);
    }
    const char *hit = slen ? memchr(p + sio->pos, (unsigned char)sep[0], len - sio->pos) : NULL;
    size_t end = hit ? (size_t)(hit - p) + 1u : len;
    rb_status st = rb_make_string(sc, p + sio->pos, end - sio->pos, out);
    if (st == RB_OK) sio->pos = end;
    return st;
}

static rb_status sio_attr(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_sio *sio = NULL; rb_handle str;
    int op = (int)(uintptr_t)ctx; /* 0=pos,1=pos=,2=rewind,3=eof?,4=size,5=close,6=closed?,7=truncate,8=getbyte */
    if ((op == 1 || op == 7) ? (argc != 1) : (argc != 0))
        return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(sio_get(sc, self, &sio, &str, op != 5 && op != 6));
    size_t len = 0;
    const char *p = NULL;
    if (op != 5 && op != 6) TRY(rb_string_view(sc, str, &p, &len));
    switch (op) {
    case 0: return rb_make_integer(sc, (int64_t)sio->pos, out);
    case 1: {
        int64_t v = 0; TRY(rb_to_integer(sc, args[0], &v));
        if (v < 0) return raise_err(sc, "ArgumentError", "negative position");
        sio->pos = (size_t)v;
        return rb_make_integer(sc, v, out);
    }
    case 2: sio->pos = 0; return rb_make_integer(sc, 0, out);
    case 3: return rb_make_bool(sc, sio->pos >= len, out);
    case 4: return rb_make_integer(sc, (int64_t)len, out);
    case 5: sio->closed = 1; return rb_make_nil(sc, out);
    case 6: return rb_make_bool(sc, sio->closed != 0, out);
    case 7: {
        int64_t v = 0; TRY(rb_to_integer(sc, args[0], &v));
        if (v < 0) return raise_err(sc, "ArgumentError", "negative length");
        TRY(rb_string_resize(sc, str, (size_t)v, NULL));
        return rb_make_integer(sc, v, out);
    }
    default:
        if (sio->pos >= len) return rb_make_nil(sc, out);
        return rb_make_integer(sc, (unsigned char)p[sio->pos++], out);
    }
}

rb_status rb_gem_stringio_init(rb_handle_scope *sc) {
    rb_handle cls;
    TRY(rb_define_class(sc, NULL, "StringIO", NULL, &cls));
    TRY(rb_define_singleton_method(sc, cls, "new", sio_new, (void *)(uintptr_t)0));
    TRY(rb_define_singleton_method(sc, cls, "open", sio_new, (void *)(uintptr_t)1));
    TRY(rb_define_leaf_method(sc, cls, "string", sio_string, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_method(sc, cls, "read", sio_read, NULL));
    TRY(rb_define_method(sc, cls, "write", sio_write, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, cls, "<<", sio_write, (void *)(uintptr_t)1));
    TRY(rb_define_method(sc, cls, "puts", sio_puts, NULL));
    TRY(rb_define_method(sc, cls, "gets", sio_gets, (void *)(uintptr_t)0));
    TRY(rb_define_method(sc, cls, "readline", sio_gets, (void *)(uintptr_t)1));
    TRY(rb_define_leaf_method(sc, cls, "pos", sio_attr, (void *)(uintptr_t)0, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, cls, "tell", sio_attr, (void *)(uintptr_t)0, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, cls, "pos=", sio_attr, (void *)(uintptr_t)1, 1, 1, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, cls, "rewind", sio_attr, (void *)(uintptr_t)2, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, cls, "eof", sio_attr, (void *)(uintptr_t)3, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, cls, "eof?", sio_attr, (void *)(uintptr_t)3, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, cls, "size", sio_attr, (void *)(uintptr_t)4, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, cls, "length", sio_attr, (void *)(uintptr_t)4, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, cls, "close", sio_attr, (void *)(uintptr_t)5, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    TRY(rb_define_leaf_method(sc, cls, "closed?", sio_attr, (void *)(uintptr_t)6, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, cls, "truncate", sio_attr, (void *)(uintptr_t)7, 1, 1, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, cls, "getbyte", sio_attr, (void *)(uintptr_t)8, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    return RB_OK;
}
