#include "../src/rb_internal.h"
#include <stdio.h>

#define API_CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

#include "../tools/test_align.h"
typedef union api_allocation { rb_test_alignment align; struct { size_t bytes; } data; } api_allocation;
typedef struct api_tracker {
    size_t bytes, calls, fail_at;
    int fail_rest, probe;
    unsigned probes;
    rb_state *state;
    rb_handle_scope *scope;
    rb_handle value;
} api_tracker;

static rb_status api_echo(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                           const rb_handle *arguments, rb_handle *out, void *context) {
    (void)scope; (void)context;
    *out = argc ? arguments[0] : receiver;
    return RB_OK;
}

static void *api_allocate(void *context, void *old, size_t before, size_t after) {
    api_tracker *t = context;
    api_allocation *a = old ? (api_allocation *)old-1 : NULL, *b;
    if (a) API_CHECK(a->data.bytes == before);
    if (!after) {
        if (a) { t->bytes -= before; memset(old, 0xa5, before); free(a); }
        return NULL;
    }
    ++t->calls;
    if (t->probe) {
        rb_handle h = t->value;
        rb_handle_scope scope;
        char byte = 0;
        size_t length = 0, calls = t->calls;
        int64_t number = 0;
        t->probe = 0; ++t->probes;
        API_CHECK(rb_scope_open(t->state, &scope) == RB_BUSY);
        API_CHECK(rb_scope_close(t->scope) == RB_BUSY);
        API_CHECK(rb_eval(t->scope, "1", 1, NULL, &h) == RB_BUSY);
        API_CHECK(rb_call(t->scope, h, "+", 1, &t->value, &h) == RB_BUSY);
        API_CHECK(rb_get_integer(t->scope, h, &number) == RB_BUSY);
        API_CHECK(rb_copy_string(t->scope, h, &byte, 1, &length) == RB_BUSY);
        API_CHECK(rb_error(t->scope, &h) == RB_BUSY);
        API_CHECK(rb_define_native(t->state, "api_busy", api_echo, NULL) == RB_BUSY);
        rb_collect(t->state); rb_close(t->state);
        API_CHECK(t->calls == calls);
    }
    if (t->fail_at && (t->calls == t->fail_at || (t->fail_rest && t->calls > t->fail_at))) return NULL;
    b = malloc(sizeof(*b)+after); API_CHECK(b);
    b->data.bytes = after;
    if (a) {
        memcpy(b+1, old, before < after ? before : after);
        memset(old, 0xa5, before); free(a);
    }
    t->bytes = t->bytes-before+after;
    return b+1;
}

static rb_state *api_open(api_tracker *t, rb_handle_scope *scope) {
    rb_config config = {api_allocate, t, 16u*1024u*1024u};
    rb_state *s = NULL;
    API_CHECK(rb_open(&config, &s) == RB_OK);
    API_CHECK(s->gc.allocated_bytes == t->bytes);
    s->flags |= RB_STRESS;
    API_CHECK(rb_scope_open(s, scope) == RB_OK);
    return s;
}
static void api_close(rb_state *s, api_tracker *t, rb_handle_scope *scope) {
    API_CHECK(rb_scope_close(scope) == RB_OK);
    rb_close(s); API_CHECK(t->bytes == 0);
}
static rb_handle api_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h;
    API_CHECK(rb_eval(scope, source, strlen(source), binding, &h) == RB_OK);
    return h;
}
static rb_value api_value(rb_handle_scope *scope, rb_handle h) {
    rb_value v;
    API_CHECK(rb_handle_get(scope, h, &v) == RB_OK);
    return v;
}
static int64_t api_integer(rb_handle_scope *scope, rb_handle h) {
    int64_t n;
    API_CHECK(rb_get_integer(scope, h, &n) == RB_OK);
    return n;
}
static int api_same(rb_handle a, rb_handle b) {
    return a.state == b.state && a.serial == b.serial && a.index == b.index && a.reserved == b.reserved;
}
static void api_bytes(rb_handle_scope *scope, rb_handle h, const char *bytes, size_t size) {
    char copy[128]; size_t length = SIZE_MAX;
    API_CHECK(size <= sizeof(copy));
    API_CHECK(rb_copy_string(scope, h, copy, sizeof(copy), &length) == RB_OK);
    if (length != size || memcmp(copy, bytes, size))
        fprintf(stderr, "API String: expected %zu bytes (%.*s), got %zu (%.*s)\n",
                size, (int)size, bytes, length, (int)length, copy);
    API_CHECK(length == size && !memcmp(copy, bytes, size));
}
static void api_exception(rb_handle_scope *scope, rb_handle h, unsigned klass) {
    rb_value v = api_value(scope, h);
    API_CHECK(rb_type(v, RB_T_EXCEPTION));
    API_CHECK(rb_header_of(v)->klass == (rb_class *)rb_header_of(scope->state->core[klass]));
}
static void api_idle(rb_state *s, rb_handle_scope *scope, uint32_t roots) {
    API_CHECK(s->root_count == roots && s->scope_token == scope->token && s->scope_depth == scope->depth);
    API_CHECK(s->current == s->main_fiber && s->api_depth == 0);
    API_CHECK(s->current->frame_count == 0 && s->current->value_count == 0 && s->current->cont_count == 0);
    API_CHECK(s->current->transfer.kind == RB_X_NONE && s->current->request.argc == 0);
}

