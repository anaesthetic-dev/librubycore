/* Standard IO & Kernel I/O gem. Portable POSIX + Win32, ruby_core.h API only. */
#if !defined(_WIN32) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#include "rb_io.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#define RB_OPEN  _open
#define RB_CLOSE _close
#define RB_LSEEK _lseeki64
#define RB_ISATTY _isatty
#define RB_O_RDONLY _O_RDONLY
#define RB_O_WRONLY _O_WRONLY
#define RB_O_RDWR   _O_RDWR
#define RB_O_CREAT  _O_CREAT
#define RB_O_TRUNC  _O_TRUNC
#define RB_O_APPEND _O_APPEND
#define RB_O_BINARY _O_BINARY
#define RB_OPEN_PERM (_S_IREAD | _S_IWRITE)
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#define RB_OPEN  open
#define RB_CLOSE close
#define RB_LSEEK lseek
#define RB_ISATTY isatty
#define RB_O_RDONLY O_RDONLY
#define RB_O_WRONLY O_WRONLY
#define RB_O_RDWR   O_RDWR
#define RB_O_CREAT  O_CREAT
#define RB_O_TRUNC  O_TRUNC
#define RB_O_APPEND O_APPEND
#define RB_O_BINARY 0
#define RB_OPEN_PERM 0666
#endif

#include <ruby_gem.h>

static int64_t os_read(int fd, void *buf, size_t n) {
#ifdef _WIN32
    unsigned int chunk = n > (size_t)INT_MAX ? (unsigned int)INT_MAX : (unsigned int)n;
    return (int64_t)_read(fd, buf, chunk);
#else
    ssize_t r;
    do { r = read(fd, buf, n); } while (r < 0 && errno == EINTR);
    return (int64_t)r;
#endif
}

static int64_t os_write(int fd, const void *buf, size_t n) {
#ifdef _WIN32
    unsigned int chunk = n > (size_t)INT_MAX ? (unsigned int)INT_MAX : (unsigned int)n;
    return (int64_t)_write(fd, buf, chunk);
#else
    ssize_t r;
    do { r = write(fd, buf, n); } while (r < 0 && errno == EINTR);
    return (int64_t)r;
#endif
}

#ifndef _WIN32
static void io_pipe_unblock(void *arg) {
    int wfd = *(int *)arg;
    if (wfd >= 0) {
        char b = 1;
        ssize_t ignored = write(wfd, &b, 1);
        (void)ignored;
    }
}
static int io_make_wake_pipe(int wfd[2]) {
    if (pipe(wfd) != 0) { wfd[0] = wfd[1] = -1; return 0; }
    (void)fcntl(wfd[0], F_SETFL, fcntl(wfd[0], F_GETFL, 0) | O_NONBLOCK);
    (void)fcntl(wfd[1], F_SETFL, fcntl(wfd[1], F_GETFL, 0) | O_NONBLOCK);
    return 1;
}
#endif

typedef struct {
    int fd;
    int nonreg;
    int wake_r;
    void *buf;
    const void *cbuf;
    size_t n;
    int64_t ret;
    int err;
    int interrupted;
} io_rw_req;

static void *io_read_nogvl_fn(void *arg) {
    io_rw_req *req = (io_rw_req *)arg;
#ifndef _WIN32
    if (req->wake_r >= 0) {
        struct pollfd pfds[2];
        pfds[0].fd = req->fd; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = req->wake_r; pfds[1].events = POLLIN; pfds[1].revents = 0;
        int pr;
        do { pr = poll(pfds, 2, -1); } while (pr < 0 && errno == EINTR);
        if (pr < 0) { req->ret = -1; req->err = errno; return NULL; }
        if ((pfds[1].revents & POLLIN) && !(pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            req->ret = 0; req->interrupted = 1; return NULL;
        }
    }
#endif
    req->ret = os_read(req->fd, req->buf, req->n);
    req->err = (req->ret < 0) ? errno : 0;
    return NULL;
}

static void *io_write_nogvl_fn(void *arg) {
    io_rw_req *req = (io_rw_req *)arg;
#ifndef _WIN32
    if (req->wake_r >= 0) {
        struct pollfd pfds[2];
        pfds[0].fd = req->fd; pfds[0].events = POLLOUT; pfds[0].revents = 0;
        pfds[1].fd = req->wake_r; pfds[1].events = POLLIN; pfds[1].revents = 0;
        int pr;
        do { pr = poll(pfds, 2, -1); } while (pr < 0 && errno == EINTR);
        if (pr < 0) { req->ret = -1; req->err = errno; return NULL; }
        if ((pfds[1].revents & POLLIN) && !(pfds[0].revents & (POLLOUT | POLLERR | POLLHUP))) {
            req->ret = 0; req->interrupted = 1; return NULL;
        }
    }
#endif
    req->ret = os_write(req->fd, req->cbuf, req->n);
    req->err = (req->ret < 0) ? errno : 0;
    return NULL;
}

/* Blocking read/write through rb_nogvl using caller-owned C buffers. */
static rb_status io_nogvl_read(rb_handle_scope *sc, rb_io_data *io, int fd, int nonreg,
                               void *buf, size_t n, int64_t *got_out) {
    for (;;) {
        io_rw_req req = { fd, nonreg, -1, buf, NULL, n, 0, 0, 0 };
        rb_unblock_fn ufn = NULL;
        void *uarg = NULL;
#ifndef _WIN32
        int wfd[2] = { -1, -1 };
        if (nonreg && io_make_wake_pipe(wfd)) {
            req.wake_r = wfd[0];
            ufn = io_pipe_unblock;
            uarg = &wfd[1];
        }
#endif
        if (io) ++io->refs;
        rb_status st = rb_nogvl(sc, io_read_nogvl_fn, &req, ufn, uarg, NULL);
        if (io) rb_io_release_data(io);
#ifndef _WIN32
        if (wfd[0] >= 0) (void)close(wfd[0]);
        if (wfd[1] >= 0) (void)close(wfd[1]);
#endif
        if (st != RB_OK) return st;
        if (req.interrupted) continue;
        if (req.ret < 0) return rb_io_raise_errno(sc, req.err, NULL);
        *got_out = req.ret;
        return RB_OK;
    }
}

static rb_status io_nogvl_write(rb_handle_scope *sc, rb_io_data *io, int fd, int nonreg,
                                const void *buf, size_t n, int64_t *wrote_out) {
    for (;;) {
        io_rw_req req = { fd, nonreg, -1, NULL, buf, n, 0, 0, 0 };
        rb_unblock_fn ufn = NULL;
        void *uarg = NULL;
#ifndef _WIN32
        int wfd[2] = { -1, -1 };
        if (nonreg && io_make_wake_pipe(wfd)) {
            req.wake_r = wfd[0];
            ufn = io_pipe_unblock;
            uarg = &wfd[1];
        }
#endif
        if (io) ++io->refs;
        rb_status st = rb_nogvl(sc, io_write_nogvl_fn, &req, ufn, uarg, NULL);
        if (io) rb_io_release_data(io);
#ifndef _WIN32
        if (wfd[0] >= 0) (void)close(wfd[0]);
        if (wfd[1] >= 0) (void)close(wfd[1]);
#endif
        if (st != RB_OK) return st;
        if (req.interrupted) continue;
        if (req.ret < 0) return rb_io_raise_errno(sc, req.err, NULL);
        *wrote_out = req.ret;
        return RB_OK;
    }
}

void rb_io_release_data(void *ptr) {
    rb_io_data *io = (rb_io_data *)ptr;
    if (!io) return;
    if (--io->refs > 0) return;
    if (!io->closed && io->autoclose && io->fd >= 0) {
        (void)RB_CLOSE(io->fd);
        io->fd = -1;
        io->closed = 1;
    }
    free(io);
}

const rb_data_type rb_io_data_type = { rb_io_release_data, NULL };

static const char *errno_class_name(int e) {
    switch (e) {
    case ENOENT: return "ENOENT";
    case EACCES: return "EACCES";
    case EEXIST: return "EEXIST";
    case EISDIR: return "EISDIR";
    case ENOTDIR: return "ENOTDIR";
    case EINVAL: return "EINVAL";
    case EPIPE: return "EPIPE";
    case EAGAIN: return "EAGAIN";
    case EINTR: return "EINTR";
    case EBADF: return "EBADF";
    case EMFILE: return "EMFILE";
    case ENOSPC: return "ENOSPC";
    default: return NULL;
    }
}

rb_status rb_io_raise_errno(rb_handle_scope *sc, int errnum, const char *detail) {
    rb_handle mod, cls;
    const char *cname = errno_class_name(errnum);
    char msg[512];
    const char *sys = strerror(errnum);
    if (detail && *detail) snprintf(msg, sizeof(msg), "%s - %.380s", sys ? sys : "system error", detail);
    else snprintf(msg, sizeof(msg), "%s", sys ? sys : "system error");
    if (cname && rb_get_constant(sc, NULL, "Errno", &mod) == RB_OK &&
        rb_get_constant(sc, &mod, cname, &cls) == RB_OK)
        return rb_raise(sc, cls, msg);
    return rb_gem_raise(sc, "SystemCallError", msg);
}

int rb_io_parse_mode(const char *mode, size_t len, unsigned *io_flags, int *os_flags) {
    if (!mode || len == 0) return 0;
    unsigned f = 0;
    int o = 0;
    size_t i = 0;
    if (mode[i] == 'r') { f = RB_IO_READABLE; o = RB_O_RDONLY; ++i; }
    else if (mode[i] == 'w') { f = RB_IO_WRITABLE; o = RB_O_WRONLY | RB_O_CREAT | RB_O_TRUNC; ++i; }
    else if (mode[i] == 'a') { f = RB_IO_WRITABLE | RB_IO_APPEND; o = RB_O_WRONLY | RB_O_CREAT | RB_O_APPEND; ++i; }
    else return 0;
    for (; i < len; ++i) {
        if (mode[i] == '+') {
            f |= RB_IO_READABLE | RB_IO_WRITABLE;
            o = (o & ~(RB_O_RDONLY | RB_O_WRONLY)) | RB_O_RDWR;
        } else if (mode[i] == 'b') {
            f |= RB_IO_BINARY;
            o |= RB_O_BINARY;
        } else if (mode[i] == 't') {
            /* text mode */
        } else if (mode[i] == ':') {
            break; /* ignore optional :encoding suffix for now */
        } else {
            return 0;
        }
    }
    *io_flags = f;
    *os_flags = o;
    return 1;
}

rb_status rb_io_open_path(rb_handle_scope *sc, const char *path, int os_flags, int perm, int *fd_out) {
    int fd;
    do { fd = RB_OPEN(path, os_flags, perm ? perm : RB_OPEN_PERM); }
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return rb_io_raise_errno(sc, errno, path);
    *fd_out = fd;
    return RB_OK;
}

rb_status rb_io_wrap_fd(rb_handle_scope *sc, rb_handle klass, const rb_data_type *dtype,
                        int fd, unsigned flags, int autoclose, rb_handle *out) {
    rb_io_data *io = (rb_io_data *)calloc(1, sizeof(*io));
    if (!io) return RB_OOM;
    io->fd = fd;
    io->refs = 1;
    io->flags = flags;
    io->autoclose = autoclose;
    io->sync = (fd == 1 || fd == 2) ? 1 : 0;
#ifndef _WIN32
    {
        struct stat st;
        io->nonreg = (fd >= 0 && (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))) ? 1 : 0;
    }
#endif
    rb_status st = rb_wrap_data(sc, klass, dtype ? dtype : &rb_io_data_type, io, NULL, out);
    if (st != RB_OK) { free(io); return st; }
    return RB_OK;
}

