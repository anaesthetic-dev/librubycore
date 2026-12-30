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
/* Run a source file or a verified .rbc unit in a fresh top-level frame. */
rb_status rb_eval_file(rb_handle_scope *,const char *path,rb_handle *result);
rb_status rb_add_load_path(rb_handle_scope *,const char *directory);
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
/* Optional native integer loops. Zero disables and releases the cache.
 * A supported state accepts 4096..1048576 bytes, charged in whole pages
 * against both this ceiling and heap_limit. Unsupported/invalid requests
 * return RB_LIMIT without changing the previous setting. */
rb_status rb_set_jit_limit(rb_state *s, size_t max_code_bytes);
rb_status rb_define_native(rb_state *s, const char *name, rb_native_function function, void *context);

/* Extensions always use scoped handles. A NULL namespace selects Object.
 * Method contexts and type descriptors must outlive their registrations. */
typedef struct rb_data_type {
    void (*release)(void *);
    const struct rb_data_type *parent;
} rb_data_type;
typedef rb_status (*rb_extension_init)(rb_handle_scope *);
typedef enum rb_type_tag {
    RB_TYPE_NIL, RB_TYPE_FALSE, RB_TYPE_TRUE, RB_TYPE_INTEGER, RB_TYPE_FLOAT,
    RB_TYPE_SYMBOL, RB_TYPE_STRING, RB_TYPE_ARRAY, RB_TYPE_HASH, RB_TYPE_RANGE,
    RB_TYPE_PROC, RB_TYPE_CLASS, RB_TYPE_MODULE, RB_TYPE_EXCEPTION, RB_TYPE_DATA,
    RB_TYPE_OBJECT
} rb_type_tag;
typedef enum rb_leaf_flags {
    RB_LEAF_READ_ONLY    = 1u << 0,
    RB_LEAF_MAY_ALLOC    = 1u << 1,
    RB_LEAF_MUTATES_SELF = 1u << 2,
    RB_LEAF_INVALIDATES  = 1u << 3
} rb_leaf_flags;
typedef enum rb_leaf_return {
    RB_LEAF_RET_ANY_VAL  = 0u,
    RB_LEAF_RET_INT_VAL  = 1u,
    RB_LEAF_RET_BOOL_VAL = 2u,
    RB_LEAF_RET_STR_VAL  = 3u,
    RB_LEAF_RET_FLT_VAL  = 4u
} rb_leaf_return;

rb_status rb_install_builtin(rb_state *, rb_extension_init);
rb_status rb_define_module(rb_handle_scope *, const rb_handle *owner, const char *name, rb_handle *out);
rb_status rb_define_class(rb_handle_scope *, const rb_handle *owner, const char *name,
                          const rb_handle *superclass, rb_handle *out);
rb_status rb_define_method(rb_handle_scope *, rb_handle owner, const char *, rb_native_function, void *);
rb_status rb_define_private_method(rb_handle_scope *, rb_handle owner, const char *, rb_native_function, void *);
rb_status rb_define_singleton_method(rb_handle_scope *, rb_handle receiver, const char *, rb_native_function, void *);
rb_status rb_define_module_function(rb_handle_scope *, rb_handle owner, const char *, rb_native_function, void *);
rb_status rb_define_kw_method(rb_handle_scope *, rb_handle owner, const char *, rb_native_function, void *);
rb_status rb_define_singleton_kw_method(rb_handle_scope *, rb_handle receiver, const char *, rb_native_function, void *);
rb_status rb_define_leaf_method(rb_handle_scope *, rb_handle owner, const char *, rb_native_function, void *,
                                uint8_t min_argc, uint8_t max_argc, uint32_t leaf_flags, uint8_t ret_hint);
rb_status rb_define_leaf_singleton_method(rb_handle_scope *, rb_handle receiver, const char *, rb_native_function, void *,
                                          uint8_t min_argc, uint8_t max_argc, uint32_t leaf_flags, uint8_t ret_hint);
rb_status rb_define_leaf_module_function(rb_handle_scope *, rb_handle owner, const char *, rb_native_function, void *,
                                         uint8_t min_argc, uint8_t max_argc, uint32_t leaf_flags, uint8_t ret_hint);
rb_status rb_define_alias(rb_handle_scope *, rb_handle owner, const char *new_name, const char *old_name);
rb_status rb_include_module(rb_handle_scope *, rb_handle owner, rb_handle module);
rb_status rb_define_global(rb_handle_scope *, const char *name, rb_handle value);
rb_status rb_get_global(rb_handle_scope *, const char *name, rb_handle *out);
rb_status rb_define_constant(rb_handle_scope *, const rb_handle *owner, const char *, rb_handle);
rb_status rb_get_constant(rb_handle_scope *, const rb_handle *owner, const char *, rb_handle *out);
rb_status rb_raise(rb_handle_scope *, rb_handle exception_class, const char *message);

rb_status rb_value_type(rb_handle_scope *, rb_handle, rb_type_tag *out);
rb_status rb_is_truthy(rb_handle_scope *, rb_handle, int *out);
rb_status rb_is_frozen(rb_handle_scope *, rb_handle, int *out);
rb_status rb_freeze(rb_handle_scope *, rb_handle);
rb_status rb_equal_identity(rb_handle_scope *, rb_handle a, rb_handle b, int *out);