static void api_aliases_and_handles(void) {
    api_tracker t = {0}, other_tracker = {0};
    rb_handle_scope scope, inner, expired, other_scope, invalid;
    rb_state *s = api_open(&t, &scope), *other = api_open(&other_tracker, &other_scope);
    rb_handle proc, args[2], saved, h, binding, stale, foreign, bad;
    uint32_t roots;
    int64_t number = 71;
    size_t calls;
    proc = api_eval(&scope, "proc { |a,b| a+b }", NULL);
    args[0] = api_eval(&scope, "19", NULL); args[1] = api_eval(&scope, "23", NULL);
    saved = args[0];
    API_CHECK(rb_call(&scope, proc, "call", 2, args, &args[0]) == RB_OK);
    API_CHECK(api_integer(&scope, args[0]) == 42 && api_integer(&scope, saved) == 19);
    args[0] = saved;
    API_CHECK(rb_call(&scope, proc, "call", 2, args, &args[1]) == RB_OK);
    API_CHECK(api_integer(&scope, args[1]) == 42);
    API_CHECK(rb_call(&scope, proc, "call", 2, args, &proc) == RB_OK);
    API_CHECK(api_integer(&scope, proc) == 61);
    binding = api_eval(&scope, "n=40; binding", NULL); saved = binding;
    API_CHECK(rb_eval(&scope, "n=n+2", 5, &binding, &binding) == RB_OK);
    API_CHECK(api_integer(&scope, binding) == 42);
    h = api_eval(&scope, "n", &saved); API_CHECK(api_integer(&scope, h) == 42);

    API_CHECK(rb_scope_open(s, &inner) == RB_OK);
    stale = api_eval(&inner, "17", NULL); expired = inner;
    API_CHECK(rb_scope_close(&scope) == RB_BAD_HANDLE);
    API_CHECK(rb_get_integer(&inner, h, &number) == RB_OK && number == 42);
    API_CHECK(rb_eval(&scope, "1", 1, NULL, &h) == RB_BAD_HANDLE);
    API_CHECK(rb_scope_close(&inner) == RB_OK);
    saved = h;
    h = api_eval(&scope, "43", NULL);
    API_CHECK(h.index == stale.index && h.serial != stale.serial);
    API_CHECK(rb_get_integer(&scope, stale, &number) == RB_BAD_HANDLE);
    API_CHECK(rb_get_integer(&expired, h, &number) == RB_BAD_HANDLE);
    API_CHECK(rb_error(&expired, &h) == RB_BAD_HANDLE);
    API_CHECK(rb_scope_close(&expired) == RB_BAD_HANDLE);
    foreign = api_eval(&other_scope, "55", NULL);
    bad = h; ++bad.serial;
    invalid = scope; ++invalid.depth;
    API_CHECK(rb_get_integer(&invalid, h, &number) == RB_BAD_HANDLE);
    roots = s->root_count; calls = t.calls;
    API_CHECK(rb_get_integer(&scope, foreign, &number) == RB_BAD_HANDLE);
    API_CHECK(rb_get_integer(&scope, bad, &number) == RB_BAD_HANDLE);
    bad = h; bad.index = UINT32_MAX;
    API_CHECK(rb_call(&scope, bad, "+", 0, NULL, &h) == RB_BAD_HANDLE);
    args[0] = h; args[1] = stale;
    API_CHECK(rb_call(&scope, h, "+", 2, args, &args[0]) == RB_BAD_HANDLE);
    API_CHECK(api_same(args[0], h));
    API_CHECK(rb_eval(&scope, "1", 1, &foreign, &h) == RB_BAD_HANDLE);
    API_CHECK(rb_eval(&scope, NULL, 1, NULL, &h) == RB_BAD_HANDLE);
    API_CHECK(rb_eval(&scope, "1", 1, NULL, NULL) == RB_BAD_HANDLE);
    API_CHECK(rb_eval(&scope, "", (size_t)RB_SOURCE_LIMIT+1, NULL, &h) == RB_LIMIT);
    API_CHECK(rb_call(&scope, h, NULL, 0, NULL, &h) == RB_BAD_HANDLE);
    API_CHECK(rb_call(&scope, h, "+", 1, NULL, &h) == RB_BAD_HANDLE);
    API_CHECK(rb_get_integer(&scope, h, NULL) == RB_BAD_HANDLE);
    API_CHECK(rb_error(&scope, NULL) == RB_BAD_HANDLE);
    API_CHECK(rb_define_native(NULL, "api_null", api_echo, NULL) == RB_BAD_HANDLE);
    API_CHECK(t.calls == calls); api_idle(s, &scope, roots);
    API_CHECK(api_integer(&scope, saved) == 42);
    api_close(other, &other_tracker, &other_scope); api_close(s, &t, &scope);
}