static rb_status get_open_io(rb_handle_scope *sc, rb_handle self, rb_io_data **out) {
    void *ptr = NULL;
    RB_TRY(rb_get_data(sc, self, &rb_io_data_type, &ptr, NULL));
    rb_io_data *io = (rb_io_data *)ptr;
    if (!io || io->closed || io->fd < 0) return rb_gem_raise(sc, "IOError", "closed stream");
    *out = io;
    return RB_OK;
}

rb_status rb_io_close_data(rb_handle_scope *sc, rb_io_data *io) {
    if (!io || io->closed) return RB_OK;
    int fd = io->fd;
    io->closed = 1;
    io->fd = -1;
    io->rpos = io->rlen = 0;
    if (fd >= 0 && io->autoclose) {
        if (RB_CLOSE(fd) < 0) return rb_io_raise_errno(sc, errno, NULL);
    }
    return RB_OK;
}

rb_status rb_io_write_all_fd(rb_handle_scope *sc, int fd, const char *buf, size_t len, size_t *written) {
    size_t done = 0;
    while (done < len) {
        char tmp[8192];
        size_t chunk = len - done < sizeof(tmp) ? len - done : sizeof(tmp);
        int64_t n = 0;
        memcpy(tmp, buf + done, chunk);
        RB_TRY(io_nogvl_write(sc, NULL, fd, 0, tmp, chunk, &n));
        if (n == 0) return rb_gem_raise(sc, "IOError", "zero-byte write");
        done += (size_t)n;
    }
    if (written) *written = done;
    return RB_OK;
}

static rb_status io_write_handle_str(rb_handle_scope *sc, rb_io_data *io, int fd, int nonreg,
                                     rb_handle str_h, size_t *written) {
    size_t done = 0;
    for (;;) {
        const char *p = NULL; size_t len = 0;
        RB_TRY(rb_string_view(sc, str_h, &p, &len));
        if (done >= len) break;
        char tmp[8192];
        size_t chunk = len - done < sizeof(tmp) ? len - done : sizeof(tmp);
        int64_t n = 0;
        memcpy(tmp, p + done, chunk);
        RB_TRY(io_nogvl_write(sc, io, fd, nonreg, tmp, chunk, &n));
        if (n == 0) return rb_gem_raise(sc, "IOError", "zero-byte write");
        done += (size_t)n;
    }
    if (written) *written = done;
    return RB_OK;
}

rb_status rb_io_read_all_fd(rb_handle_scope *sc, int fd, int64_t length, int64_t offset, rb_handle *out) {
    if (offset > 0) {
        if (RB_LSEEK(fd, offset, SEEK_SET) < 0) return rb_io_raise_errno(sc, errno, NULL);
    }
    if (length >= 0) {
        if (length == 0) return rb_make_string(sc, "", 0, out);
        rb_handle str;
        RB_TRY(rb_make_string(sc, "", 0, &str));
        size_t got = 0;
        while (got < (size_t)length) {
            unsigned char tmp[8192];
            size_t want = (size_t)length - got < sizeof(tmp) ? (size_t)length - got : sizeof(tmp);
            int64_t n = 0;
            RB_TRY(io_nogvl_read(sc, NULL, fd, 0, tmp, want, &n));
            if (n == 0) break;
            RB_TRY(rb_string_append(sc, str, (const char *)tmp, (size_t)n));
            got += (size_t)n;
        }
        if (got == 0) return rb_make_nil(sc, out);
        *out = str;
        return RB_OK;
    }
    rb_handle str;
    RB_TRY(rb_make_string(sc, "", 0, &str));
    for (;;) {
        unsigned char tmp[8192];
        int64_t n = 0;
        RB_TRY(io_nogvl_read(sc, NULL, fd, 0, tmp, sizeof(tmp), &n));
        if (n == 0) break;
        RB_TRY(rb_string_append(sc, str, (const char *)tmp, (size_t)n));
    }
    *out = str;
    return RB_OK;
}