rb_status rb_make_integer(rb_handle_scope *, int64_t, rb_handle *);
rb_status rb_make_float(rb_handle_scope *, double, rb_handle *);
rb_status rb_get_number(rb_handle_scope *, rb_handle, double *);
rb_status rb_make_string(rb_handle_scope *, const char *, size_t, rb_handle *);
/* Allocate a mutable String of exact length and expose its writable bytes. */
rb_status rb_make_string_uninit(rb_handle_scope *, size_t length, char **bytes_out, rb_handle *out);
/* Read-only pointer valid until the next VM allocation, mutation, GC or reentry. */
rb_status rb_string_view(rb_handle_scope *, rb_handle, const char **bytes, size_t *length);
rb_status rb_string_append(rb_handle_scope *, rb_handle target, const char *bytes, size_t length);
rb_status rb_string_set_byte(rb_handle_scope *, rb_handle target, size_t index, unsigned char byte);
rb_status rb_string_resize(rb_handle_scope *, rb_handle target, size_t length, char **bytes_out);

rb_status rb_make_array(rb_handle_scope *, uint32_t count, const rb_handle *items, rb_handle *);
rb_status rb_make_array_cap(rb_handle_scope *, size_t capacity, rb_handle *);
rb_status rb_array_length(rb_handle_scope *, rb_handle, size_t *out);
rb_status rb_array_get(rb_handle_scope *, rb_handle, size_t index, rb_handle *out);
rb_status rb_array_set(rb_handle_scope *, rb_handle, size_t index, rb_handle value);
rb_status rb_array_push(rb_handle_scope *, rb_handle, rb_handle value);
rb_status rb_array_ensure(rb_handle_scope *, rb_handle, size_t capacity);
/* Rotate existing elements left in place. Negative offsets rotate right. */
rb_status rb_array_rotate(rb_handle_scope *, rb_handle, int64_t offset);
rb_status rb_array_resize(rb_handle_scope *, rb_handle, size_t new_length);

/* Bulk operations validate once and never invoke Ruby. Append repeats the
 * original source interval even if source and destination are identical.
 * Fill extends with nil gaps. Invalid intervals and overflow return RB_LIMIT. */
rb_status rb_array_append_span(rb_handle_scope *, rb_handle dest, rb_handle source,
                               size_t start, size_t count, size_t repetitions);
rb_status rb_array_fill_span(rb_handle_scope *, rb_handle dest, size_t start,
                             size_t count, rb_handle value);
rb_status rb_string_bytes_array(rb_handle_scope *, rb_handle string, rb_handle *out);

rb_status rb_make_symbol(rb_handle_scope *, const char *name, size_t length, rb_handle *out);
rb_status rb_symbol_view(rb_handle_scope *, rb_handle sym, const char **name, size_t *length);

rb_status rb_make_hash(rb_handle_scope *, rb_handle *);
rb_status rb_hash_get(rb_handle_scope *, rb_handle hash, rb_handle key, rb_handle *out, int *found);
rb_status rb_hash_set(rb_handle_scope *, rb_handle hash, rb_handle key, rb_handle value);

rb_status rb_make_range(rb_handle_scope *, rb_handle begin, rb_handle end, int exclusive, rb_handle *out);
rb_status rb_range_parts(rb_handle_scope *, rb_handle range, rb_handle *begin_out,
                         rb_handle *end_out, int *exclusive_out);

rb_status rb_make_nil(rb_handle_scope *, rb_handle *);
rb_status rb_make_bool(rb_handle_scope *, int truth, rb_handle *);
rb_status rb_to_integer(rb_handle_scope *, rb_handle value, int64_t *out);
rb_status rb_to_string(rb_handle_scope *, rb_handle value, rb_handle *out);

rb_status rb_block_given(rb_handle_scope *, int *out);
rb_status rb_get_block(rb_handle_scope *, rb_handle *out);
rb_status rb_yield(rb_handle_scope *, uint32_t argc, const rb_handle *arguments, rb_handle *result);
rb_status rb_has_keywords(rb_handle_scope *, int *out);
rb_status rb_keyword_get(rb_handle_scope *, const char *name, rb_handle *out, int *found);

/* On success ownership passes to the GC. release must not reenter the VM.
 * The optional reference is traced. Raw payloads may not contain Ruby handles. */
rb_status rb_wrap_data(rb_handle_scope *, rb_handle klass, const rb_data_type *, void *payload,
                       const rb_handle *reference, rb_handle *out);
rb_status rb_get_data(rb_handle_scope *, rb_handle, const rb_data_type *, void **payload, rb_handle *reference);

/* Release the GVL to run a blocking C operation without accessing Ruby objects.
 * The optional unblock callback may be called from another thread while the
 * internal scheduler lock is held; it must not block or reenter the VM. */
typedef void *(*rb_nogvl_fn)(void *arg);
typedef void (*rb_unblock_fn)(void *arg);
rb_status rb_nogvl(rb_handle_scope *, rb_nogvl_fn fn, void *arg,
                   rb_unblock_fn unblock, void *unblock_arg, void **result_out);
#endif