static void api_copies_and_errors(void) {
    api_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = api_open(&t, &scope);
    rb_handle h, nil, error, latest, integer;
    char source[] = {'\'', 'a', '\0', 'b', '\''};
    char copy[5]; size_t length, calls;
    int64_t number = 37;
    nil = api_eval(&scope, "nil", NULL);
    API_CHECK(api_value(&scope, nil) == RB_NIL);
    API_CHECK(rb_error(&scope, &latest) == RB_OK && api_value(&scope, latest) == RB_NIL);
    API_CHECK(rb_eval(&scope, NULL, 0, NULL, &h) == RB_OK && api_value(&scope, h) == RB_NIL);
    API_CHECK(rb_get_integer(&scope, nil, &number) == RB_EXCEPTION && number == 37);
    API_CHECK(rb_error(&scope, &error) == RB_OK);
    api_exception(&scope, error, RB_CORE_TYPE_ERROR); api_bytes(&scope, error, "Integer required", 16);
    API_CHECK(rb_eval(&scope, "1", 1, &nil, &h) == RB_EXCEPTION);
    api_exception(&scope, h, RB_CORE_TYPE_ERROR); api_bytes(&scope, h, "Binding required", 16);
    API_CHECK(rb_error(&scope, &latest) == RB_OK && api_value(&scope, latest) == api_value(&scope, h));

    API_CHECK(rb_eval(&scope, source, sizeof(source), NULL, &h) == RB_OK);
    memset(source, 'x', sizeof(source)); rb_collect(s); rb_collect(s);
    calls = t.calls;
    memset(copy, 0x55, sizeof(copy)); length = SIZE_MAX;
    API_CHECK(rb_copy_string(&scope, h, NULL, 0, &length) == RB_LIMIT && length == 3);
    API_CHECK(rb_copy_string(&scope, h, copy, 2, &length) == RB_LIMIT && length == 3);
    API_CHECK(copy[0] == 0x55 && copy[1] == 0x55 && copy[2] == 0x55);
    API_CHECK(rb_copy_string(&scope, h, NULL, 3, &length) == RB_LIMIT && length == 3);
    API_CHECK(rb_copy_string(&scope, h, copy, 3, &length) == RB_OK && length == 3);
    API_CHECK(!memcmp(copy, "a\0b", 3) && copy[3] == 0x55 && copy[4] == 0x55);
    API_CHECK(rb_copy_string(&scope, h, copy, sizeof(copy), NULL) == RB_OK);
    API_CHECK(copy[3] == 0x55 && t.calls == calls);
    h = api_eval(&scope, "\"a\\0b\"", NULL); api_bytes(&scope, h, "a\0b", 3);
    h = api_eval(&scope, "''", NULL);
    API_CHECK(rb_copy_string(&scope, h, NULL, 0, &length) == RB_OK && length == 0);
    API_CHECK(rb_eval(&scope, "raise(\"a\\0b\")", 13, NULL, &error) == RB_EXCEPTION);
    api_exception(&scope, error, RB_CORE_RUNTIME_ERROR); api_bytes(&scope, error, "a\0b", 3);
    nil = api_eval(&scope, "nil", NULL);
    API_CHECK(rb_error(&scope, &latest) == RB_OK && api_value(&scope, latest) == RB_NIL);
    rb_collect(s); rb_collect(s); api_bytes(&scope, error, "a\0b", 3);
    integer = api_eval(&scope, "1", NULL); length = SIZE_MAX; copy[0] = 0x55;
    API_CHECK(rb_copy_string(&scope, integer, copy, sizeof(copy), &length) == RB_EXCEPTION);
    API_CHECK(length == SIZE_MAX && copy[0] == 0x55);
    API_CHECK(rb_error(&scope, &latest) == RB_OK); api_exception(&scope, latest, RB_CORE_TYPE_ERROR);
    h = api_eval(&scope, "9223372036854775807", NULL); API_CHECK(api_integer(&scope, h) == INT64_MAX);
    h = api_eval(&scope, "-9223372036854775808", NULL); API_CHECK(api_integer(&scope, h) == INT64_MIN);
    h = api_eval(&scope, "9223372036854775808", NULL); number = 37;
    API_CHECK(rb_get_integer(&scope, h, &number) == RB_LIMIT && number == 37);
    h = api_eval(&scope, "-9223372036854775809", NULL);
    API_CHECK(rb_get_integer(&scope, h, &number) == RB_LIMIT && number == 37);
    h = api_eval(&scope, "18446744073709551615+1", NULL);
    API_CHECK(rb_get_integer(&scope, h, &number) == RB_LIMIT && number == 37);
    api_close(s, &t, &scope);
}