static rb_status io_fill_buf(rb_handle_scope *sc, rb_io_data *io, int *got_bytes) {
    unsigned char tmp[sizeof(io->rbuf)];
    int64_t n = 0;
    io->rpos = io->rlen = 0;
    RB_TRY(io_nogvl_read(sc, io, io->fd, io->nonreg, tmp, sizeof(tmp), &n));
    if (io->closed) return rb_gem_raise(sc, "IOError", "closed stream");
    if (n > 0) memcpy(io->rbuf, tmp, (size_t)n);
    io->rlen = (size_t)n;
    if (n == 0) io->eof = 1;
    if (got_bytes) *got_bytes = (int)n;
    return RB_OK;
}

/* ---- IO instance methods ---- */

static rb_status io_read(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    int64_t want = -1;
    int has_buf = 0;
    (void)ctx;
    if (argc > 2) return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    if (!(io->flags & RB_IO_READABLE)) return rb_gem_raise(sc, "IOError", "not opened for reading");
    if (argc >= 1) {
        rb_type_tag t;
        RB_TRY(rb_value_type(sc, args[0], &t));
        if (t != RB_TYPE_NIL) {
            RB_TRY(rb_to_integer(sc, args[0], &want));
            if (want < 0) return rb_gem_raise(sc, "ArgumentError", "negative length given");
        }
    }
    if (argc == 2) {
        rb_type_tag t;
        RB_TRY(rb_value_type(sc, args[1], &t));
        if (t != RB_TYPE_NIL) has_buf = 1;
    }
    rb_handle res = has_buf ? args[1] : (rb_handle){0};
    if (has_buf) RB_TRY(rb_string_resize(sc, res, 0, NULL));
    else RB_TRY(rb_make_string(sc, "", 0, &res));
    if (want == 0) { *out = res; return RB_OK; }
    size_t total = 0;
    if (io->rpos < io->rlen) {
        size_t avail = io->rlen - io->rpos;
        size_t take = (want >= 0 && (uint64_t)want < avail) ? (size_t)want : avail;
        RB_TRY(rb_string_append(sc, res, (const char *)(io->rbuf + io->rpos), take));
        io->rpos += take;
        total += take;
    }
    if (want >= 0) {
        while (total < (size_t)want) {
            unsigned char tmp[8192];
            size_t rem = (size_t)want - total;
            size_t chunk = rem < sizeof(tmp) ? rem : sizeof(tmp);
            int64_t n = 0;
            if (io->closed) return rb_gem_raise(sc, "IOError", "closed stream");
            RB_TRY(io_nogvl_read(sc, io, io->fd, io->nonreg, tmp, chunk, &n));
            if (n == 0) { io->eof = 1; break; }
            RB_TRY(rb_string_append(sc, res, (const char *)tmp, (size_t)n));
            total += (size_t)n;
        }
        if (total == 0) return rb_make_nil(sc, out);
        *out = res;
        return RB_OK;
    }
    /* Read until EOF */
    for (;;) {
        unsigned char tmp[8192];
        int64_t n = 0;
        if (io->closed) return rb_gem_raise(sc, "IOError", "closed stream");
        RB_TRY(io_nogvl_read(sc, io, io->fd, io->nonreg, tmp, sizeof(tmp), &n));
        if (n == 0) { io->eof = 1; break; }
        RB_TRY(rb_string_append(sc, res, (const char *)tmp, (size_t)n));
    }
    *out = res;
    return RB_OK;
}

static rb_status io_readpartial(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    int64_t maxlen = 0;
    (void)ctx;
    if (argc < 1 || argc > 2) return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    if (!(io->flags & RB_IO_READABLE)) return rb_gem_raise(sc, "IOError", "not opened for reading");
    RB_TRY(rb_to_integer(sc, args[0], &maxlen));
    if (maxlen < 0) return rb_gem_raise(sc, "ArgumentError", "negative length given");
    rb_handle res = (argc == 2) ? args[1] : (rb_handle){0};
    if (argc == 2) RB_TRY(rb_string_resize(sc, res, 0, NULL));
    else RB_TRY(rb_make_string(sc, "", 0, &res));
    if (maxlen == 0) { *out = res; return RB_OK; }
    if (io->rpos < io->rlen) {
        size_t avail = io->rlen - io->rpos;
        size_t take = (uint64_t)maxlen < avail ? (size_t)maxlen : avail;
        RB_TRY(rb_string_append(sc, res, (const char *)(io->rbuf + io->rpos), take));
        io->rpos += take;
        *out = res;
        return RB_OK;
    }
    unsigned char stack_buf[8192];
    unsigned char *cbuf = (size_t)maxlen <= sizeof(stack_buf) ? stack_buf : (unsigned char *)malloc((size_t)maxlen);
    if (!cbuf) return RB_OOM;
    int64_t n = 0;
    rb_status st = io_nogvl_read(sc, io, io->fd, io->nonreg, cbuf, (size_t)maxlen, &n);
    if (st == RB_OK && n == 0) {
        io->eof = 1;
        if (cbuf != stack_buf) free(cbuf);
        return rb_gem_raise(sc, "EOFError", "end of file reached");
    }
    if (st == RB_OK) st = rb_string_append(sc, res, (const char *)cbuf, (size_t)n);
    if (cbuf != stack_buf) free(cbuf);
    if (st != RB_OK) return st;
    *out = res;
    return RB_OK;
}

static rb_status io_read_record(rb_handle_scope *sc, rb_io_data *io, const char *sep, size_t slen,
                              int has_sep, int64_t limit, rb_handle *out, int *got_eof) {
    rb_handle line;
    RB_TRY(rb_make_string(sc, "", 0, &line));
    size_t total = 0;
    *got_eof = 0;
    for (;;) {
        if (io->rpos >= io->rlen) {
            int n = 0;
            RB_TRY(io_fill_buf(sc, io, &n));
            if (n == 0) {
                if (total == 0) { *got_eof = 1; return rb_make_nil(sc, out); }
                break;
            }
        }
        size_t avail = io->rlen - io->rpos;
        if (limit >= 0 && total + avail > (size_t)limit) avail = (size_t)limit - total;
        size_t take = avail;
        int done = 0;
        if (has_sep && slen == 1) {
            unsigned char *hit = memchr(io->rbuf + io->rpos, (unsigned char)sep[0], avail);
            if (hit) { take = (size_t)(hit - (io->rbuf + io->rpos)) + 1u; done = 1; }
        }
        if (take > 0) {
            RB_TRY(rb_string_append(sc, line, (const char *)(io->rbuf + io->rpos), take));
            io->rpos += take;
            total += take;
        }
        if (has_sep && slen > 1 && total >= slen) {
            const char *lp; size_t llen;
            RB_TRY(rb_string_view(sc, line, &lp, &llen));
            /* Only inspect matches ending in this chunk, including those
             * that span refills. Leave bytes after the first match unread. */
            size_t first = total - take >= slen ? total - take - slen + 1 : 0;
            for (size_t i = first; i <= llen - slen; ++i) {
                if (lp[i] != sep[0] || memcmp(lp + i, sep, slen) != 0) continue;
                size_t extra = llen - i - slen;
                if (extra) {
                    RB_TRY(rb_string_resize(sc, line, i + slen, NULL));
                    io->rpos -= extra;
                }
                done = 1;
                break;
            }
        }
        if (done || (limit >= 0 && total >= (size_t)limit)) break;
    }
    ++io->lineno;
    *out = line;
    return RB_OK;
}

/* io_fill_buf releases the GVL. Never carry borrowed Ruby bytes over it. */
static rb_status io_gets_impl(rb_handle_scope *sc, rb_io_data *io, const char *sep, size_t slen,
                              int has_sep, int64_t limit, rb_handle *out, int *got_eof) {
    char small[64];
    if (!has_sep) slen = 0;
    char *copy = slen <= sizeof(small) ? small : malloc(slen);
    if (!copy) return RB_OOM;
    if (slen) memcpy(copy, sep, slen);
    rb_status st = io_read_record(sc, io, copy, slen, has_sep, limit, out, got_eof);
    if (copy != small) free(copy);
    return st;
}

