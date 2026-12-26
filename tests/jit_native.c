#include "../src/rb_internal.h"
#include <stdio.h>
#include <inttypes.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
#define OK(expr) CHECK((expr) == RB_OK)

#if RB_JIT_X64
#ifdef RB_TEST_JIT_MAP
#include <errno.h>
#include <sys/mman.h>

/* Observe the actual OS boundary without adding any fault hooks to the VM. */
static unsigned mapped, protected, unmapped, deny;
static void *writing;
void *__real_mmap(void *, size_t, int, int, int, off_t);
int __real_mprotect(void *, size_t, int);
int __real_munmap(void *, size_t);
void *__wrap_mmap(void *addr, size_t n, int prot, int flags, int fd, off_t off) {
    CHECK(!writing && n == RB_JIT_PAGE && prot == (PROT_READ | PROT_WRITE));
    if (deny == 1) { errno = ENOMEM; return MAP_FAILED; }
    writing = __real_mmap(addr, n, prot, flags, fd, off);
    CHECK(writing && writing != MAP_FAILED);
    ++mapped;
    return writing;
}
int __wrap_mprotect(void *addr, size_t n, int prot) {
    CHECK(addr == writing && n == RB_JIT_PAGE && prot == (PROT_EXEC | PROT_READ));
    if (deny == 2) { errno = EACCES; return -1; }
    writing = NULL;
    ++protected;
    return __real_mprotect(addr, n, prot);
}
int __wrap_munmap(void *addr, size_t n) {
    CHECK(addr && n == RB_JIT_PAGE && unmapped < mapped);
    if (writing) { CHECK(writing == addr && deny == 2); writing = NULL; }
    ++unmapped;
    return __real_munmap(addr, n);
}
#endif

static rb_state *open_vm(unsigned mode) {
    rb_state *s;
    OK(rb_open(NULL, &s));
    if (mode) {
        OK(rb_set_jit_limit(s, RB_JIT_PAGE));
        CHECK(s->jit_mode == RB_JIT_DIRECT && !s->jit);
        s->jit_mode = (uint8_t)mode;
    }
    return s;
}

static int64_t eval(rb_state *s, const char *src) {
    rb_handle_scope scope;
    rb_handle value;
    int64_t n;
    OK(rb_scope_open(s, &scope));
    rb_status status = rb_eval_named(&scope, src, strlen(src), "loop.rb", 1, NULL, &value);
    if (status != RB_OK) fprintf(stderr, "evaluation failed (%d) %s\n", status, src);
    CHECK(status == RB_OK);
    OK(rb_get_integer(&scope, value, &n));
    OK(rb_scope_close(&scope));
    return n;
}

enum { NATIVE, GUARD, OVERFLOW, RETIRED, INTERPRETED, EXHAUSTED, SINGLE_SITE };

/* The largest differential loop has 14 sends. In small cache builds
 * sites can stay unspecialized due to displacement or a secondary-way hit.
 * Still require native execution for the isolated single-site loop, check
 * every result and serial, and validate all regions that did compile. */
enum { LOOP_SENDS = 14 };
static void compare(unsigned mode, const char *src, int64_t expected, int kind) {
    rb_state *a = open_vm(0), *b = open_vm(mode);
    int64_t plain = eval(a, src), actual = eval(b, src);
    if (plain != expected || plain != actual || a->instructions != b->instructions ||
        a->next_identity != b->next_identity) {
        fprintf(stderr, "%s\nvalue=%" PRId64 "/%" PRId64 " steps=%" PRIu64 "/%" PRIu64
                " identity=%" PRIu64 "/%" PRIu64 "\n", src, plain, actual, a->instructions,
                b->instructions, a->next_identity, b->next_identity);
        exit(1);
    }
    rb_jit_cache *cache = (rb_jit_cache *)b->jit;
    CHECK(cache && !a->jit);
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS && kind != SINGLE_SITE && !cache->compiled) {
        CHECK(!cache->peak && !cache->denied);
        kind = INTERPRETED;
    }
    if ((kind == INTERPRETED) != (cache->compiled == 0))
        fprintf(stderr, "unexpected compilation count %" PRIu64 " for %s\n", cache->compiled, src);
    if (kind == INTERPRETED) CHECK(!cache->entries && !cache->compiled);
    else {
        CHECK(cache->compiled == 1 && cache->peak == RB_JIT_PAGE && cache->iterations > 0);
        CHECK(cache->steps > cache->iterations);
        if (kind == GUARD) CHECK(cache->guards);
        if (kind == OVERFLOW) CHECK(cache->overflows == 1);
        if (kind == RETIRED) CHECK(cache->retired == 1 && !cache->committed);
        if (kind == EXHAUSTED) CHECK(cache->denied == 1);
    }
    rb_close(a);
    rb_close(b);
}