static void api_reservation_failures(void) {
    api_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = api_open(&t, &scope);
    rb_handle h = {NULL, 71, 23, 11}, saved = h, receiver, argument, error;
    uint32_t roots;
    uint64_t serial, token;
    while (s->root_count < s->root_capacity) {
        rb_handle filler;
        API_CHECK(rb_error(&scope, &filler) == RB_OK);
    }
    roots = s->root_count;
    t.fail_at = t.calls+1; t.fail_rest = 1;
    API_CHECK(rb_eval(&scope, "1", 1, NULL, &h) == RB_OOM && api_same(h, saved));
    API_CHECK(rb_error(&scope, &h) == RB_OOM && api_same(h, saved));
    api_idle(s, &scope, roots);
    t.fail_at = 0;
    API_CHECK(rb_error(&scope, &error) == RB_OK); api_exception(&scope, error, RB_CORE_NO_MEMORY_ERROR);
    receiver = api_eval(&scope, "1", NULL); argument = api_eval(&scope, "2", NULL);
    while (s->root_count < s->root_capacity) API_CHECK(rb_error(&scope, &h) == RB_OK);
    roots = s->root_count; h = argument; saved = h;
    t.fail_at = t.calls+1;
    API_CHECK(rb_call(&scope, receiver, "+", 1, &h, &h) == RB_OOM && api_same(h, saved));
    api_idle(s, &scope, roots);
    t.fail_at = 0;
    API_CHECK(api_integer(&scope, argument) == 2);
    serial = s->next_handle_serial; s->next_handle_serial = UINT64_MAX;
    API_CHECK(rb_eval(&scope, "1", 1, NULL, &h) == RB_LIMIT && api_same(h, saved));
    API_CHECK(rb_call(&scope, receiver, "+", 1, &argument, &h) == RB_LIMIT && api_same(h, saved));
    API_CHECK(rb_error(&scope, &h) == RB_LIMIT && api_same(h, saved));
    s->next_handle_serial = serial; api_idle(s, &scope, roots);
    token = s->next_scope_token; s->next_scope_token = UINT64_MAX;
    API_CHECK(rb_eval(&scope, "1", 1, NULL, &h) == RB_LIMIT);
    api_exception(&scope, h, RB_CORE_RANGE_ERROR); api_idle(s, &scope, ++roots);
    API_CHECK(rb_call(&scope, receiver, "+", 1, &argument, &h) == RB_LIMIT);
    api_exception(&scope, h, RB_CORE_RANGE_ERROR); api_idle(s, &scope, ++roots);
    s->next_scope_token = token;
    h = api_eval(&scope, "8+1", NULL); API_CHECK(api_integer(&scope, h) == 9);
    t.state = s; t.scope = &scope; t.value = receiver; t.probe = 1;
    h = api_eval(&scope, "9", NULL); API_CHECK(api_integer(&scope, h) == 9 && t.probes == 1);
    t.fail_at = t.calls+1;
    API_CHECK(rb_get_integer(&scope, error, &(int64_t){0}) == RB_OOM);
    API_CHECK(rb_error(&scope, &h) == RB_OK); api_exception(&scope, h, RB_CORE_NO_MEMORY_ERROR);
    API_CHECK(rb_copy_string(&scope, receiver, NULL, 0, NULL) == RB_OOM);
    t.fail_at = 0;
    rb_collect(s); rb_collect(s); api_bytes(&scope, error, "out of memory", 13);
    api_close(s, &t, &scope);
}

typedef struct api_fault_input { rb_handle receiver, argument, binding, source, filename; } api_fault_input;
static api_fault_input api_fault_prepare(rb_handle_scope *scope) {
    api_fault_input in;
    in.receiver = api_eval(scope, "proc { |x| x+1 }", NULL);
    in.argument = api_eval(scope, "41", NULL);
    in.binding = api_eval(scope, "binding", NULL);
    in.source = api_eval(scope, "'1+2'", NULL);
    in.filename = api_eval(scope, "'api_fixture.rb'", NULL);
    return in;
}
static rb_status api_fault_run(rb_handle_scope *scope, api_fault_input *in, unsigned operation,
                                rb_handle *out) {
    static const char source[] = "begin; [1,2].each { |x| x+1 }; ensure; 3; end";
    switch (operation) {
    case 0: return rb_eval(scope, source, sizeof(source)-1, NULL, out);
    case 1: {
        rb_status status = rb_call(scope, in->receiver, "call", 1, &in->argument, &in->argument);
        *out = in->argument; return status;
    }
    case 2: return rb_call(scope, in->receiver, "api_missing_method", 0, NULL, out);
    case 3: return rb_eval(scope, "1", 1, &in->argument, out);
    default: return rb_compile_source(scope, in->source, in->binding, in->filename, 7, out);
    }
}
static void api_faults(void) {
    unsigned operation, persistent;
    size_t total = 0;
    for (operation = 0; operation < 5; ++operation) {
        size_t count, point;
        {
            api_tracker t = {0}; rb_handle_scope scope; rb_handle h;
            rb_state *s = api_open(&t, &scope);
            api_fault_input in = api_fault_prepare(&scope);
            rb_status expected = operation == 2 || operation == 3 ? RB_EXCEPTION : RB_OK;
            count = t.calls;
            API_CHECK(api_fault_run(&scope, &in, operation, &h) == expected);
            count = t.calls-count;
            /* A pre-reserved noncapturing Proc call need not allocate an ENV. */
            API_CHECK(count > 0 || operation == 1);
            if (operation == 1) API_CHECK(api_integer(&scope, h) == 42);
            api_close(s, &t, &scope);
        }
        for (persistent = 0; persistent < 2; ++persistent) for (point = 1; point <= count; ++point) {
            api_tracker t = {0}; rb_handle_scope scope; rb_handle h, error;
            rb_state *s = api_open(&t, &scope);
            api_fault_input in = api_fault_prepare(&scope);
            uint32_t roots = s->root_count;
            size_t calls;
            t.fail_at = t.calls+point; t.fail_rest = (int)persistent;
            API_CHECK(api_fault_run(&scope, &in, operation, &h) == RB_OOM);
            api_idle(s, &scope, roots+1);
            api_exception(&scope, h, RB_CORE_NO_MEMORY_ERROR); api_bytes(&scope, h, "out of memory", 13);
            API_CHECK(rb_error(&scope, &error) == RB_OK && api_value(&scope, h) == api_value(&scope, error));
            calls = t.calls; rb_collect(s); rb_collect(s); API_CHECK(t.calls == calls);
            t.fail_at = 0;
            h = api_eval(&scope, "8+1", NULL); API_CHECK(api_integer(&scope, h) == 9);
            api_bytes(&scope, error, "out of memory", 13);
            api_close(s, &t, &scope); ++total;
        }
    }
    printf("API allocation failures: %zu transient/persistent points passed\n", total);
}