static rb_status io_gets(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    int raise_eof = (int)(uintptr_t)ctx;
    const char *sep = "\n"; size_t slen = 1;
    int has_sep = 1; int64_t limit = -1;
    if (argc > 2) return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    if (!(io->flags & RB_IO_READABLE)) return rb_gem_raise(sc, "IOError", "not opened for reading");
    if (argc == 1) {
        rb_type_tag t; RB_TRY(rb_value_type(sc, args[0], &t));
        if (t == RB_TYPE_NIL) has_sep = 0;
        else if (t == RB_TYPE_INTEGER) RB_TRY(rb_get_integer(sc, args[0], &limit));
        else RB_TRY(rb_string_view(sc, args[0], &sep, &slen));
    } else if (argc == 2) {
        rb_type_tag t; RB_TRY(rb_value_type(sc, args[0], &t));
        if (t == RB_TYPE_NIL) has_sep = 0;
        else RB_TRY(rb_string_view(sc, args[0], &sep, &slen));
        RB_TRY(rb_to_integer(sc, args[1], &limit));
        if (has_sep) RB_TRY(rb_string_view(sc, args[0], &sep, &slen));
    }
    int eof = 0;
    RB_TRY(io_gets_impl(sc, io, sep, slen, has_sep, limit, out, &eof));
    if (eof && raise_eof) return rb_gem_raise(sc, "EOFError", "end of file reached");
    return RB_OK;
}

static rb_status io_readlines(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    int each_mode = (int)(uintptr_t)ctx;
    int has_blk = 0;
    const char *sep = "\n"; size_t slen = 1; int has_sep = 1;
    if (argc > 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    if (each_mode && !has_blk) {
        rb_handle sym, eargs[2];
        RB_TRY(rb_make_symbol(sc, "each_line", 9, &sym));
        eargs[0] = sym; if (argc == 1) eargs[1] = args[0];
        return rb_call(sc, self, "to_enum", argc + 1, eargs, out);
    }
    RB_TRY(get_open_io(sc, self, &io));
    if (!(io->flags & RB_IO_READABLE)) return rb_gem_raise(sc, "IOError", "not opened for reading");
    if (argc == 1) {
        rb_type_tag t; RB_TRY(rb_value_type(sc, args[0], &t));
        if (t == RB_TYPE_NIL) has_sep = 0;
        else RB_TRY(rb_string_view(sc, args[0], &sep, &slen));
    }
    rb_handle arr = {0};
    if (!each_mode) RB_TRY(rb_make_array_cap(sc, 8, &arr));
    for (;;) {
        rb_handle_scope inner; rb_handle line, res; int eof = 0; rb_status st;
        if (argc == 1 && has_sep) RB_TRY(rb_string_view(sc, args[0], &sep, &slen));
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = io_gets_impl(&inner, io, sep, slen, has_sep, -1, &line, &eof);
        if (st == RB_OK && !eof)
            st = each_mode ? rb_yield(&inner, 1, &line, &res) : rb_array_push(&inner, arr, line);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
        if (eof) break;
    }
    *out = each_mode ? self : arr;
    return RB_OK;
}

static rb_status io_getbyte(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    int as_char = (int)(uintptr_t)ctx;
    (void)args;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    if (!(io->flags & RB_IO_READABLE)) return rb_gem_raise(sc, "IOError", "not opened for reading");
    if (io->rpos >= io->rlen) {
        int n = 0;
        RB_TRY(io_fill_buf(sc, io, &n));
        if (n == 0) return rb_make_nil(sc, out);
    }
    unsigned char b = io->rbuf[io->rpos++];
    if (as_char) { char c = (char)b; return rb_make_string(sc, &c, 1, out); }
    return rb_make_integer(sc, b, out);
}

static rb_status io_each_byte(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    int has_blk = 0;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
    if (!has_blk) {
        rb_handle sym;
        RB_TRY(rb_make_symbol(sc, "each_byte", 9, &sym));
        return rb_call(sc, self, "to_enum", 1, &sym, out);
    }
    RB_TRY(get_open_io(sc, self, &io));
    for (;;) {
        if (io->rpos >= io->rlen) {
            int n = 0;
            RB_TRY(io_fill_buf(sc, io, &n));
            if (n == 0) break;
        }
        unsigned char b = io->rbuf[io->rpos++];
        rb_handle_scope inner; rb_handle bh, res; rb_status st;
        RB_TRY(rb_scope_open(sc->state, &inner));
        st = rb_make_integer(&inner, b, &bh);
        if (st == RB_OK) st = rb_yield(&inner, 1, &bh, &res);
        rb_scope_close(&inner);
        if (st != RB_OK) return st;
    }
    *out = self;
    return RB_OK;
}

static rb_status io_write_val(rb_handle_scope *sc, rb_io_data *io, rb_handle val, size_t *written) {
    rb_type_tag tag; rb_handle s;
    RB_TRY(rb_value_type(sc, val, &tag));
    if (tag == RB_TYPE_STRING) s = val;
    else RB_TRY(rb_call(sc, val, "to_s", 0, NULL, &s));
    return io_write_handle_str(sc, io, io->fd, io->nonreg, s, written);
}

static rb_status io_write(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    int lshift = (int)(uintptr_t)ctx;
    size_t total = 0;
    if (lshift && argc != 1) return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    if (!(io->flags & RB_IO_WRITABLE)) return rb_gem_raise(sc, "IOError", "not opened for writing");
    for (uint32_t i = 0; i < argc; ++i) {
        size_t w = 0;
        RB_TRY(io_write_val(sc, io, args[i], &w));
        total += w;
    }
    if (lshift) { *out = self; return RB_OK; }
    return rb_make_integer(sc, (int64_t)total, out);
}

static rb_status io_puts_one(rb_handle_scope *sc, rb_io_data *io, rb_handle val) {
    rb_type_tag tag;
    RB_TRY(rb_value_type(sc, val, &tag));
    if (tag == RB_TYPE_ARRAY) {
        size_t len = 0;
        RB_TRY(rb_array_length(sc, val, &len));
        for (size_t i = 0; i < len; ++i) {
            rb_handle_scope inner; rb_handle elem; rb_status st;
            RB_TRY(rb_scope_open(sc->state, &inner));
            st = rb_array_get(&inner, val, i, &elem);
            if (st == RB_OK) st = io_puts_one(&inner, io, elem);
            rb_scope_close(&inner);
            if (st != RB_OK) return st;
        }
        return RB_OK;
    }
    rb_handle s; const char *p; size_t len; int needs_nl = 1;
    if (tag == RB_TYPE_NIL) {
        int64_t n = 0;
        return io_nogvl_write(sc, io, io->fd, io->nonreg, "\n", 1, &n);
    }
    if (tag == RB_TYPE_STRING) s = val;
    else RB_TRY(rb_call(sc, val, "to_s", 0, NULL, &s));
    RB_TRY(rb_string_view(sc, s, &p, &len));
    needs_nl = (len == 0 || p[len - 1] != '\n');
    if (len > 0) RB_TRY(io_write_handle_str(sc, io, io->fd, io->nonreg, s, NULL));
    if (needs_nl) {
        int64_t n = 0;
        RB_TRY(io_nogvl_write(sc, io, io->fd, io->nonreg, "\n", 1, &n));
    }
    return RB_OK;
}

static rb_status io_puts(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    (void)ctx;
    RB_TRY(get_open_io(sc, self, &io));
    if (!(io->flags & RB_IO_WRITABLE)) return rb_gem_raise(sc, "IOError", "not opened for writing");
    if (argc == 0) RB_TRY(rb_io_write_all_fd(sc, io->fd, "\n", 1, NULL));
    else for (uint32_t i = 0; i < argc; ++i) RB_TRY(io_puts_one(sc, io, args[i]));
    return rb_make_nil(sc, out);
}

static rb_status io_print(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    (void)ctx;
    RB_TRY(get_open_io(sc, self, &io));
    if (!(io->flags & RB_IO_WRITABLE)) return rb_gem_raise(sc, "IOError", "not opened for writing");
    for (uint32_t i = 0; i < argc; ++i) RB_TRY(io_write_val(sc, io, args[i], NULL));
    return rb_make_nil(sc, out);
}

static rb_status io_close(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    void *ptr = NULL;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_data(sc, self, &rb_io_data_type, &ptr, NULL));
    RB_TRY(rb_io_close_data(sc, (rb_io_data *)ptr));
    return rb_make_nil(sc, out);
}