static const char sum[] =
    "def f(n); i=0; s=0; while i<n; s=s+i; i=i+1; end; s; end; f(300)";
static const char loop[] = "i=0; while i<300; i=i+1; end; i";

static void differential(unsigned mode) {
    /* The inner loop has one send. Its comparison quickens even with a
     * single cache slot, then the block reuses that loop on each call. */
    compare(mode, "s=0; 300.times { i=0; while i<1; i=1; end; s=s+i }; s",
            300, SINGLE_SITE);
    compare(mode, sum, 44850, NATIVE);
    compare(mode, "i=0; x=7; a=0; while i<300; x=(x*17+i*13+7)%1009; "
            "if x<504; a=a+x*3+i; else; a=a+x*2-i; end; i=i+1; end; a", 336056, NATIVE);
    compare(mode, "n=250; s=0; while n>0; n=n-1; s=s-n; end; s", -31125, NATIVE);
    compare(mode, "i=0; until i==180; i=i+1; end; i", 180, NATIVE);
    compare(mode, "i=0; while i<=176; i=i+1; end; i", 177, NATIVE);
    compare(mode, "i=180; while i>=1; i=i-1; end; i", 0, NATIVE);
    compare(mode, "i=0; z=0; while i<330; i=i+1; if i<200; z=z+i; else; z=z-i; end; end; z",
            -14815, NATIVE);
    compare(mode, "a=0; b=0; c=0; d=0; i=0; while i<300; a=a+i; b=b+a; c=c+b; "
            "d=d+c; i=i+1; end; d", INT64_C(20588621235), NATIVE);
    compare(mode, "i=0; s=0; while i<220; s=s+(i+i+1)%31; i=i+1; end; s", 3264, NATIVE);
    compare(mode, "i=0; x=4611686018427387803; while i<120; i=i+1; x=x+1; end; "
            "x-4611686018427387903+i", 140, OVERFLOW);
    compare(mode, "i=0; x=-4611686018427387804; while i<120; i=i+1; x=x-1; end; "
            "x+4611686018427387904+i", 100, OVERFLOW);
    compare(mode, "def f(x,m,n); i=0; while i<n; i=i+1; x=x*m; end; x; end; "
            "f(0,3,90); f(4611686018427387903,2,1)", INT64_C(9223372036854775806), OVERFLOW);
    compare(mode, "x=101; i=0; z=0; while i<130; x=x-1; z=z+x%31; i=i+1; end; z", 1887, GUARD);
    compare(mode, "i=0; z=0; while i<300; z=z+i%8; i=i+1; end; z", 1042, NATIVE);
    compare(mode, "def f(x,n); i=0; while i<n; x=x+1; i=i+1; end; x; end; "
            "f(0,130); f(0.5,10).to_i", 10, GUARD);
    compare(mode, "def f(x,n); i=0; while i<n; x=x+1; i=i+1; end; x; end; "
            "f(0,130); f(0.5,200).to_i+f(3,17)", 220, GUARD);
    compare(mode, "i=0; v=0; begin; while i<300; i=i+1; end; ensure; v=i+10; end; v",
            310, NATIVE);
    compare(mode, "class Fail; def +(v); raise 'failure'; end; end; o=Fail.new\n"
            "def f(x,n); i=0; while i<n\n x=x+1; i=i+1; end; x; end\n"
            "f(0,130); begin; f(o,2); rescue => e; "
            "if e.backtrace[1]==\"loop.rb:3:in 'Object#f'\"; 42; else; 0; end; end", 42, GUARD);
    compare(mode, "def f(n); i=0; x=0; while i<n; x=x*3; i=i+1; end; x; end; "
            "f(130); class Integer; def *(v); 9; end; end; f(2)", 9, RETIRED);
    compare(mode, "def f(n); i=0; b=binding; while i<n; i=i+1; end; b.eval('i'); end; f(130)",
            130, INTERPRETED);
    compare(mode, "i=0; while i<220; i=i+1; end; binding.eval('i')", 220, NATIVE);
    compare(mode, "def f(n); i=0; while i<n; i=i+1; end; Fiber.yield(i); i+2; end; "
            "fiber=Fiber.new { f(210) }; fiber.resume + fiber.resume", 422, NATIVE);
    compare(mode, "f=Fiber.new { i=0; while i<120; i=i+1; Fiber.yield(i) if i==80; end; i }; "
            "f.resume+f.resume", 200, INTERPRETED);
    compare(mode, "def f(n); i=0; x=0; while i<n; x=x*3; i=i+1; end; x; end; "
            "t=Fiber.new { Fiber.yield(f(130)); f(130) }; t.resume; "
            "class Integer; def *(v); 9; end; end; t.resume", 9, RETIRED);
    compare(mode, "i=0; s=0; while i<180; i=i+1; redo if i==68; next if i==77; "
            "break if i==129; s=s+i; end; s", 8111, INTERPRETED);
    compare(mode, "i=0; while i<150; i=i+1; end; j=0; while j<160; j=j+1; end; i+j", 310, EXHAUSTED);
    compare(mode, "def f(n); i=0; s=2; while i<n; s=s+i; i=i+1; end; s; end; f(128); f(0)",
            2, NATIVE);
}

