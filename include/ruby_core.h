#ifndef RUBY_CORE_H
#define RUBY_CORE_H
#include <stddef.h>
#include <stdint.h>

typedef struct rb_state rb_state;
typedef enum rb_status {
    RB_OK, RB_EXCEPTION, RB_TRANSFER, RB_OOM, RB_LIMIT, RB_BUSY, RB_BAD_HANDLE
} rb_status;
typedef struct rb_handle {
    rb_state *state;
    uint64_t serial;
    uint32_t index, reserved;
} rb_handle;
typedef struct rb_handle_scope {
    rb_state *state;
    uint64_t token, previous_token;
    uint32_t base, depth;
} rb_handle_scope;
typedef void *(*rb_allocator)(void *, void *, size_t, size_t);
typedef struct rb_config { rb_allocator allocator; void *context; size_t heap_limit; } rb_config;
typedef struct rb_stats {
    size_t heap_bytes, peak_bytes;
    uint64_t collections, instructions, stack_growths;
} rb_stats;
typedef rb_status (*rb_native_function)(rb_handle_scope *, rb_handle receiver,
    uint32_t argc, const rb_handle *arguments, rb_handle *result, void *context);

/* Scopes are LIFO. API operations require the current open scope, which may use
 * handles retained by any still-open outer scope of the same state. */
rb_status rb_open(const rb_config *config, rb_state **out);
void rb_close(rb_state *s);
rb_status rb_scope_open(rb_state *s, rb_handle_scope *scope);
rb_status rb_scope_close(rb_handle_scope *scope);
/* Evaluation/calls permit result to alias an input handle. Before a result slot
 * is reserved, failures leave *result unchanged. After reservation, it receives
 * a rooted value, exception, or transfer value according to the returned status.
 * A pending RB_TRANSFER must propagate through a native callback unchanged.
 * Ruby Fiber resume/yield is supported from an outer driver. During synchronous
 * native-callback reentry, a fiber switch raises FiberError. */
rb_status rb_eval(rb_handle_scope *scope, const char *source, size_t length,
                  const rb_handle *binding, rb_handle *result);
/* As rb_eval, with a filename and starting line for exception backtraces. */
rb_status rb_eval_named(rb_handle_scope *scope,const char *source,size_t length,const char *filename,
                        int64_t first_line,const rb_handle *binding,rb_handle *result);
rb_status rb_call(rb_handle_scope *scope, rb_handle receiver, const char *method,
                  uint32_t argc, const rb_handle *arguments, rb_handle *result);
rb_status rb_get_integer(rb_handle_scope *scope, rb_handle value, int64_t *out);
/* Copies a Float's binary64 value; no Ruby conversion callback is invoked. */
rb_status rb_get_float(rb_handle_scope *scope, rb_handle value, double *out);
/* Copies exact String bytes (or an exception's message), with no terminator.
 * RB_LIMIT reports the required length without writing a partial buffer. */
rb_status rb_copy_string(rb_handle_scope *scope, rb_handle value, char *out,
                         size_t capacity, size_t *length);
rb_status rb_error(rb_handle_scope *scope, rb_handle *out);
void rb_collect(rb_state *s);
void rb_get_stats(const rb_state *s, rb_stats *out);
rb_status rb_define_native(rb_state *s, const char *name, rb_native_function function, void *context);
#endif