static rb_status io_closed_p(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    void *ptr = NULL;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_data(sc, self, &rb_io_data_type, &ptr, NULL));
    rb_io_data *io = (rb_io_data *)ptr;
    return rb_make_bool(sc, !io || io->closed || io->fd < 0, out);
}

static rb_status io_eof_p(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    if (io->rpos < io->rlen) return rb_make_bool(sc, 0, out);
    if (io->eof) return rb_make_bool(sc, 1, out);
    int n = 0;
    RB_TRY(io_fill_buf(sc, io, &n));
    return rb_make_bool(sc, n == 0, out);
}

static rb_status io_pos(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                        const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    int64_t pos = (int64_t)RB_LSEEK(io->fd, 0, SEEK_CUR);
    if (pos < 0) return rb_io_raise_errno(sc, errno, NULL);
    pos -= (int64_t)(io->rlen - io->rpos);
    return rb_make_integer(sc, pos, out);
}

static rb_status io_seek(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    int64_t off = 0, whence = SEEK_SET;
    int set_pos = (int)(uintptr_t)ctx;
    if (set_pos ? (argc != 1) : (argc < 1 || argc > 2))
        return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    RB_TRY(rb_to_integer(sc, args[0], &off));
    if (!set_pos && argc == 2) RB_TRY(rb_to_integer(sc, args[1], &whence));
    if (whence == SEEK_CUR && io->rpos < io->rlen) off -= (int64_t)(io->rlen - io->rpos);
    io->rpos = io->rlen = 0;
    io->eof = 0;
    int64_t r = (int64_t)RB_LSEEK(io->fd, off, (int)whence);
    if (r < 0) return rb_io_raise_errno(sc, errno, NULL);
    return rb_make_integer(sc, set_pos ? off : 0, out);
}

static rb_status io_rewind(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    io->rpos = io->rlen = 0; io->eof = 0; io->lineno = 0;
    if (RB_LSEEK(io->fd, 0, SEEK_SET) < 0) return rb_io_raise_errno(sc, errno, NULL);
    return rb_make_integer(sc, 0, out);
}

static rb_status io_simple(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    int op = (int)(uintptr_t)ctx; /* 0=fileno, 1=flush, 2=fsync, 3=binmode, 4=binmode?, 5=sync, 6=sync=, 7=isatty, 8=lineno */
    if (op == 6 ? (argc != 1) : (argc != 0))
        return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    switch (op) {
    case 0: return rb_make_integer(sc, io->fd, out);
    case 1: *out = self; return RB_OK;
    case 2:
#ifdef _WIN32
        if (_commit(io->fd) < 0) return rb_io_raise_errno(sc, errno, NULL);
#else
        if (fsync(io->fd) < 0) return rb_io_raise_errno(sc, errno, NULL);
#endif
        return rb_make_integer(sc, 0, out);
    case 3:
        io->flags |= RB_IO_BINARY;
#ifdef _WIN32
        (void)_setmode(io->fd, _O_BINARY);
#endif
        *out = self;
        return RB_OK;
    case 4: return rb_make_bool(sc, (io->flags & RB_IO_BINARY) != 0, out);
    case 5: return rb_make_bool(sc, io->sync != 0, out);
    case 6: {
        int tr = 0; RB_TRY(rb_is_truthy(sc, args[0], &tr));
        io->sync = tr;
        return rb_make_bool(sc, tr, out);
    }
    case 7: return rb_make_bool(sc, RB_ISATTY(io->fd) != 0, out);
    default: return rb_make_integer(sc, io->lineno, out);
    }
}

/* ---- IO class methods (IO.read, IO.binread, IO.write, IO.binwrite, IO.pipe, IO.select) ---- */

static rb_status io_cls_read(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    int bin = (int)(uintptr_t)ctx;
    int64_t length = -1, offset = 0;
    const char *p; size_t plen;
    char path[4096];
    (void)self;
    if (argc < 1 || argc > 3) return rb_gem_arity_error(sc);
    RB_TRY(rb_string_view(sc, args[0], &p, &plen));
    if (plen == 0 || plen >= sizeof(path) || memchr(p, 0, plen))
        return rb_gem_raise(sc, "ArgumentError", "invalid path");
    memcpy(path, p, plen); path[plen] = '\0';
    if (argc >= 2) {
        rb_type_tag t; RB_TRY(rb_value_type(sc, args[1], &t));
        if (t != RB_TYPE_NIL) {
            RB_TRY(rb_to_integer(sc, args[1], &length));
            if (length < 0) return rb_gem_raise(sc, "ArgumentError", "negative length");
        }
    }
    if (argc == 3) {
        rb_type_tag t; RB_TRY(rb_value_type(sc, args[2], &t));
        if (t != RB_TYPE_NIL) RB_TRY(rb_to_integer(sc, args[2], &offset));
    }
    int fd = -1;
    RB_TRY(rb_io_open_path(sc, path, RB_O_RDONLY | (bin ? RB_O_BINARY : 0), 0, &fd));
    rb_status st = rb_io_read_all_fd(sc, fd, length, offset, out);
    (void)RB_CLOSE(fd);
    return st;
}

static rb_status io_cls_write(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    int bin = (int)(uintptr_t)ctx;
    const char *p; size_t plen; char path[4096];
    int64_t offset = -1;
    (void)self;
    if (argc < 2 || argc > 3) return rb_gem_arity_error(sc);
    RB_TRY(rb_string_view(sc, args[0], &p, &plen));
    if (plen == 0 || plen >= sizeof(path) || memchr(p, 0, plen))
        return rb_gem_raise(sc, "ArgumentError", "invalid path");
    memcpy(path, p, plen); path[plen] = '\0';
    if (argc == 3) RB_TRY(rb_to_integer(sc, args[2], &offset));
    rb_handle data_h; rb_type_tag dt;
    RB_TRY(rb_value_type(sc, args[1], &dt));
    if (dt == RB_TYPE_STRING) data_h = args[1];
    else RB_TRY(rb_call(sc, args[1], "to_s", 0, NULL, &data_h));
    const char *dp; size_t dlen;
    RB_TRY(rb_string_view(sc, data_h, &dp, &dlen));
    int oflags = RB_O_WRONLY | RB_O_CREAT | (offset >= 0 ? 0 : RB_O_TRUNC) | (bin ? RB_O_BINARY : 0);
    int fd = -1;
    RB_TRY(rb_io_open_path(sc, path, oflags, RB_OPEN_PERM, &fd));
    if (offset > 0 && RB_LSEEK(fd, offset, SEEK_SET) < 0) {
        int e = errno; (void)RB_CLOSE(fd); return rb_io_raise_errno(sc, e, path);
    }
    size_t written = 0;
    (void)dp; (void)dlen;
    rb_status st = io_write_handle_str(sc, NULL, fd, 0, data_h, &written);
    if (RB_CLOSE(fd) < 0 && st == RB_OK) return rb_io_raise_errno(sc, errno, path);
    if (st != RB_OK) return st;
    return rb_make_integer(sc, (int64_t)written, out);
}