static void lifetime(void) {
    rb_state *s = open_vm(RB_JIT_DIRECT);
    CHECK(rb_set_jit_limit(s, RB_JIT_PAGE - 1) == RB_LIMIT);
    CHECK(rb_set_jit_limit(s, RB_JIT_LIMIT + 1) == RB_LIMIT);
    CHECK(s->jit_limit == RB_JIT_PAGE);
    CHECK(eval(s, "2+3") == 5 && !s->jit);
    CHECK(eval(s, "i=0; while i<63; i=i+1; end; i") == 63);
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    CHECK(cache && !cache->attempts && !cache->committed);
    size_t retained = 0;
    for (unsigned i = 0; i < 256; ++i) {
        CHECK(eval(s, loop) == 300 && cache->committed == RB_JIT_PAGE);
        CHECK(cache->used > 0 && cache->used <= RB_JIT_PAGE);
        rb_collect(s);
        rb_collect(s);
        CHECK(!cache->committed && !cache->used && cache->retired == i + 1);
        if (!i) retained = s->gc.allocated_bytes;
        else CHECK(s->gc.allocated_bytes == retained);
    }
    CHECK(cache->yields > 0);
    /* A separate method call and both loop operators must stay warm. */
    if (RB_CALL_CACHE_SIZE < 3) { rb_close(s); return; }
    CHECK(eval(s, "def f(n); i=0; while i<n; i=i+1; end; i; end; f(300)") == 300);
    CHECK(cache->committed == RB_JIT_PAGE);
    uint64_t entries = cache->entries, published = cache->compiled;
    rb_collect(s);
    CHECK(cache->committed == RB_JIT_PAGE); /* f still owns its code. */
    s->flags |= RB_STRESS;
    CHECK(eval(s, "f(81)") == 81 && cache->entries == entries);
    s->flags &= ~RB_STRESS;
    rb_collect(s);
    CHECK(eval(s, "f(30)") == 30 && cache->entries > entries && cache->compiled == published);
    s->lookup_epoch = UINT64_MAX;
    rb_lookup_changed(s);
    CHECK(!cache->committed && s->lookup_epoch == 1);
    CHECK(eval(s, "f(300)") == 300);
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS && !cache->committed) {
        rb_collect(s);
        CHECK(eval(s, loop) == 300);
    }
    CHECK(cache->committed == RB_JIT_PAGE && cache->compiled > published);
    size_t bytes = s->gc.allocated_bytes;
    size_t overhead = rb_jit_bytes(s);
    OK(rb_set_jit_limit(s, 0));
    CHECK(!s->jit_mode && !s->jit && s->gc.allocated_bytes + overhead == bytes);
    CHECK(eval(s, "f(300)") == 300 && !s->jit);
    rb_close(s);
}