static void api_registration_failures(void) {
    size_t count, point;
    {
        api_tracker t = {0}; rb_handle_scope scope;
        rb_state *s = api_open(&t, &scope);
        count = t.calls;
        API_CHECK(rb_define_native(s, "api_registered", api_echo, NULL) == RB_OK);
        count = t.calls-count;
        api_close(s, &t, &scope);
    }
    for (point = 1; point <= count; ++point) {
        api_tracker t = {0}; rb_handle_scope scope; rb_handle h, error;
        rb_state *s = api_open(&t, &scope);
        uint32_t before = s->native_count;
        t.fail_at = t.calls+point; t.fail_rest = 1;
        API_CHECK(rb_define_native(s, "api_registered", api_echo, NULL) == RB_OOM);
        API_CHECK(s->native_count == before);
        t.fail_at = 0;
        API_CHECK(rb_error(&scope, &error) == RB_OK); api_exception(&scope, error, RB_CORE_NO_MEMORY_ERROR);
        rb_collect(s); rb_collect(s);
        API_CHECK(rb_define_native(s, "api_registered", api_echo, NULL) == RB_OK);
        API_CHECK(s->native_count == before+1);
        h = api_eval(&scope, "api_registered(42)", NULL); API_CHECK(api_integer(&scope, h) == 42);
        api_close(s, &t, &scope);
    }
}

static void api_reserved_drive(void) {
    api_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = api_open(&t, &scope);
    rb_handle binding = api_eval(&scope, "binding", NULL);
    rb_handle source = api_eval(&scope, "\"raise('drive error')\"", NULL);
    rb_handle filename = api_eval(&scope, "'api_fixture.rb'", NULL), h, saved;
    rb_binding *b = (rb_binding *)rb_header_of(api_value(&scope, binding));
    rb_code *code;
    rb_target home = {0, 0};
    uint32_t roots;
    uint64_t instructions;
    API_CHECK(rb_compile_source(&scope, source, binding, filename, 7, &source) == RB_OK);
    API_CHECK(rb_type(api_value(&scope, source), RB_T_CODE));
    code = (rb_code *)rb_header_of(api_value(&scope, source));
    rb_collect(s); rb_collect(s);
    while (s->root_count < s->root_capacity) API_CHECK(rb_error(&scope, &h) == RB_OK);
    roots = s->root_count; h = filename; saved = h;
    API_CHECK(rb_push_code(s, code, b->env, b, b->self, home, 0, 0, RB_NO_INDEX) == RB_OK);
    instructions = s->instructions; t.fail_at = t.calls+1; t.fail_rest = 1;
    API_CHECK(rb_api_drive(s, &h) == RB_OOM && api_same(h, saved));
    API_CHECK(s->instructions == instructions && s->current->frame_count == 1 && s->root_count == roots);
    t.fail_at = 0;
    API_CHECK(rb_api_drive(s, &h) == RB_EXCEPTION);
    api_exception(&scope, h, RB_CORE_RUNTIME_ERROR); api_bytes(&scope, h, "drive error", 11);
    api_idle(s, &scope, roots+1);
    API_CHECK(rb_api_drive(s, &h) == RB_OK && api_value(&scope, h) == RB_NIL);
    api_idle(s, &scope, roots+2);
    api_close(s, &t, &scope);
}