static rb_status io_cls_pipe(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    int fds[2];
    int has_blk = 0;
    (void)args; (void)ctx;
    if (argc != 0) return rb_gem_arity_error(sc);
    RB_TRY(rb_block_given(sc, &has_blk));
#ifdef _WIN32
    if (_pipe(fds, 4096, _O_BINARY) < 0) return rb_io_raise_errno(sc, errno, NULL);
#else
    if (pipe(fds) < 0) return rb_io_raise_errno(sc, errno, NULL);
#endif
    rb_handle r_io, w_io, pair[2];
    rb_status st = rb_io_wrap_fd(sc, self, &rb_io_data_type, fds[0], RB_IO_READABLE | RB_IO_BINARY, 1, &r_io);
    if (st != RB_OK) { (void)RB_CLOSE(fds[0]); (void)RB_CLOSE(fds[1]); return st; }
    st = rb_io_wrap_fd(sc, self, &rb_io_data_type, fds[1], RB_IO_WRITABLE | RB_IO_BINARY, 1, &w_io);
    if (st != RB_OK) { (void)RB_CLOSE(fds[1]); return st; }
    pair[0] = r_io; pair[1] = w_io;
    if (has_blk) {
        st = rb_yield(sc, 2, pair, out);
        void *rp = NULL, *wp = NULL;
        if (rb_get_data(sc, r_io, &rb_io_data_type, &rp, NULL) == RB_OK) (void)rb_io_close_data(sc, (rb_io_data *)rp);
        if (rb_get_data(sc, w_io, &rb_io_data_type, &wp, NULL) == RB_OK) (void)rb_io_close_data(sc, (rb_io_data *)wp);
        return st;
    }
    return rb_make_array(sc, 2, pair, out);
}

#ifndef _WIN32
typedef struct {
    struct pollfd *pfds;
    nfds_t nfds;
    int timeout_ms;
    int ret;
    int err;
} io_poll_req;

static void *io_poll_nogvl_fn(void *arg) {
    io_poll_req *req = (io_poll_req *)arg;
    int pr;
    do { pr = poll(req->pfds, req->nfds, req->timeout_ms); }
    while (pr < 0 && errno == EINTR);
    req->ret = pr;
    req->err = (pr < 0) ? errno : 0;
    return NULL;
}
#else
typedef struct {
    HANDLE ev;
    DWORD ms;
} io_win_wait_req;

static void *io_win_wait_nogvl_fn(void *arg) {
    io_win_wait_req *req = (io_win_wait_req *)arg;
    (void)WaitForSingleObject(req->ev, req->ms);
    return NULL;
}
static void io_win_event_unblock(void *arg) {
    HANDLE ev = *(HANDLE *)arg;
    if (ev) (void)SetEvent(ev);
}
#endif

static rb_status io_cls_select(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    (void)self; (void)ctx;
    if (argc < 1 || argc > 4) return rb_gem_arity_error(sc);
    int timeout_ms = -1;
    if (argc == 4) {
        rb_type_tag tt; RB_TRY(rb_value_type(sc, args[3], &tt));
        if (tt != RB_TYPE_NIL) {
            double sec = 0.0;
            RB_TRY(rb_get_number(sc, args[3], &sec));
            if (sec < 0.0) return rb_gem_raise(sc, "ArgumentError", "time interval must not be negative");
            timeout_ms = (int)(sec * 1000.0);
        }
    }
    size_t rcnt = 0, wcnt = 0;
    rb_type_tag rt = RB_TYPE_NIL, wt = RB_TYPE_NIL;
    RB_TRY(rb_value_type(sc, args[0], &rt));
    if (rt == RB_TYPE_ARRAY) RB_TRY(rb_array_length(sc, args[0], &rcnt));
    if (argc >= 2) {
        RB_TRY(rb_value_type(sc, args[1], &wt));
        if (wt == RB_TYPE_ARRAY) RB_TRY(rb_array_length(sc, args[1], &wcnt));
    }
    rb_handle r_out, w_out, e_out;
    RB_TRY(rb_make_array(sc, 0, NULL, &r_out));
    RB_TRY(rb_make_array(sc, 0, NULL, &w_out));
    RB_TRY(rb_make_array(sc, 0, NULL, &e_out));
    int ready = 0;
#ifndef _WIN32
    size_t total = rcnt + wcnt;
    int wfd[2] = { -1, -1 };
    int has_wake = (timeout_ms != 0) && io_make_wake_pipe(wfd);
    if (total == 0) {
        if (timeout_ms > 0) {
            struct pollfd wp = { has_wake ? wfd[0] : -1, POLLIN, 0 };
            io_poll_req req = { has_wake ? &wp : NULL, has_wake ? 1u : 0u, timeout_ms, 0, 0 };
            rb_status st = rb_nogvl(sc, io_poll_nogvl_fn, &req,
                                    has_wake ? io_pipe_unblock : NULL,
                                    has_wake ? &wfd[1] : NULL, NULL);
            if (has_wake) { (void)close(wfd[0]); (void)close(wfd[1]); }
            if (st != RB_OK) return st;
        } else if (has_wake) {
            (void)close(wfd[0]); (void)close(wfd[1]);
        }
        return rb_make_nil(sc, out);
    }
    struct pollfd *pfds = (struct pollfd *)calloc(total + (has_wake ? 1u : 0u), sizeof(*pfds));
    if (!pfds) {
        if (has_wake) { (void)close(wfd[0]); (void)close(wfd[1]); }
        return RB_OOM;
    }
    int pre_ready = 0;
    for (size_t i = 0; i < rcnt; ++i) {
        rb_handle item; rb_io_data *io = NULL;
        rb_status st = rb_array_get(sc, args[0], i, &item);
        if (st == RB_OK) st = get_open_io(sc, item, &io);
        if (st != RB_OK) {
            free(pfds);
            if (has_wake) { (void)close(wfd[0]); (void)close(wfd[1]); }
            return st;
        }
        pfds[i].fd = io->fd;
        pfds[i].events = POLLIN;
        if (io->rpos < io->rlen) pre_ready = 1;
    }
    for (size_t i = 0; i < wcnt; ++i) {
        rb_handle item; rb_io_data *io = NULL;
        rb_status st = rb_array_get(sc, args[1], i, &item);
        if (st == RB_OK) st = get_open_io(sc, item, &io);
        if (st != RB_OK) {
            free(pfds);
            if (has_wake) { (void)close(wfd[0]); (void)close(wfd[1]); }
            return st;
        }
        pfds[rcnt + i].fd = io->fd;
        pfds[rcnt + i].events = POLLOUT;
    }
    if (has_wake) {
        pfds[total].fd = wfd[0];
        pfds[total].events = POLLIN;
    }
    io_poll_req req = {
        pfds, (nfds_t)(total + (has_wake && !pre_ready ? 1u : 0u)),
        pre_ready ? 0 : timeout_ms, 0, 0
    };
    rb_status nst = rb_nogvl(sc, io_poll_nogvl_fn, &req,
                             (has_wake && !pre_ready) ? io_pipe_unblock : NULL,
                             (has_wake && !pre_ready) ? &wfd[1] : NULL, NULL);
    if (has_wake) { (void)close(wfd[0]); (void)close(wfd[1]); }
    if (nst != RB_OK) { free(pfds); return nst; }
    if (req.ret < 0) { int e = req.err; free(pfds); return rb_io_raise_errno(sc, e, NULL); }
    for (size_t i = 0; i < rcnt; ++i) {
        rb_handle item; rb_io_data *io = NULL;
        rb_status st = rb_array_get(sc, args[0], i, &item);
        if (st == RB_OK) st = get_open_io(sc, item, &io);
        if (st != RB_OK) { free(pfds); return st; }
        if (io->rpos < io->rlen || (pfds[i].revents & (POLLIN | POLLHUP | POLLERR))) {
            st = rb_array_push(sc, r_out, item);
            if (st != RB_OK) { free(pfds); return st; }
            ++ready;
        }
    }
    for (size_t i = 0; i < wcnt; ++i) {
        if (pfds[rcnt + i].revents & (POLLOUT | POLLERR)) {
            rb_handle item;
            rb_status st = rb_array_get(sc, args[1], i, &item);
            if (st == RB_OK) st = rb_array_push(sc, w_out, item);
            if (st != RB_OK) { free(pfds); return st; }
            ++ready;
        }
    }
    free(pfds);
#else
    /* Portable Win32 fallback: check buffered reads, pipe peek, and writable fds. */
    for (size_t i = 0; i < rcnt; ++i) {
        rb_handle item; rb_io_data *io = NULL;
        RB_TRY(rb_array_get(sc, args[0], i, &item));
        RB_TRY(get_open_io(sc, item, &io));
        int ok = io->rpos < io->rlen;
        if (!ok) {
            HANDLE h = (HANDLE)_get_osfhandle(io->fd);
            DWORD avail = 0;
            if (h != INVALID_HANDLE_VALUE && PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL))
                ok = (avail > 0);
            else ok = 1;
        }
        if (ok) { RB_TRY(rb_array_push(sc, r_out, item)); ++ready; }
    }
    for (size_t i = 0; i < wcnt; ++i) {
        rb_handle item; rb_io_data *io = NULL;
        RB_TRY(rb_array_get(sc, args[1], i, &item));
        RB_TRY(get_open_io(sc, item, &io));
        RB_TRY(rb_array_push(sc, w_out, item)); ++ready;
    }
    if (!ready && timeout_ms > 0) {
        HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
        if (ev) {
            io_win_wait_req wreq = { ev, (DWORD)timeout_ms };
            rb_status wst = rb_nogvl(sc, io_win_wait_nogvl_fn, &wreq, io_win_event_unblock, &ev, NULL);
            (void)CloseHandle(ev);
            if (wst != RB_OK) return wst;
        }
    }
