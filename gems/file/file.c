/* Standard File, FileTest, File::Stat, and Dir gem. Portable POSIX + Win32. */
#if !defined(_WIN32) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#include "../io/rb_io.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#define RB_STAT_T struct _stat64
#define RB_STAT   _stat64
#define RB_FSTAT  _fstat64
#define RB_IS_REG(m) (((m) & _S_IFMT) == _S_IFREG)
#define RB_IS_DIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#define RB_UNLINK _unlink
#define RB_RMDIR  _rmdir
#define RB_CLOSE  _close
#define RB_CHDIR  _chdir
#define RB_GETCWD _getcwd
#define RB_ACCESS _access
#define RB_R_OK 4
#define RB_W_OK 2
#define RB_X_OK 0
#define RB_PATH_CAP 4096
static int is_sep(char c) { return c == '/' || c == '\\'; }
#else
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#define RB_STAT_T struct stat
#define RB_STAT   stat
#define RB_FSTAT  fstat
#define RB_IS_REG(m) S_ISREG(m)
#define RB_IS_DIR(m) S_ISDIR(m)
#define RB_UNLINK unlink
#define RB_RMDIR  rmdir
#define RB_CLOSE  close
#define RB_CHDIR  chdir
#define RB_GETCWD getcwd
#define RB_ACCESS access
#define RB_R_OK R_OK
#define RB_W_OK W_OK
#define RB_X_OK X_OK
#define RB_PATH_CAP 4096
static int is_sep(char c) { return c == '/'; }
#endif

#define TRY(expr) do { rb_status st_ = (expr); if (st_ != RB_OK) return st_; } while (0)

static rb_status raise_err(rb_handle_scope *sc, const char *name, const char *msg) {
    rb_handle cls;
    TRY(rb_get_constant(sc, NULL, name, &cls));
    return rb_raise(sc, cls, msg);
}

static const rb_data_type rb_file_data_type = { rb_io_release_data, &rb_io_data_type };

typedef struct rb_stat_data {
    int64_t size;
    int64_t mtime;
    uint32_t mode;
    int is_file;
    int is_dir;
} rb_stat_data;

static void stat_release(void *p) { free(p); }
static const rb_data_type rb_stat_type = { stat_release, NULL };

static rb_status get_cpath(rb_handle_scope *sc, rb_handle h, char *buf, size_t cap, size_t *out_len) {
    const char *p; size_t len;
    TRY(rb_string_view(sc, h, &p, &len));
    if (len >= cap || memchr(p, 0, len)) return raise_err(sc, "ArgumentError", "invalid path");
    if (len) memcpy(buf, p, len);
    buf[len] = '\0';
    if (out_len) *out_len = len;
    return RB_OK;
}

/* ---- File.open / File.new / File.readlines / File.foreach ---- */

static rb_status file_open(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    int allow_block = (int)(uintptr_t)ctx;
    int has_blk = 0;
    char path[RB_PATH_CAP];
    const char *mode = "r"; size_t mlen = 1;
    unsigned io_flags = 0; int os_flags = 0; int perm = 0;
    if (argc < 1 || argc > 3) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    TRY(get_cpath(sc, args[0], path, sizeof(path), NULL));
    if (argc >= 2) TRY(rb_string_view(sc, args[1], &mode, &mlen));
    if (argc == 3) { int64_t pv = 0; TRY(rb_to_integer(sc, args[2], &pv)); perm = (int)pv; }
    if (!rb_io_parse_mode(mode, mlen, &io_flags, &os_flags))
        return raise_err(sc, "ArgumentError", "invalid access mode");
    int fd = -1;
    TRY(rb_io_open_path(sc, path, os_flags, perm, &fd));
    rb_handle file_obj;
    rb_status st = rb_io_wrap_fd(sc, self, &rb_file_data_type, fd, io_flags, 1, &file_obj);
    if (st != RB_OK) { (void)RB_CLOSE(fd); return st; }
    if (allow_block && has_blk) {
        st = rb_yield(sc, 1, &file_obj, out);
        void *ptr = NULL;
        if (rb_get_data(sc, file_obj, &rb_io_data_type, &ptr, NULL) == RB_OK)
            (void)rb_io_close_data(sc, (rb_io_data *)ptr);
        return st;
    }
    *out = file_obj;
    return RB_OK;
}