typedef struct api_native_context { unsigned calls; int mode; rb_handle escaped; rb_handle_scope expired; } api_native_context;
static rb_status api_reenter(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                              const rb_handle *arguments, rb_handle *out, void *context) {
    api_native_context *c = context;
    char source[4096]; size_t used = 0;
    unsigned i;
    rb_handle error;
    rb_state *s = scope->state;
    uint32_t frames = s->current->frame_count, values = s->current->value_count, conts = s->current->cont_count;
    (void)receiver; ++c->calls; API_CHECK(argc == 1);
    for (i = 0; i < 20; ++i) {
        int n = snprintf(source+used, sizeof(source)-used,
                         "def api_deep%u(); begin; api_deep%u(); ensure; 0; end; end; ", i, i+1);
        API_CHECK(n > 0 && (size_t)n < sizeof(source)-used); used += (size_t)n;
    }
    {
        const char tail[] = "def api_deep20(); 42; end; api_deep0()";
        API_CHECK(sizeof(tail) <= sizeof(source)-used); memcpy(source+used, tail, sizeof(tail));
    }
    API_CHECK(rb_eval(scope, source, strlen(source), NULL, out) == RB_OK);
    API_CHECK(api_integer(scope, *out) == 42);
    API_CHECK(s->current->frame_count == frames && s->current->value_count == values && s->current->cont_count == conts);
    API_CHECK(rb_eval(scope, "raise('caught')", 15, NULL, &error) == RB_EXCEPTION);
    API_CHECK(s->current->frame_count == frames && s->current->transfer.kind == RB_X_NONE);
    API_CHECK(rb_eval(scope, "n=n+5", 5, &arguments[0], out) == RB_OK);
    rb_collect(s); rb_collect(s); api_bytes(scope, error, "caught", 6);
    return RB_OK;
}
static rb_status api_leak(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                           const rb_handle *arguments, rb_handle *out, void *context) {
    api_native_context *c = context;
    rb_handle_scope first, second;
    rb_status status;
    const char *source = c->mode ? "raise('leaked scope')" : "'leaked scope'";
    (void)receiver; (void)argc; (void)arguments;
    API_CHECK(rb_scope_open(scope->state, &first) == RB_OK);
    API_CHECK(rb_scope_open(scope->state, &second) == RB_OK);
    status = rb_eval(&second, source, strlen(source), NULL, out);
    c->escaped = *out; c->expired = second;
    return status;
}
static rb_status api_recurse(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                              const rb_handle *arguments, rb_handle *out, void *context) {
    api_native_context *c = context;
    (void)receiver; (void)argc; (void)arguments; ++c->calls;
    return rb_eval(scope, "api_recurse()", 13, NULL, out);
}
static void api_native_reentry(void) {
    api_tracker t = {0}; rb_handle_scope scope; rb_handle h;
    rb_state *s = api_open(&t, &scope);
    api_native_context reentry = {0}, leak = {0}, recurse = {0};
    uint32_t roots;
    int64_t number;
    API_CHECK(rb_define_native(s, "api_reenter", api_reenter, &reentry) == RB_OK);
    API_CHECK(rb_define_native(s, "api_leak", api_leak, &leak) == RB_OK);
    API_CHECK(rb_define_native(s, "api_recurse", api_recurse, &recurse) == RB_OK);
    roots = s->root_count;
    h = api_eval(&scope, "n=1; api_reenter(binding); n", NULL);
    API_CHECK(api_integer(&scope, h) == 6 && reentry.calls == 1);
    api_idle(s, &scope, ++roots); API_CHECK(s->pending_error == RB_NIL);
    h = api_eval(&scope, "api_leak()", NULL); api_bytes(&scope, h, "leaked scope", 12);
    api_idle(s, &scope, ++roots);
    API_CHECK(rb_get_integer(&scope, leak.escaped, &number) == RB_BAD_HANDLE);
    API_CHECK(rb_error(&leak.expired, &h) == RB_BAD_HANDLE);
    leak.mode = 1;
    API_CHECK(rb_eval(&scope, "api_leak()", 10, NULL, &h) == RB_EXCEPTION);
    api_exception(&scope, h, RB_CORE_RUNTIME_ERROR); api_bytes(&scope, h, "leaked scope", 12);
    api_idle(s, &scope, ++roots);
    API_CHECK(rb_eval(&scope, "api_recurse()", 13, NULL, &h) == RB_EXCEPTION);
    API_CHECK(recurse.calls > 0 && recurse.calls <= 32);
    api_exception(&scope, h, RB_CORE_RUNTIME_ERROR); api_idle(s, &scope, ++roots);
    h = api_eval(&scope, "8+1", NULL); API_CHECK(api_integer(&scope, h) == 9);
    api_close(s, &t, &scope);
}

typedef struct api_reentry_fault { api_tracker *tracker; unsigned before_slot, calls; } api_reentry_fault;
static rb_status api_reentry_oom(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                 const rb_handle *arguments, rb_handle *out, void *context) {
    api_reentry_fault *c = context;
    rb_state *s = scope->state;
    rb_handle saved = *out;
    uint32_t roots, frames = s->current->frame_count, values = s->current->value_count;
    rb_status status;
    (void)receiver; (void)argc; (void)arguments; ++c->calls;
    if (c->before_slot) while (s->root_count < s->root_capacity) {
        rb_handle filler;
        API_CHECK(rb_error(scope, &filler) == RB_OK);
    }
    roots = s->root_count;
    c->tracker->fail_at = c->tracker->calls+1; c->tracker->fail_rest = 1;
    status = rb_eval(scope, "9", 1, NULL, out);
    API_CHECK(status == RB_OOM);
    API_CHECK(s->scope_token == scope->token && s->scope_depth == scope->depth);
    API_CHECK(s->current->frame_count == frames && s->current->value_count == values);
    if (c->before_slot) API_CHECK(api_same(*out, saved) && s->root_count == roots);
    else {
        api_exception(scope, *out, RB_CORE_NO_MEMORY_ERROR);
        API_CHECK(s->root_count == roots+1);
    }
    return status;
}
static void api_reentry_allocation_failures(void) {
    unsigned before_slot;
    for (before_slot = 0; before_slot < 2; ++before_slot) {
        api_tracker t = {0}; rb_handle_scope scope; rb_handle binding, h;
        rb_state *s = api_open(&t, &scope);
        api_reentry_fault context = {&t, before_slot, 0};
        uint32_t roots;
        static const char source[] = "begin; api_reentry_oom(); ensure; n=7; end";
        API_CHECK(rb_define_native(s, "api_reentry_oom", api_reentry_oom, &context) == RB_OK);
        binding = api_eval(&scope, "n=0; binding", NULL); roots = s->root_count;
        API_CHECK(rb_eval(&scope, source, sizeof(source)-1, &binding, &h) == RB_OOM);
        API_CHECK(context.calls == 1 && t.calls == t.fail_at);
        api_exception(&scope, h, RB_CORE_NO_MEMORY_ERROR); api_idle(s, &scope, roots+1);
        rb_collect(s); rb_collect(s); API_CHECK(t.calls == t.fail_at);
        t.fail_at = 0;
        h = api_eval(&scope, "n", &binding); API_CHECK(api_integer(&scope, h) == 7);
        h = api_eval(&scope, "8+1", NULL); API_CHECK(api_integer(&scope, h) == 9);
        api_close(s, &t, &scope);
    }
}