#endif
    if (!ready) return rb_make_nil(sc, out);
    rb_handle tri[3] = { r_out, w_out, e_out };
    return rb_make_array(sc, 3, tri, out);
}

/* ---- sprintf / format ---- */

rb_status rb_io_sprintf(rb_handle_scope *sc, const char *fmt, size_t flen,
                        uint32_t argc, const rb_handle *args, rb_handle *out) {
    rb_handle acc;
    RB_TRY(rb_make_string(sc, "", 0, &acc));
    size_t i = 0; uint32_t ai = 0;
    while (i < flen) {
        if (fmt[i] != '%') {
            size_t start = i;
            while (i < flen && fmt[i] != '%') ++i;
            RB_TRY(rb_string_append(sc, acc, fmt + start, i - start));
            continue;
        }
        size_t spec_start = i++;
        if (i < flen && fmt[i] == '%') {
            RB_TRY(rb_string_append(sc, acc, "%", 1));
            ++i;
            continue;
        }
        char spec[64]; size_t sp = 0;
        spec[sp++] = '%';
        while (i < flen && strchr("-+ 0#", fmt[i]) && sp + 8 < sizeof(spec)) spec[sp++] = fmt[i++];
        while (i < flen && isdigit((unsigned char)fmt[i]) && sp + 8 < sizeof(spec)) spec[sp++] = fmt[i++];
        if (i < flen && fmt[i] == '.' && sp + 8 < sizeof(spec)) {
            spec[sp++] = fmt[i++];
            while (i < flen && isdigit((unsigned char)fmt[i]) && sp + 8 < sizeof(spec)) spec[sp++] = fmt[i++];
        }
        if (i >= flen) return rb_gem_raise(sc, "ArgumentError", "malformed format string");
        char conv = fmt[i++];
        if (ai >= argc) return rb_gem_raise(sc, "ArgumentError", "too few arguments");
        rb_handle arg = args[ai++];
        char buf[512];
        if (conv == 's') {
            rb_handle s; const char *vp; size_t vlen;
            rb_type_tag t; RB_TRY(rb_value_type(sc, arg, &t));
            if (t == RB_TYPE_STRING) s = arg;
            else RB_TRY(rb_call(sc, arg, "to_s", 0, NULL, &s));
            RB_TRY(rb_string_view(sc, s, &vp, &vlen));
            if (sp == 1) { RB_TRY(rb_string_append(sc, acc, vp, vlen)); }
            else {
                spec[sp++] = '.'; spec[sp++] = '*'; spec[sp++] = 's'; spec[sp] = '\0';
                /* Replace width/prec cleanly if prec wasn't given. */
                (void)spec_start;
                int n = snprintf(buf, sizeof(buf), "%.*s", (int)vlen, vp);
                if (n > 0) RB_TRY(rb_string_append(sc, acc, buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1));
            }
        } else if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
            int64_t v = 0;
            RB_TRY(rb_to_integer(sc, arg, &v));
            spec[sp++] = 'l'; spec[sp++] = 'l'; spec[sp++] = conv; spec[sp] = '\0';
            int n = (conv == 'd' || conv == 'i') ? snprintf(buf, sizeof(buf), spec, (long long)v)
                                                 : snprintf(buf, sizeof(buf), spec, (unsigned long long)v);
            if (n > 0) RB_TRY(rb_string_append(sc, acc, buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1));
        } else if (conv == 'b' || conv == 'B') {
            int64_t v = 0;
            RB_TRY(rb_to_integer(sc, arg, &v));
            uint64_t u = (uint64_t)v;
            char bbuf[68]; size_t bp = sizeof(bbuf);
            if (u == 0) bbuf[--bp] = '0';
            else while (u) { bbuf[--bp] = (char)('0' + (u & 1u)); u >>= 1; }
            RB_TRY(rb_string_append(sc, acc, bbuf + bp, sizeof(bbuf) - bp));
        } else if (conv == 'f' || conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G') {
            double d = 0.0;
            RB_TRY(rb_get_number(sc, arg, &d));
            spec[sp++] = conv; spec[sp] = '\0';
            int n = snprintf(buf, sizeof(buf), spec, d);
            if (n > 0) RB_TRY(rb_string_append(sc, acc, buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1));
        } else if (conv == 'c') {
            rb_type_tag t; RB_TRY(rb_value_type(sc, arg, &t));
            if (t == RB_TYPE_INTEGER) {
                int64_t v = 0; RB_TRY(rb_get_integer(sc, arg, &v));
                char ch = (char)(unsigned char)v;
                RB_TRY(rb_string_append(sc, acc, &ch, 1));
            } else {
                const char *vp; size_t vlen;
                RB_TRY(rb_string_view(sc, arg, &vp, &vlen));
                if (vlen > 0) RB_TRY(rb_string_append(sc, acc, vp, 1));
            }
        } else {
            return rb_gem_raise(sc, "ArgumentError", "unsupported format specifier");
        }
    }
    *out = acc;
    return RB_OK;
}

static rb_status io_printf(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    rb_io_data *io = NULL;
    const char *fp; size_t flen; rb_handle s;
    (void)ctx;
    if (argc < 1) return rb_gem_arity_error(sc);
    RB_TRY(get_open_io(sc, self, &io));
    if (!(io->flags & RB_IO_WRITABLE)) return rb_gem_raise(sc, "IOError", "not opened for writing");
    RB_TRY(rb_string_view(sc, args[0], &fp, &flen));
    char *fcopy = flen ? (char *)malloc(flen) : NULL;
    if (flen && !fcopy) return RB_OOM;
    if (flen) memcpy(fcopy, fp, flen);
    rb_status st = rb_io_sprintf(sc, fcopy ? fcopy : "", flen, argc - 1, args + 1, &s);
    free(fcopy);
    if (st != RB_OK) return st;
    RB_TRY(io_write_val(sc, io, s, NULL));
    return rb_make_nil(sc, out);
}

/* ---- Kernel I/O helpers on Object ---- */

static rb_status kernel_puts(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle target;
    const char *gname = (const char *)ctx;
    (void)self;
    RB_TRY(rb_get_global(sc, gname, &target));
    return rb_call(sc, target, "puts", argc, args, out);
}

static rb_status kernel_print(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle target;
    (void)self; (void)ctx;
    RB_TRY(rb_get_global(sc, "$stdout", &target));
    return rb_call(sc, target, "print", argc, args, out);
}