static rb_status file_readlines(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *ctx) {
    int foreach_mode = (int)(uintptr_t)ctx;
    if (argc < 1 || argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    rb_handle f;
    TRY(file_open(sc, self, 1, args, &f, (void *)(uintptr_t)0));
    rb_status st;
    if (foreach_mode) {
        rb_handle lines;
        st = rb_call(sc, f, "readlines", argc - 1, args + 1, &lines);
        void *ptr = NULL;
        if (rb_get_data(sc, f, &rb_io_data_type, &ptr, NULL) == RB_OK)
            (void)rb_io_close_data(sc, (rb_io_data *)ptr);
        if (st != RB_OK) return st;
        size_t n = 0; TRY(rb_array_length(sc, lines, &n));
        for (size_t i = 0; i < n; ++i) {
            rb_handle line, res;
            TRY(rb_array_get(sc, lines, i, &line));
            TRY(rb_yield(sc, 1, &line, &res));
        }
        return rb_make_nil(sc, out);
    }
    st = rb_call(sc, f, "readlines", argc - 1, args + 1, out);
    void *ptr = NULL;
    if (rb_get_data(sc, f, &rb_io_data_type, &ptr, NULL) == RB_OK)
        (void)rb_io_close_data(sc, (rb_io_data *)ptr);
    return st;
}

/* ---- Pure C path operations (JIT-visible fast leaves!) ---- */

static rb_status file_basename(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p, *suf = NULL; size_t len, slen = 0;
    (void)self; (void)ctx;
    if (argc < 1 || argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, args[0], &p, &len));
    if (argc == 2) TRY(rb_string_view(sc, args[1], &suf, &slen));
    if (len == 0) return rb_make_string(sc, "", 0, out);
    size_t end = len;
    while (end > 1 && is_sep(p[end - 1])) --end;
    if (end == 1 && is_sep(p[0])) return rb_make_string(sc, p, 1, out);
    size_t start = end;
    while (start > 0 && !is_sep(p[start - 1])) --start;
    size_t blen = end - start;
    if (suf && slen > 0) {
        if (slen == 2 && suf[0] == '.' && suf[1] == '*') {
            size_t dot = blen;
            while (dot > 1 && p[start + dot - 1] != '.') --dot;
            if (dot > 1 && p[start + dot - 1] == '.') blen = dot - 1;
        } else if (slen < blen && memcmp(p + start + blen - slen, suf, slen) == 0) {
            blen -= slen;
        }
    }
    return rb_make_string(sc, p + start, blen, out);
}

static rb_status file_dirname(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len;
    (void)self; (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, args[0], &p, &len));
    size_t end = len;
    while (end > 1 && is_sep(p[end - 1])) --end;
    while (end > 0 && !is_sep(p[end - 1])) --end;
    while (end > 1 && is_sep(p[end - 1])) --end;
    if (end == 0) return rb_make_string(sc, ".", 1, out);
    return rb_make_string(sc, p, end, out);
}

static rb_status file_extname(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    const char *p; size_t len;
    (void)self; (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_string_view(sc, args[0], &p, &len));
    size_t end = len;
    while (end > 1 && is_sep(p[end - 1])) --end;
    size_t start = end;
    while (start > 0 && !is_sep(p[start - 1])) --start;
    size_t base_start = start;
    while (base_start < end && p[base_start] == '.') ++base_start;
    size_t dot = end;
    while (dot > base_start && p[dot - 1] != '.') --dot;
    if (dot <= base_start || dot == end) return rb_make_string(sc, "", 0, out);
    return rb_make_string(sc, p + dot - 1, end - (dot - 1), out);
}