static rb_status api_native_status(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                    const rb_handle *arguments, rb_handle *out, void *context) {
    rb_status *status = context;
    (void)scope; (void)receiver; (void)argc; (void)arguments; (void)out;
    return *status;
}
static void api_native_failures(void) {
    static const rb_status statuses[] = {RB_OK, RB_EXCEPTION, RB_BAD_HANDLE, RB_BUSY, RB_TRANSFER, RB_OOM};
    api_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = api_open(&t, &scope);
    rb_status native_status;
    rb_handle h, binding, receiver;
    size_t i;
    API_CHECK(rb_define_native(s, "api_status", api_native_status, &native_status) == RB_OK);
    receiver = api_eval(&scope,
        "class ApiStatusTarget; def run(ctx); begin; api_status(); ensure; ctx.eval('n=n+1'); end; end; end; "
        "ApiStatusTarget.new", NULL);
    for (i = 0; i < sizeof(statuses)/sizeof(statuses[0]); ++i) {
        rb_status expected = statuses[i] == RB_OOM ? RB_OOM : RB_EXCEPTION;
        rb_status status;
        uint32_t roots;
        native_status = statuses[i];
        binding = api_eval(&scope, "n=0; binding", NULL); roots = s->root_count;
        status = rb_call(&scope, receiver, "run", 1, &binding, &h);
        if (status != expected)
            fprintf(stderr, "native status %d produced %d, expected %d\n", (int)native_status, (int)status, (int)expected);
        API_CHECK(status == expected);
        api_exception(&scope, h, expected == RB_OOM ? RB_CORE_NO_MEMORY_ERROR : RB_CORE_RUNTIME_ERROR);
        api_idle(s, &scope, roots+1);
        h = api_eval(&scope, "n", &binding); API_CHECK(api_integer(&scope, h) == 1);
        h = api_eval(&scope, "8+1", NULL); API_CHECK(api_integer(&scope, h) == 9);
    }
    api_close(s, &t, &scope);
}

static void api_late_handle_limit(void) {
    unsigned remaining;
    for (remaining = 1; remaining <= 2; ++remaining) {
        api_tracker t = {0}; rb_handle_scope scope; rb_handle h;
        rb_state *s = api_open(&t, &scope);
        uint64_t serial;
        uint32_t roots;
        h = api_eval(&scope, "1", NULL);
        serial = s->next_handle_serial; roots = s->root_count;
        s->next_handle_serial = UINT64_MAX-remaining;
        API_CHECK(rb_eval(&scope, "1", 1, NULL, &h) == RB_LIMIT);
        api_exception(&scope, h, RB_CORE_RANGE_ERROR); api_idle(s, &scope, roots+1);
        s->next_handle_serial = serial;
        h = api_eval(&scope, "8+1", NULL); API_CHECK(api_integer(&scope, h) == 9);
        api_close(s, &t, &scope);
    }
}

static void api_scope_edges(void) {
    api_tracker t = {0}; rb_handle_scope scope, invalid = {0};
    rb_state *s = api_open(&t, &scope);
    uint32_t depth = s->scope_depth;
    API_CHECK(rb_scope_open(NULL, &invalid) == RB_BAD_HANDLE);
    API_CHECK(rb_scope_open(s, NULL) == RB_BAD_HANDLE);
    API_CHECK(rb_open(NULL, NULL) == RB_BAD_HANDLE);
    s->scope_depth = UINT32_MAX;
    API_CHECK(rb_scope_open(s, &invalid) == RB_LIMIT);
    API_CHECK(s->scope_depth == UINT32_MAX && s->scope_token == scope.token);
    s->scope_depth = depth;
    API_CHECK(rb_scope_close(&scope) == RB_OK);
    invalid.state = s;
    API_CHECK(rb_scope_close(&invalid) == RB_BAD_HANDLE && s->scope_depth == 0);
    rb_close(s); API_CHECK(t.bytes == 0);
}