static rb_status kernel_printf(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle target;
    (void)self; (void)ctx;
    RB_TRY(rb_get_global(sc, "$stdout", &target));
    return rb_call(sc, target, "printf", argc, args, out);
}

static rb_status kernel_sprintf(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *ctx) {
    const char *fp; size_t flen;
    (void)self; (void)ctx;
    if (argc < 1) return rb_gem_arity_error(sc);
    RB_TRY(rb_string_view(sc, args[0], &fp, &flen));
    char *fcopy = flen ? (char *)malloc(flen) : NULL;
    if (flen && !fcopy) return RB_OOM;
    if (flen) memcpy(fcopy, fp, flen);
    rb_status st = rb_io_sprintf(sc, fcopy ? fcopy : "", flen, argc - 1, args + 1, out);
    free(fcopy);
    return st;
}

static rb_status kernel_p(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle target, ignored;
    (void)self; (void)ctx;
    RB_TRY(rb_get_global(sc, "$stdout", &target));
    for (uint32_t i = 0; i < argc; ++i)
        RB_TRY(rb_call(sc, target, "puts", 1, &args[i], &ignored));
    if (argc == 0) return rb_make_nil(sc, out);
    if (argc == 1) { *out = args[0]; return RB_OK; }
    return rb_make_array(sc, argc, args, out);
}

static rb_status kernel_gets(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    rb_handle target;
    (void)self; (void)ctx;
    RB_TRY(rb_get_global(sc, "$stdin", &target));
    return rb_call(sc, target, "gets", argc, args, out);
}

rb_status rb_gem_io_init(rb_handle_scope *sc) {
    static const char *const errnos[] = {
        "ENOENT", "EACCES", "EEXIST", "EISDIR", "ENOTDIR", "EINVAL",
        "EPIPE", "EAGAIN", "EWOULDBLOCK", "EINTR", "EBADF", "EMFILE", "ENOSPC"
    };
    rb_handle std_err, io_err, eof_err, sys_err, errno_mod, io_cls, obj, v;
    rb_handle stdin_h, stdout_h, stderr_h;

    RB_TRY(rb_get_constant(sc, NULL, "StandardError", &std_err));
    RB_TRY(rb_get_constant(sc, NULL, "Object", &obj));
    RB_TRY(rb_define_class(sc, NULL, "IOError", &std_err, &io_err));
    RB_TRY(rb_define_class(sc, NULL, "EOFError", &io_err, &eof_err));
    RB_TRY(rb_define_class(sc, NULL, "SystemCallError", &std_err, &sys_err));
    RB_TRY(rb_define_module(sc, NULL, "Errno", &errno_mod));
    for (size_t i = 0; i < sizeof(errnos) / sizeof(*errnos); ++i) {
        rb_handle ec;
        RB_TRY(rb_define_class(sc, &errno_mod, errnos[i], &sys_err, &ec));
    }

    RB_TRY(rb_define_class(sc, NULL, "IO", NULL, &io_cls));
    RB_TRY(rb_make_integer(sc, SEEK_SET, &v)); RB_TRY(rb_define_constant(sc, &io_cls, "SEEK_SET", v));
    RB_TRY(rb_make_integer(sc, SEEK_CUR, &v)); RB_TRY(rb_define_constant(sc, &io_cls, "SEEK_CUR", v));
    RB_TRY(rb_make_integer(sc, SEEK_END, &v)); RB_TRY(rb_define_constant(sc, &io_cls, "SEEK_END", v));

    RB_TRY(rb_define_method(sc, io_cls, "read", io_read, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "readpartial", io_readpartial, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "sysread", io_readpartial, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "gets", io_gets, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, io_cls, "readline", io_gets, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, io_cls, "readlines", io_readlines, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, io_cls, "each_line", io_readlines, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, io_cls, "each", io_readlines, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, io_cls, "getbyte", io_getbyte, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, io_cls, "getc", io_getbyte, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, io_cls, "each_byte", io_each_byte, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "write", io_write, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, io_cls, "syswrite", io_write, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, io_cls, "<<", io_write, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, io_cls, "puts", io_puts, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "print", io_print, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "printf", io_printf, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "close", io_close, NULL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "closed?", io_closed_p, NULL, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_method(sc, io_cls, "eof", io_eof_p, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "eof?", io_eof_p, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "pos", io_pos, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "tell", io_pos, NULL));
    RB_TRY(rb_define_method(sc, io_cls, "pos=", io_seek, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, io_cls, "seek", io_seek, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, io_cls, "rewind", io_rewind, NULL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "fileno", io_simple, (void *)(uintptr_t)0, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "to_i", io_simple, (void *)(uintptr_t)0, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "flush", io_simple, (void *)(uintptr_t)1, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_method(sc, io_cls, "fsync", io_simple, (void *)(uintptr_t)2));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "binmode", io_simple, (void *)(uintptr_t)3, 0, 0, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_ANY_VAL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "binmode?", io_simple, (void *)(uintptr_t)4, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "sync", io_simple, (void *)(uintptr_t)5, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "sync=", io_simple, (void *)(uintptr_t)6, 1, 1, RB_LEAF_MUTATES_SELF, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "isatty", io_simple, (void *)(uintptr_t)7, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "tty?", io_simple, (void *)(uintptr_t)7, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_BOOL_VAL));
    RB_TRY(rb_define_leaf_method(sc, io_cls, "lineno", io_simple, (void *)(uintptr_t)8, 0, 0, RB_LEAF_READ_ONLY, RB_LEAF_RET_INT_VAL));

    RB_TRY(rb_define_singleton_method(sc, io_cls, "read", io_cls_read, (void *)(uintptr_t)0));
    RB_TRY(rb_define_singleton_method(sc, io_cls, "binread", io_cls_read, (void *)(uintptr_t)1));
    RB_TRY(rb_define_singleton_method(sc, io_cls, "write", io_cls_write, (void *)(uintptr_t)0));
    RB_TRY(rb_define_singleton_method(sc, io_cls, "binwrite", io_cls_write, (void *)(uintptr_t)1));
    RB_TRY(rb_define_singleton_method(sc, io_cls, "pipe", io_cls_pipe, NULL));
    RB_TRY(rb_define_singleton_method(sc, io_cls, "select", io_cls_select, NULL));

    RB_TRY(rb_io_wrap_fd(sc, io_cls, &rb_io_data_type, 0, RB_IO_READABLE, 0, &stdin_h));
    RB_TRY(rb_io_wrap_fd(sc, io_cls, &rb_io_data_type, 1, RB_IO_WRITABLE, 0, &stdout_h));
    RB_TRY(rb_io_wrap_fd(sc, io_cls, &rb_io_data_type, 2, RB_IO_WRITABLE, 0, &stderr_h));
    RB_TRY(rb_define_constant(sc, NULL, "STDIN", stdin_h));
    RB_TRY(rb_define_constant(sc, NULL, "STDOUT", stdout_h));
    RB_TRY(rb_define_constant(sc, NULL, "STDERR", stderr_h));
    RB_TRY(rb_define_global(sc, "$stdin", stdin_h));
    RB_TRY(rb_define_global(sc, "$stdout", stdout_h));
    RB_TRY(rb_define_global(sc, "$stderr", stderr_h));

    RB_TRY(rb_define_method(sc, obj, "puts", kernel_puts, (void *)"$stdout"));
    RB_TRY(rb_define_method(sc, obj, "warn", kernel_puts, (void *)"$stderr"));
    RB_TRY(rb_define_method(sc, obj, "print", kernel_print, NULL));
    RB_TRY(rb_define_method(sc, obj, "printf", kernel_printf, NULL));
    RB_TRY(rb_define_method(sc, obj, "sprintf", kernel_sprintf, NULL));
    RB_TRY(rb_define_method(sc, obj, "format", kernel_sprintf, NULL));
    RB_TRY(rb_define_method(sc, obj, "p", kernel_p, NULL));
    return rb_define_method(sc, obj, "gets", kernel_gets, NULL);
}