static rb_status file_join_append(rb_handle_scope *sc, rb_handle acc, rb_handle item, int *first) {
    rb_type_tag tag;
    TRY(rb_value_type(sc, item, &tag));
    if (tag == RB_TYPE_ARRAY) {
        size_t n = 0; TRY(rb_array_length(sc, item, &n));
        for (size_t i = 0; i < n; ++i) {
            rb_handle elem; TRY(rb_array_get(sc, item, i, &elem));
            TRY(file_join_append(sc, acc, elem, first));
        }
        return RB_OK;
    }
    const char *p; size_t len;
    TRY(rb_string_view(sc, item, &p, &len));
    if (*first) {
        *first = 0;
        if (len) TRY(rb_string_append(sc, acc, p, len));
        return RB_OK;
    }
    const char *ap; size_t alen;
    TRY(rb_string_view(sc, acc, &ap, &alen));
    int acc_sep = alen > 0 && is_sep(ap[alen - 1]);
    int item_sep = len > 0 && is_sep(p[0]);
    if (acc_sep && item_sep) { ++p; --len; }
    else if (!acc_sep && !item_sep) { TRY(rb_string_append(sc, acc, "/", 1)); }
    if (len) TRY(rb_string_append(sc, acc, p, len));
    return RB_OK;
}

static rb_status file_join(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle acc;
    int first = 1;
    (void)self; (void)ctx;
    TRY(rb_make_string(sc, "", 0, &acc));
    for (uint32_t i = 0; i < argc; ++i) TRY(file_join_append(sc, acc, args[i], &first));
    *out = acc;
    return RB_OK;
}

