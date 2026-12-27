#include "../src/rb_internal.h"
#include <stdio.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
#define OK(expr) CHECK((expr)==RB_OK)

static void eval_number(rb_state *s, const char *src, int64_t expected) {
    rb_handle_scope scope;
    rb_handle value;
    int64_t n;
    OK(rb_scope_open(s, &scope));
    OK(rb_eval(&scope, src, strlen(src), NULL, &value));
    OK(rb_get_integer(&scope, value, &n));
    CHECK(n == expected);
    OK(rb_scope_close(&scope));
}

static unsigned sites(rb_state *s, int method, uint32_t hits) {
    unsigned n = 0;
    CHECK(s->jit);
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_site *site = &s->jit->sites[i];
        if (site->code && (site->pc == RB_JIT_ENTRY) == method && (!hits || site->hits == hits))
            ++n;
    }
    return n;
}

static void execution(void) {
    rb_state *s;
    OK(rb_open(NULL, &s));
    eval_number(s, "def inc(n); n+1; end; inc(1)", 2);
    CHECK(!s->jit && !s->jit_enabled);
    s->jit_enabled = 1;
    eval_number(s, "n=1; while n<0; n=n+1; end; n", 1);
    CHECK(!s->jit);
    eval_number(s, "n=0; while n<300; n=inc(n); end; n", 300);
    CHECK(sites(s, 1, 300) == 1 && sites(s, 0, 300) == 1);
    rb_collect(s);
    rb_collect(s);
    CHECK(sites(s, 0, 0) == 0 && sites(s, 1, 300) == 1);
    eval_number(s, "def inc(n); n+2; end; inc(2)", 4);
    rb_collect(s);
    rb_collect(s);
    CHECK(sites(s, 1, 1) == 1 && sites(s, 1, 300) == 0);
    rb_jit_release(s);
    s->jit_enabled = 1;
    eval_number(s, "def pause(n=3); Fiber.yield(n); n+1; end; "
                   "f=Fiber.new { pause }; f.resume+f.resume", 7);
    CHECK(sites(s, 1, 1) == 1 && sites(s, 1, 0) == 1);
    rb_jit_release(s);
    s->jit_enabled = 1;
    eval_number(s, "def give(n); yield n; end; i=0; while i<100; "
                   "i=give(i) {|x| x+1}; end; i", 100);
    CHECK(sites(s, 1, 100) == 1 && sites(s, 0, 100) == 1);
    rb_jit_release(s);
    s->jit_enabled = 1;
    eval_number(s, "i=0; while i<7; j=0; while j<11; j=j+1; end; i=i+1; end; i", 7);
    CHECK(sites(s, 0, 7) == 1 && sites(s, 0, 77) == 1);
    rb_close(s);
}

static void capacity(void) {
    rb_state *s;
    rb_code code = {0};
    OK(rb_open(NULL, &s));
    s->jit_enabled = 1;
    uint64_t base = s->gc.allocated_bytes;
    RB_JIT_METHOD(s, &code);
    for (unsigned i = 0; i < RB_JIT_CAPACITY * 2; ++i)
        RB_JIT_LOOP(s, &code, i * 4);
    CHECK(s->gc.allocated_bytes == base + sizeof(*s->jit));
    CHECK(sites(s, 1, 1) == 1 && sites(s, 0, 1) == RB_JIT_CAPACITY - 1);
    CHECK(s->jit->dropped == RB_JIT_CAPACITY + 1);
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_site *site = &s->jit->sites[i];
        if (site->pc == RB_JIT_ENTRY) site->hits = UINT32_MAX - 1;
    }
    RB_JIT_METHOD(s, &code);
    RB_JIT_METHOD(s, &code);
    CHECK(sites(s, 1, UINT32_MAX) == 1);
    rb_jit_release(s);
    CHECK(!s->jit && s->gc.allocated_bytes == base);
    /* Two headers on the same code object collide. A hole from a dead
     * neighbour must not split the surviving counter on the next hit. */
    s->jit_enabled = 1;
    RB_JIT_LOOP(s, &code, 0);
    RB_JIT_LOOP(s, &code, 4 * RB_JIT_CAPACITY);
    rb_code dead = {0};
    code.h.epoch = 1;
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
        rb_jit_site *site = &s->jit->sites[i];
        if (site->code && !site->pc) site->code = &dead;
    }
    rb_jit_prune(s, 1, 0);
    RB_JIT_LOOP(s, &code, 4 * RB_JIT_CAPACITY);
    CHECK(sites(s, 0, 0) == 1 && sites(s, 0, 2) == 1);
    rb_close(s);
}

typedef struct { size_t live; unsigned denials; } allocation_log;
static void *deny_profile(void *context, void *old, size_t before, size_t after) {
    allocation_log *log = context;
    if (!old && after == sizeof(rb_jit_profile)) {
        ++log->denials;
        return NULL;
    }
    log->live = log->live - before + after;
    if (!after) { free(old); return NULL; }
    return realloc(old, after);
}

static void pressure(void) {
    rb_state *s;
    allocation_log log = {0};
    rb_config config = {deny_profile, &log, 0};
    OK(rb_open(&config, &s));
    CHECK(rb_set_jit_limit(s, 4096) == RB_LIMIT);
    s->jit_enabled = 1;
    eval_number(s, "n=0; while n<90; n=n+1; end; n", 90);
    CHECK(!s->jit && !s->jit_enabled && log.denials == 1);
    rb_close(s);
    CHECK(log.live == 0);

    rb_code code = {0};
    OK(rb_open(NULL, &s));
    uint64_t base = s->gc.allocated_bytes;
    s->heap_limit = base;
    s->jit_enabled = 1;
    rb_root_store(s, &s->pending_error, RB_TRUE);
    RB_JIT_METHOD(s, &code);
    CHECK(!s->jit && !s->jit_enabled && s->pending_error == RB_TRUE);
    rb_root_store(s, &s->pending_error, RB_NIL);
    s->heap_limit = base + sizeof(rb_jit_profile);
    s->jit_enabled = 1;
    RB_JIT_METHOD(s, &code);
    CHECK(s->jit && s->gc.allocated_bytes == s->heap_limit);
    CHECK(rb_object_new(s, RB_T_OBJECT, sizeof(rb_header), RB_CORE_OBJECT));
    CHECK(!s->jit && !s->jit_enabled && s->pending_error == RB_NIL);
    rb_close(s);
}

int main(void) {
    execution();
    capacity();
    pressure();
    return 0;
}