static rb_status api_transfer_native(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                      const rb_handle *arguments, rb_handle *out, void *context) {
    api_native_context *c = context;
    rb_handle blocked;
    uint32_t roots;
    rb_status status;
    (void)receiver; API_CHECK(argc == 1); ++c->calls;
    status = rb_call(scope, arguments[0], "call", 0, NULL, out);
    API_CHECK(status == RB_TRANSFER);
    api_bytes(scope, *out, "transfer\0kept", 13);
    API_CHECK(scope->state->current->transfer.kind == RB_X_RETURN);
    blocked = *out; roots = scope->state->root_count;
    API_CHECK(rb_eval(scope, "99", 2, NULL, &blocked) == RB_TRANSFER && api_same(blocked, *out));
    API_CHECK(rb_call(scope, arguments[0], "call", 0, NULL, &blocked) == RB_TRANSFER && api_same(blocked, *out));
    API_CHECK(rb_define_native(scope->state, "api_blocked", api_echo, NULL) == RB_TRANSFER);
    API_CHECK(scope->state->root_count == roots);
    rb_collect(scope->state); rb_collect(scope->state); api_bytes(scope, *out, "transfer\0kept", 13);
    return c->mode ? RB_OK : status;
}
static void api_nonlocal_transfer(void) {
    api_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = api_open(&t, &scope);
    api_native_context context = {0};
    rb_handle receiver, binding, h;
    unsigned mode;
    API_CHECK(rb_define_native(s, "api_transfer", api_transfer_native, &context) == RB_OK);
    receiver = api_eval(&scope,
        "class ApiTransferTarget; def run(ctx); begin; p=proc { return \"transfer\\0kept\" }; "
        "api_transfer(p); 'lost'; ensure; ctx.eval('n=n+1'); end; end; end; ApiTransferTarget.new", NULL);
    for (mode = 0; mode < 2; ++mode) {
        uint32_t roots;
        context.mode = (int)mode;
        binding = api_eval(&scope, "n=0; binding", NULL); roots = s->root_count;
        API_CHECK(rb_call(&scope, receiver, "run", 1, &binding, &h) == RB_OK);
        api_bytes(&scope, h, "transfer\0kept", 13);
        api_idle(s, &scope, roots+1);
        h = api_eval(&scope, "n", &binding); API_CHECK(api_integer(&scope, h) == 1);
        h = api_eval(&scope, "8+1", NULL); API_CHECK(api_integer(&scope, h) == 9);
    }
    API_CHECK(context.calls == 2); api_close(s, &t, &scope);
}

/* Standalone RBC v1, one register, an Integer literal and a finish. Mutate
 * the payload with a valid checksum so the operand verifier runs too. */
static void api_checksum_image(unsigned char *data,size_t n) {
    uint32_t hash=UINT32_C(2166136261); size_t i;
    for (i=16;i<n;++i) hash=(hash^data[i])*UINT32_C(16777619);
    for (i=0;i<4;++i) data[12+i]=(unsigned char)(hash>>(8*i));
}
static void api_image_failures(void) {
    unsigned char data[]={
        'R','B','C',0, RB_RBC_VERSION,0,0,0, 36,0,0,0, 0,0,0,0,
        0,0,1,8,1,0,0,0, OP_CONST,0,0,0, OP_FINISH,0,0,0, I_INTEGER,0,42,0
    };
    const unsigned char bad[][2]={{4,2},{18,0},{19,7},{24,OP_CELL_GET},
        {24,OP_PRIMITIVE},{24,OP_UNIT},{24,OP_ENUM_DRIVE},{24,OP_GET},{25,1},{26,1},
        {28,OP_MOVE},{32,127},{35,128}};
    size_t point,limit=0; unsigned persistent;
    api_checksum_image(data,sizeof(data));
    for (persistent=0;persistent<=1;++persistent) for (point=0;point<=limit;++point) {
        api_tracker t={0}; rb_handle_scope scope; rb_code *code=NULL;
        rb_state *s=api_open(&t,&scope);
        size_t before=t.calls;
        rb_status status;
        if (point) { t.fail_at=t.calls+point; t.fail_rest=(int)persistent; }
        status=rb_rbc_load(s,data,sizeof(data),"unit.rbc",&code);
        if (!point) {
            limit=t.calls-before;
            API_CHECK(status==RB_OK && code && limit);
        } else {
            API_CHECK(status==RB_OOM && !code);
            t.fail_at=0; rb_collect(s); rb_collect(s);
            API_CHECK(rb_rbc_load(s,data,sizeof(data),"unit.rbc",&code)==RB_OK);
        }
        API_CHECK(code->constants[0]==rb_fixnum(42));
        api_close(s,&t,&scope);
    }
    {
        api_tracker t={0}; rb_handle_scope scope; rb_code *code=NULL;
        rb_state *s=api_open(&t,&scope);
        for (point=0;point<sizeof(bad)/sizeof(*bad);++point) {
            unsigned index=bad[point][0]; unsigned char saved=data[index];
            data[index]=bad[point][1]; api_checksum_image(data,sizeof(data));
            API_CHECK(rb_rbc_load(s,data,sizeof(data),"bad.rbc",&code)==RB_EXCEPTION && !code);
            API_CHECK(rb_header_of(s->pending_error)->klass==(rb_class *)rb_header_of(s->core[RB_CORE_LOAD_ERROR]));
            data[index]=saved;
        }
        api_checksum_image(data,sizeof(data)); data[12]^=1;
        API_CHECK(rb_rbc_load(s,data,sizeof(data),"bad.rbc",&code)==RB_EXCEPTION && !code);
        api_close(s,&t,&scope);
    }
}

void rb_test_api(void) {
    api_image_failures();
    api_aliases_and_handles();
    api_copies_and_errors();
    api_reservation_failures();
    api_faults();
    api_registration_failures();
    api_reserved_drive();
    api_native_reentry();
    api_reentry_allocation_failures();
    api_native_failures();
    api_late_handle_limit();
    api_nonlocal_transfer();
    api_scope_edges();
    puts("public API aliases, handles, copies, errors, and native boundaries: passed");
}