static void limits(void) {
    rb_state *s = open_vm(RB_JIT_DIRECT);
    rb_code code = {0};
    size_t base = s->gc.allocated_bytes;
    s->heap_limit = base + sizeof(rb_jit_cache) - 1;
    rb_root_store(s, &s->pending_error, RB_TRUE);
    rb_jit_record(s, &code, 0);
    CHECK(!s->jit && !s->jit_mode && s->gc.allocated_bytes == base && s->pending_error == RB_TRUE);
    rb_root_store(s, &s->pending_error, RB_NIL);
    rb_close(s);
    /* Reach the threshold with the counters already installed. Enough room
     * for the Ruby call, one byte short of a new executable page. */
    static const char source[] = "->(n) { i=0; while i<n; i=i+1; end; i }";
    rb_handle_scope scope;
    rb_handle proc, short_run, long_run, result;
    int64_t value;
    s = open_vm(RB_JIT_DIRECT);
    OK(rb_scope_open(s, &scope));
    OK(rb_eval(&scope, source, sizeof(source) - 1, NULL, &proc));
    OK(rb_make_integer(&scope, RB_JIT_HOT - 1, &short_run));
    OK(rb_make_integer(&scope, 300, &long_run));
    rb_collect(s);
    OK(rb_call(&scope, proc, "call", 1, &short_run, &result));
    rb_jit_cache *limited = (rb_jit_cache *)s->jit;
    CHECK(limited && !limited->attempts);
    s->heap_limit = s->gc.allocated_bytes + RB_JIT_PAGE - 1;
    OK(rb_call(&scope, proc, "call", 1, &long_run, &result));
    OK(rb_get_integer(&scope, result, &value));
    CHECK(value == 300 && s->jit == &limited->profile && limited->denied == 1);
    CHECK(!limited->committed && !limited->entries && s->pending_error == RB_NIL);
    OK(rb_scope_close(&scope));
    rb_close(s);
    s = open_vm(RB_JIT_DIRECT);
    CHECK(eval(s, loop) == 300 && rb_jit_bytes(s) == sizeof(rb_jit_cache) + RB_JIT_PAGE);
    s->heap_limit = s->gc.allocated_bytes;
    CHECK(rb_object_new(s, RB_T_OBJECT, sizeof(rb_header), RB_CORE_OBJECT));
    CHECK(!s->jit && !s->jit_mode && s->pending_error == RB_NIL);
    rb_close(s);
#ifdef RB_TEST_JIT_MAP
    for (deny = 1; deny <= 2; ++deny) {
        s = open_vm(RB_JIT_DIRECT);
        CHECK(eval(s, loop) == 300);
        rb_jit_cache *cache = (rb_jit_cache *)s->jit;
        CHECK(cache && cache->denied == 1 && !cache->committed && !cache->entries);
        CHECK(s->pending_error == RB_NIL && !writing);
        rb_close(s);
    }
    deny = 0;
    CHECK(mapped && protected && unmapped == mapped && mapped == protected + 1);
#endif
}
#endif

int main(void) {
    rb_state *s;
    OK(rb_open(NULL, &s));
    CHECK(rb_set_jit_limit(NULL, 4096) == RB_BAD_HANDLE);
    OK(rb_set_jit_limit(s, 0));
#if RB_JIT_X64
    if (s->fast_alloc) {
        rb_close(s);
        differential(RB_JIT_DIRECT);
#if RB_JIT_TEMPLATES
        differential(RB_JIT_COPY);
#endif
        if (RB_CALL_CACHE_SIZE > 1) {
            lifetime();
            limits();
        }
        return 0;
    }
#endif
    CHECK(rb_set_jit_limit(s, 4096) == RB_LIMIT);
    rb_close(s);
    return 0;
}
