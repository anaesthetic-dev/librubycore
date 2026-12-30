/* Shared gem header between gems/io and gems/file. Uses only ruby_core.h. */
#ifndef RB_GEM_IO_H
#define RB_GEM_IO_H
#include <ruby_core.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RB_IO_READABLE = 1u << 0,
    RB_IO_WRITABLE = 1u << 1,
    RB_IO_BINARY   = 1u << 2,
    RB_IO_APPEND   = 1u << 3
};

typedef struct rb_io_data {
    int fd;
    int refs;
    unsigned flags;
    int closed;
    int autoclose;
    int sync;
    int eof;
    int nonreg;
    int64_t lineno;
    unsigned char rbuf[4096];
    size_t rpos, rlen;
} rb_io_data;

extern const rb_data_type rb_io_data_type;

void rb_io_release_data(void *ptr);
rb_status rb_io_raise_errno(rb_handle_scope *sc, int errnum, const char *detail);
rb_status rb_io_wrap_fd(rb_handle_scope *sc, rb_handle klass, const rb_data_type *dtype,
                        int fd, unsigned flags, int autoclose, rb_handle *out);
int rb_io_parse_mode(const char *mode, size_t len, unsigned *io_flags, int *os_flags);
rb_status rb_io_open_path(rb_handle_scope *sc, const char *path, int os_flags, int perm, int *fd_out);
rb_status rb_io_close_data(rb_handle_scope *sc, rb_io_data *io);
rb_status rb_io_read_all_fd(rb_handle_scope *sc, int fd, int64_t length, int64_t offset, rb_handle *out);
rb_status rb_io_write_all_fd(rb_handle_scope *sc, int fd, const char *buf, size_t len, size_t *written);
rb_status rb_io_sprintf(rb_handle_scope *sc, const char *fmt, size_t flen,
                        uint32_t argc, const rb_handle *args, rb_handle *out);

#endif