static rb_status file_split(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle parts[2];
    (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(file_dirname(sc, self, 1, args, &parts[0], NULL));
    TRY(file_basename(sc, self, 1, args, &parts[1], NULL));
    return rb_make_array(sc, 2, parts, out);
}

static rb_status file_expand_path(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                  const rb_handle *args, rb_handle *out, void *ctx) {
    char raw[RB_PATH_CAP], base[RB_PATH_CAP], combined[RB_PATH_CAP * 2];
    const char *segs[512]; size_t lens[512]; size_t nseg = 0;
    (void)self; (void)ctx;
    if (argc < 1 || argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(get_cpath(sc, args[0], raw, sizeof(raw), NULL));
    int is_abs = is_sep(raw[0]);
#ifdef _WIN32
    if (raw[0] && raw[1] == ':') is_abs = 1;
#endif
    if (is_abs) {
        snprintf(combined, sizeof(combined), "%s", raw);
    } else {
        if (argc == 2) {
            rb_handle exp_base;
            TRY(file_expand_path(sc, self, 1, args + 1, &exp_base, NULL));
            TRY(get_cpath(sc, exp_base, base, sizeof(base), NULL));
        } else {
            if (!RB_GETCWD(base, sizeof(base))) return rb_io_raise_errno(sc, errno, NULL);
        }
        snprintf(combined, sizeof(combined), "%s/%s", base, raw);
    }
    const char *p = combined;
    char prefix[4] = "";
#ifdef _WIN32
    if (p[0] && p[1] == ':') { prefix[0] = p[0]; prefix[1] = ':'; prefix[2] = '\0'; p += 2; }
#endif
    while (*p) {
        while (*p && is_sep(*p)) ++p;
        if (!*p) break;
        const char *s = p;
        while (*p && !is_sep(*p)) ++p;
        size_t sl = (size_t)(p - s);
        if (sl == 1 && s[0] == '.') continue;
        if (sl == 2 && s[0] == '.' && s[1] == '.') { if (nseg > 0) --nseg; continue; }
        if (nseg < 512) { segs[nseg] = s; lens[nseg] = sl; ++nseg; }
    }
    rb_handle res;
    TRY(rb_make_string(sc, prefix, strlen(prefix), &res));
    if (nseg == 0) { TRY(rb_string_append(sc, res, "/", 1)); }
    else {
        for (size_t i = 0; i < nseg; ++i) {
            TRY(rb_string_append(sc, res, "/", 1));
            TRY(rb_string_append(sc, res, segs[i], lens[i]));
        }
    }
    *out = res;
    return RB_OK;
}

static rb_status file_realpath(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    char raw[RB_PATH_CAP], resolved[RB_PATH_CAP];
    (void)self; (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(get_cpath(sc, args[0], raw, sizeof(raw), NULL));
#ifdef _WIN32
    if (!_fullpath(resolved, raw, sizeof(resolved))) return rb_io_raise_errno(sc, errno, raw);
    RB_STAT_T st;
    if (RB_STAT(resolved, &st) != 0) return rb_io_raise_errno(sc, errno, raw);
#else
    if (!realpath(raw, resolved)) return rb_io_raise_errno(sc, errno, raw);
#endif
    return rb_make_string(sc, resolved, strlen(resolved), out);
}

/* ---- FileTest & File filesystem queries ---- */

enum { FT_EXIST, FT_FILE, FT_DIR, FT_READ, FT_WRITE, FT_EXEC, FT_SIZE, FT_SIZE_P, FT_ZERO, FT_MTIME };

static rb_status file_test_op(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    char path[RB_PATH_CAP];
    RB_STAT_T st;
    int op = (int)(uintptr_t)ctx;
    (void)self;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(get_cpath(sc, args[0], path, sizeof(path), NULL));
    if (op == FT_READ)  return rb_make_bool(sc, RB_ACCESS(path, RB_R_OK) == 0, out);
    if (op == FT_WRITE) return rb_make_bool(sc, RB_ACCESS(path, RB_W_OK) == 0, out);
    if (op == FT_EXEC)  return rb_make_bool(sc, RB_ACCESS(path, RB_X_OK) == 0, out);
    int ok = RB_STAT(path, &st) == 0;
    switch (op) {
    case FT_EXIST:  return rb_make_bool(sc, ok, out);
    case FT_FILE:   return rb_make_bool(sc, ok && RB_IS_REG(st.st_mode), out);
    case FT_DIR:    return rb_make_bool(sc, ok && RB_IS_DIR(st.st_mode), out);
    case FT_SIZE:
        if (!ok) return rb_io_raise_errno(sc, errno, path);
        return rb_make_integer(sc, (int64_t)st.st_size, out);
    case FT_SIZE_P:
        if (!ok || st.st_size == 0) return rb_make_nil(sc, out);
        return rb_make_integer(sc, (int64_t)st.st_size, out);
    case FT_ZERO:   return rb_make_bool(sc, ok && st.st_size == 0, out);
    default: /* FT_MTIME */
        if (!ok) return rb_io_raise_errno(sc, errno, path);
        return rb_make_integer(sc, (int64_t)st.st_mtime, out);
    }
}

static rb_status file_stat(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    char path[RB_PATH_CAP];
    RB_STAT_T st;
    (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(get_cpath(sc, args[0], path, sizeof(path), NULL));
    if (RB_STAT(path, &st) != 0) return rb_io_raise_errno(sc, errno, path);
    rb_stat_data *sd = (rb_stat_data *)calloc(1, sizeof(*sd));
    if (!sd) return RB_OOM;
    sd->size = (int64_t)st.st_size;
    sd->mtime = (int64_t)st.st_mtime;
    sd->mode = (uint32_t)st.st_mode;
    sd->is_file = RB_IS_REG(st.st_mode) ? 1 : 0;
    sd->is_dir = RB_IS_DIR(st.st_mode) ? 1 : 0;
    rb_handle stat_cls;
    TRY(rb_get_constant(sc, &self, "Stat", &stat_cls));
    rb_status r = rb_wrap_data(sc, stat_cls, &rb_stat_type, sd, NULL, out);
    if (r != RB_OK) free(sd);
    return r;
}

static rb_status stat_attr(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    void *ptr = NULL; int op = (int)(uintptr_t)ctx;
    (void)args;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_get_data(sc, self, &rb_stat_type, &ptr, NULL));
    rb_stat_data *sd = (rb_stat_data *)ptr;
    switch (op) {
    case 0: return rb_make_integer(sc, sd->size, out);
    case 1: return rb_make_bool(sc, sd->is_file, out);
    case 2: return rb_make_bool(sc, sd->is_dir, out);
    case 3: return rb_make_bool(sc, sd->size == 0, out);
    case 4: return rb_make_integer(sc, sd->mode, out);
    default: return rb_make_integer(sc, sd->mtime, out);
    }
}

static rb_status file_delete(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    (void)self; (void)ctx;
    for (uint32_t i = 0; i < argc; ++i) {
        char path[RB_PATH_CAP];
        TRY(get_cpath(sc, args[i], path, sizeof(path), NULL));
        if (RB_UNLINK(path) != 0) return rb_io_raise_errno(sc, errno, path);
    }
    return rb_make_integer(sc, (int64_t)argc, out);
}

static rb_status file_rename(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    char a[RB_PATH_CAP], b[RB_PATH_CAP];
    (void)self; (void)ctx;
    if (argc != 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(get_cpath(sc, args[0], a, sizeof(a), NULL));
    TRY(get_cpath(sc, args[1], b, sizeof(b), NULL));
    if (rename(a, b) != 0) return rb_io_raise_errno(sc, errno, a);
    return rb_make_integer(sc, 0, out);
}

static rb_status file_truncate(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    char path[RB_PATH_CAP]; int64_t sz = 0;
    (void)self; (void)ctx;
    if (argc != 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(get_cpath(sc, args[0], path, sizeof(path), NULL));
    TRY(rb_to_integer(sc, args[1], &sz));
    if (sz < 0) return rb_io_raise_errno(sc, EINVAL, path);
#ifdef _WIN32
    int fd = _open(path, _O_RDWR | _O_BINARY);
    if (fd < 0) return rb_io_raise_errno(sc, errno, path);
    errno_t er = _chsize_s(fd, sz);
    (void)_close(fd);
    if (er != 0) return rb_io_raise_errno(sc, er, path);
#else
    if (truncate(path, (off_t)sz) != 0) return rb_io_raise_errno(sc, errno, path);
#endif
    return rb_make_integer(sc, 0, out);
}

static rb_status file_inst_size(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *ctx) {
    void *ptr = NULL; RB_STAT_T st;
    (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_get_data(sc, self, &rb_io_data_type, &ptr, NULL));
    rb_io_data *io = (rb_io_data *)ptr;
    if (!io || io->closed || io->fd < 0) return raise_err(sc, "IOError", "closed stream");
    if (RB_FSTAT(io->fd, &st) != 0) return rb_io_raise_errno(sc, errno, NULL);
    return rb_make_integer(sc, (int64_t)st.st_size, out);
}

/* ---- Dir ---- */

static rb_status dir_pwd(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    char buf[RB_PATH_CAP];
    (void)self; (void)args; (void)ctx;
    if (argc != 0) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    if (!RB_GETCWD(buf, sizeof(buf))) return rb_io_raise_errno(sc, errno, NULL);
    return rb_make_string(sc, buf, strlen(buf), out);
}

static rb_status dir_chdir(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    char target[RB_PATH_CAP], prev[RB_PATH_CAP];
    int has_blk = 0;
    (void)self; (void)ctx;
    if (argc > 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(rb_block_given(sc, &has_blk));
    if (argc == 1) {
        TRY(get_cpath(sc, args[0], target, sizeof(target), NULL));
    } else {
        const char *home = getenv("HOME");
#ifdef _WIN32
        if (!home) home = getenv("USERPROFILE");
#endif
        if (!home) return raise_err(sc, "ArgumentError", "HOME not set");
        snprintf(target, sizeof(target), "%s", home);
    }
    if (has_blk) {
        if (!RB_GETCWD(prev, sizeof(prev))) return rb_io_raise_errno(sc, errno, NULL);
    }
    if (RB_CHDIR(target) != 0) return rb_io_raise_errno(sc, errno, target);
    if (has_blk) {
        rb_handle arg;
        TRY(rb_make_string(sc, target, strlen(target), &arg));
        rb_status st = rb_yield(sc, 1, &arg, out);
        if (RB_CHDIR(prev) != 0) { /* ignore restore error */ }
        return st;
    }
    return rb_make_integer(sc, 0, out);
}

static rb_status dir_mkdir(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    char path[RB_PATH_CAP]; int64_t perm = 0777;
    (void)self; (void)ctx;
    if (argc < 1 || argc > 2) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(get_cpath(sc, args[0], path, sizeof(path), NULL));
    if (argc == 2) TRY(rb_to_integer(sc, args[1], &perm));
#ifdef _WIN32
    (void)perm;
    if (_mkdir(path) != 0) return rb_io_raise_errno(sc, errno, path);
#else
    if (mkdir(path, (mode_t)perm) != 0) return rb_io_raise_errno(sc, errno, path);
#endif
    return rb_make_integer(sc, 0, out);
}

static rb_status dir_rmdir(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    char path[RB_PATH_CAP];
    (void)self; (void)ctx;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(get_cpath(sc, args[0], path, sizeof(path), NULL));
    if (RB_RMDIR(path) != 0) return rb_io_raise_errno(sc, errno, path);
    return rb_make_integer(sc, 0, out);
}

static rb_status dir_entries(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    int children = (int)(uintptr_t)ctx; /* 0=entries, 1=children, 2=foreach */
    char path[RB_PATH_CAP];
    (void)self;
    if (argc != 1) return raise_err(sc, "ArgumentError", "wrong number of arguments");
    TRY(get_cpath(sc, args[0], path, sizeof(path), NULL));
    rb_handle arr;
    TRY(rb_make_array_cap(sc, 16, &arr));
#ifdef _WIN32
    char pattern[RB_PATH_CAP + 4];
    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return rb_io_raise_errno(sc, ENOENT, path);
    do {
        const char *nm = fd.cFileName;
        if (children == 1 && (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)) continue;
        rb_handle s;
        rb_status st = rb_make_string(sc, nm, strlen(nm), &s);
        if (st == RB_OK) st = rb_array_push(sc, arr, s);
        if (st != RB_OK) { FindClose(h); return st; }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(path);
    if (!d) return rb_io_raise_errno(sc, errno, path);
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *nm = ent->d_name;
        if (children == 1 && (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)) continue;
        rb_handle s;
        rb_status st = rb_make_string(sc, nm, strlen(nm), &s);
        if (st == RB_OK) st = rb_array_push(sc, arr, s);
        if (st != RB_OK) { closedir(d); return st; }
    }
    closedir(d);
#endif
    if (children == 2) {
        size_t n = 0; TRY(rb_array_length(sc, arr, &n));
        for (size_t i = 0; i < n; ++i) {
            rb_handle item, res;
            TRY(rb_array_get(sc, arr, i, &item));
            TRY(rb_yield(sc, 1, &item, &res));
        }
        return rb_make_nil(sc, out);
    }
    *out = arr;
    return RB_OK;
}

rb_status rb_gem_file_init(rb_handle_scope *sc) {
    rb_handle io_cls, file_cls, stat_cls, ftest, dir_cls, obj, v;
    TRY(rb_get_constant(sc, NULL, "IO", &io_cls));
    TRY(rb_get_constant(sc, NULL, "Object", &obj));
    TRY(rb_define_class(sc, NULL, "File", &io_cls, &file_cls));
    TRY(rb_define_class(sc, &file_cls, "Stat", NULL, &stat_cls));
    TRY(rb_define_module(sc, NULL, "FileTest", &ftest));
    TRY(rb_define_class(sc, NULL, "Dir", NULL, &dir_cls));

    TRY(rb_make_string(sc, "/", 1, &v)); TRY(rb_define_constant(sc, &file_cls, "SEPARATOR", v));
#ifdef _WIN32
    TRY(rb_make_string(sc, "\\", 1, &v)); TRY(rb_define_constant(sc, &file_cls, "ALT_SEPARATOR", v));
    TRY(rb_make_string(sc, ";", 1, &v));  TRY(rb_define_constant(sc, &file_cls, "PATH_SEPARATOR", v));
#else
    TRY(rb_make_nil(sc, &v));             TRY(rb_define_constant(sc, &file_cls, "ALT_SEPARATOR", v));
    TRY(rb_make_string(sc, ":", 1, &v));  TRY(rb_define_constant(sc, &file_cls, "PATH_SEPARATOR", v));
#endif

    TRY(rb_define_singleton_method(sc, file_cls, "open", file_open, (void *)(uintptr_t)1));
    TRY(rb_define_singleton_method(sc, file_cls, "new", file_open, (void *)(uintptr_t)0));
    TRY(rb_define_singleton_method(sc, file_cls, "readlines", file_readlines, (void *)(uintptr_t)0));
    TRY(rb_define_singleton_method(sc, file_cls, "foreach", file_readlines, (void *)(uintptr_t)1));
    TRY(rb_define_method(sc, obj, "open", file_open, (void *)(uintptr_t)1));

    TRY(rb_define_leaf_singleton_method(sc, file_cls, "basename", file_basename, NULL, 1, 2, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_singleton_method(sc, file_cls, "dirname", file_dirname, NULL, 1, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_leaf_singleton_method(sc, file_cls, "extname", file_extname, NULL, 1, 1, RB_LEAF_MAY_ALLOC, RB_LEAF_RET_STR_VAL));
    TRY(rb_define_singleton_method(sc, file_cls, "join", file_join, NULL));
    TRY(rb_define_singleton_method(sc, file_cls, "split", file_split, NULL));
    TRY(rb_define_singleton_method(sc, file_cls, "expand_path", file_expand_path, NULL));
    TRY(rb_define_singleton_method(sc, file_cls, "absolute_path", file_expand_path, NULL));
    TRY(rb_define_singleton_method(sc, file_cls, "realpath", file_realpath, NULL));

    static const struct { const char *name; int op; } ft_ops[] = {
        {"exist?", FT_EXIST}, {"file?", FT_FILE}, {"directory?", FT_DIR},
        {"readable?", FT_READ}, {"writable?", FT_WRITE}, {"executable?", FT_EXEC},
        {"size", FT_SIZE}, {"size?", FT_SIZE_P}, {"zero?", FT_ZERO}, {"empty?", FT_ZERO}
    };
    for (size_t i = 0; i < sizeof(ft_ops) / sizeof(*ft_ops); ++i) {
        TRY(rb_define_module_function(sc, ftest, ft_ops[i].name, file_test_op, (void *)(uintptr_t)ft_ops[i].op));
        TRY(rb_define_singleton_method(sc, file_cls, ft_ops[i].name, file_test_op, (void *)(uintptr_t)ft_ops[i].op));
    }
    TRY(rb_define_singleton_method(sc, file_cls, "mtime", file_test_op, (void *)(uintptr_t)FT_MTIME));
    TRY(rb_define_singleton_method(sc, file_cls, "stat", file_stat, NULL));
    TRY(rb_define_singleton_method(sc, file_cls, "lstat", file_stat, NULL));
    TRY(rb_define_singleton_method(sc, file_cls, "delete", file_delete, NULL));
    TRY(rb_define_singleton_method(sc, file_cls, "unlink", file_delete, NULL));
    TRY(rb_define_singleton_method(sc, file_cls, "rename", file_rename, NULL));
    TRY(rb_define_singleton_method(sc, file_cls, "truncate", file_truncate, NULL));
    TRY(rb_define_method(sc, file_cls, "size", file_inst_size, NULL));

    TRY(rb_define_leaf_method(sc, stat_cls, "size", stat_attr, (void *)(uintptr_t)0, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, stat_cls, "file?", stat_attr, (void *)(uintptr_t)1, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, stat_cls, "directory?", stat_attr, (void *)(uintptr_t)2, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, stat_cls, "zero?", stat_attr, (void *)(uintptr_t)3, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    TRY(rb_define_leaf_method(sc, stat_cls, "mode", stat_attr, (void *)(uintptr_t)4, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    TRY(rb_define_leaf_method(sc, stat_cls, "mtime", stat_attr, (void *)(uintptr_t)5, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));

    TRY(rb_define_singleton_method(sc, dir_cls, "pwd", dir_pwd, NULL));
    TRY(rb_define_singleton_method(sc, dir_cls, "getwd", dir_pwd, NULL));
    TRY(rb_define_singleton_method(sc, dir_cls, "chdir", dir_chdir, NULL));
    TRY(rb_define_singleton_method(sc, dir_cls, "mkdir", dir_mkdir, NULL));
    TRY(rb_define_singleton_method(sc, dir_cls, "rmdir", dir_rmdir, NULL));
    TRY(rb_define_singleton_method(sc, dir_cls, "delete", dir_rmdir, NULL));
    TRY(rb_define_singleton_method(sc, dir_cls, "unlink", dir_rmdir, NULL));
    TRY(rb_define_singleton_method(sc, dir_cls, "exist?", file_test_op, (void *)(uintptr_t)FT_DIR));
    TRY(rb_define_singleton_method(sc, dir_cls, "entries", dir_entries, (void *)(uintptr_t)0));
    TRY(rb_define_singleton_method(sc, dir_cls, "children", dir_entries, (void *)(uintptr_t)1));
    TRY(rb_define_singleton_method(sc, dir_cls, "foreach", dir_entries, (void *)(uintptr_t)2));
    return RB_OK;
}
