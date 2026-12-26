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

enum { NATIVE, GUARD, OVERFLOW, RETIRED, INTERPRETED, EXHAUSTED, SINGLE_SITE,
       COLD, SIDE, EXPANDED, EVICTED, POLYMORPHIC, BACKOFF, TYPE_BACKOFF };

/* The largest differential loop has 14 sends. In small cache builds
 * sites can stay unspecialized due to displacement or a secondary-way hit.
 * Still require native execution for the isolated single-site loop, check
 * every result and serial, and validate all regions that did compile. */
enum { LOOP_SENDS = 14 };
static void check_execution(const rb_state *a, rb_state *b, const char *src, int64_t plain) {
    int64_t actual = eval(b, src);
    if (plain != actual || a->instructions != b->instructions ||
        a->next_identity != b->next_identity) {
        fprintf(stderr, "%s\nbackend=%u value=%" PRId64 "/%" PRId64 " steps=%" PRIu64 "/%" PRIu64
                " identity=%" PRIu64 "/%" PRIu64 "\n", src, b->jit_mode, plain, actual, a->instructions,
                b->instructions, a->next_identity, b->next_identity);
        exit(1);
    }
    CHECK(b->jit && !a->jit);
}

static void check_result(rb_state *b, const char *src, int64_t expected) {
    rb_state *a = open_vm(0);
    CHECK(eval(a, src) == expected);
    check_execution(a, b, src, expected);
    rb_close(a);
}

/* Optional source corpus, one self-contained integer-valued Ruby program
 * per line. Keep the ordinary CTest suite independent of the generator. */
static void corpus(void) {
    struct totals {
        uint64_t native, trips, published, recompiled, exits, guards;
    } totals[RB_JIT_COPY + 1] = {{0}};
    const unsigned last = RB_JIT_TEMPLATES ? RB_JIT_COPY : RB_JIT_DIRECT;
    char line[1024];
    unsigned count = 0;
    while (fgets(line, sizeof(line), stdin)) {
        CHECK(strchr(line, '\n'));
        rb_state *a = open_vm(0);
        int64_t plain = eval(a, line);
        for (unsigned mode = RB_JIT_DIRECT; mode <= last; ++mode) {
            rb_state *b = open_vm(mode);
            check_execution(a, b, line, plain);
            const rb_jit_cache *cache = (const rb_jit_cache *)b->jit;
            CHECK(cache->committed <= cache->peak && cache->peak <= RB_JIT_PAGE);
            for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i)
                CHECK(cache->loops[i].versions <= RB_JIT_VERSIONS);
            struct totals *t = &totals[mode];
            t->native += cache->iterations != 0;
            t->trips += cache->iterations;
            t->published += cache->compiled;
            t->recompiled += cache->recompiled;
            t->exits += cache->side_exits;
            t->guards += cache->guards;
            rb_close(b);
        }
        rb_close(a);
        ++count;
    }
    CHECK(!ferror(stdin) && count);
    for (unsigned mode = RB_JIT_DIRECT; mode <= last; ++mode) {
        const struct totals *t = &totals[mode];
        printf("jit_corpus backend=%s cases=%u native_cases=%" PRIu64 " iterations=%" PRIu64
               " compiled=%" PRIu64 " recompiled=%" PRIu64 " side_exits=%" PRIu64
               " guards=%" PRIu64 "\n", mode == RB_JIT_DIRECT ? "direct" : "copy",
               count, t->native, t->trips, t->published, t->recompiled, t->exits, t->guards);
    }
}

static void compare(unsigned mode, const char *src, int64_t expected, int kind) {
    rb_state *b = open_vm(mode);
    check_result(b, src, expected);
    rb_jit_cache *cache = (rb_jit_cache *)b->jit;
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS && kind != SINGLE_SITE && !cache->compiled) {
        CHECK(!cache->peak && !cache->denied);
        kind = INTERPRETED;
    }
    /* With four cache entries the subtraction in the signed case can stay
     * unquickened until hit 512. The divisor is already negative then, so
     * the first published body handles signed operands without a replacement. */
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS && kind == POLYMORPHIC && cache->compiled == 1) {
        CHECK(cache->attempts >= 4 && !cache->mismatches && !cache->recompiled && !cache->retired);
        kind = NATIVE;
    }
    if ((kind == INTERPRETED) != (cache->compiled == 0))
        fprintf(stderr, "unexpected compilation count %" PRIu64 " for %s\n", cache->compiled, src);
    if (kind == INTERPRETED) CHECK(!cache->entries && !cache->compiled);
    else {
        if (kind == EXPANDED || kind == EVICTED || kind == POLYMORPHIC) {
            if (cache->compiled != 2 || cache->retired != 1)
                fprintf(stderr, "attempts=%" PRIu64 " compiled=%" PRIu64 " retired=%" PRIu64
                        " side=%" PRIu64 " ranked=%" PRIu64 " denied=%" PRIu64 " %s\n",
                        cache->attempts, cache->compiled, cache->retired, cache->side_exits,
                        cache->ranked, cache->denied, src);
            CHECK(cache->compiled == 2 && cache->retired == 1);
            if (kind == EXPANDED)
                CHECK(cache->recompiled == 1 && cache->side_exits == 4 && !cache->evicted);
            if (kind == EVICTED)
                CHECK(cache->evicted == 1 && cache->ranked && !cache->recompiled);
            if (kind == POLYMORPHIC)
                CHECK(cache->mismatches == 1 && cache->recompiled == 1 && !cache->evicted);
        } else CHECK(cache->compiled == 1);
        CHECK(cache->peak == RB_JIT_PAGE && cache->iterations > 0);
        CHECK(cache->steps > cache->iterations);
        if (kind == COLD) CHECK(cache->skipped && !cache->side_exits);
        if (kind == SIDE) CHECK(cache->skipped && cache->side_exits && !cache->recompiled);
        if (kind == BACKOFF) CHECK(cache->attempts == 2 && cache->backoffs &&
                                   cache->side_exits < 32 && !cache->recompiled);
        if (kind == TYPE_BACKOFF) CHECK(cache->backoffs && cache->guards && cache->guards < 32 &&
                                        !cache->recompiled && cache->iterations > 100);
        if (kind == GUARD) CHECK(cache->guards);
        if (kind == OVERFLOW) CHECK(cache->overflows == 1);
        if (kind == RETIRED) CHECK(cache->retired == 1 && !cache->committed);
        if (kind == EXHAUSTED) CHECK(cache->denied == 1);
    }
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
            -14815, EXPANDED);
    compare(mode, "a=0; b=0; c=0; d=0; i=0; while i<300; a=a+i; b=b+a; c=c+b; "
            "d=d+c; i=i+1; end; d", INT64_C(20588621235), NATIVE);
    compare(mode, "i=0; s=0; while i<220; s=s+(i+i+1)%31; i=i+1; end; s", 3264, NATIVE);
    compare(mode, "i=0; x=4611686018427387803; while i<120; i=i+1; x=x+1; end; "
            "x-4611686018427387903+i", 140, OVERFLOW);
    compare(mode, "i=0; x=-4611686018427387804; while i<120; i=i+1; x=x-1; end; "
            "x+4611686018427387904+i", 100, OVERFLOW);
    compare(mode, "def f(x,m,n); i=0; while i<n; i=i+1; x=x*m; end; x; end; "
            "f(0,3,90); f(4611686018427387903,2,1)", INT64_C(9223372036854775806), OVERFLOW);
    /* A fixed remainder bounds a following product only if every incoming
     * path defined its operand that way. Exercise another writer and a path
     * with no writer, including the first trip of a new invocation. */
    compare(mode, "def f(x,n); i=0; z=0; y=0; while i<n; if i%2==0; y=i%97; else; y=x; end; "
            "z=y*3; i=i+1; end; z; end; f(5,180); f(2000000000000000000,2)",
            INT64_C(6000000000000000000), OVERFLOW);
    compare(mode, "def f(y,n); i=0; z=0; while i<n; if i%2==1; y=i%97; end; z=y*3; "
            "i=i+1; end; z; end; f(5,180); f(2000000000000000000,1)",
            INT64_C(6000000000000000000), OVERFLOW);
    compare(mode, "i=0; s=0; while i<350; x=(i*19)%13; s=s+x*9+x*5+x*3+x*2-x*17; "
            "i=i+1; end; s", 4198, NATIVE);
    compare(mode, "x=101; i=0; z=0; while i<130; x=x-1; z=z+x%31; i=i+1; end; z", 1887, GUARD);
    compare(mode, "i=0; z=0; while i<300; z=z+i%8; i=i+1; end; z", 1042, NATIVE);
    compare(mode, "i=0; z=0; while i<500; z=z+(4294967296+i)%4; i=i+1; end; z", 750, NATIVE);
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
    /* Yield the live sum and resume with its replacement. Weight the two
     * halves differently so moving the exit by one trip changes the result. */
    compare(mode, "f=Fiber.new { i=0; s=0; while i<500; i=i+1; if i==105; s=Fiber.yield(s); "
            "end; s=s+i; end; s }; a=f.resume; b=f.resume(5); a*2+b", 130715, SIDE);
    compare(mode, "def f; i=0; begin; while i<400; i=i+1; return 7 if i==130; end; "
            "ensure; $seen=i; end; end; f+$seen", 137, SIDE);
    compare(mode, "def f; 2.times { i=0; while i<500; i=i+1; return i if i==111; end }; "
            "-1; end; f", 111, SIDE);
    compare(mode, "def f(n); i=0; s=0; while i<n; i=i+1; if i==121; s=s+f(10); end; "
            "s=s+i; end; s; end; f(300)", 45205, SIDE);
    compare(mode, "def f(n); i=0; x=0; while i<n; x=x*3; i=i+1; end; x; end; "
            "t=Fiber.new { Fiber.yield(f(130)); f(130) }; t.resume; "
            "class Integer; def *(v); 9; end; end; t.resume", 9, RETIRED);
    compare(mode, "i=0; s=0; while i<180; i=i+1; redo if i==68; next if i==77; "
            "break if i==129; s=s+i; end; s", 8111, SIDE);
    compare(mode, "i=0; while i<150; i=i+1; end; j=0; while j<160; j=j+1; end; i+j", 310, EXHAUSTED);
    compare(mode, "i=0; while i<90; i=i+1; end; j=0; while j<6000; j=j+1; end; i+j", 6090, EVICTED);
    compare(mode, "i=0; s=0; while i<5000; if i==8000; raise 'cold'; end; "
            "s=s+i; i=i+1; end; s", 12497500, COLD);
    compare(mode, "i=0; s=0; while i<5000; if i==4100; s=s+5; else; s=s+i; end; "
            "i=i+1; end; s", 12493405, SIDE);
    compare(mode, "i=0; s=0; while i<500; if i==180; binding.eval('s=300'); end; "
            "s=s+i; i=i+1; end; s", 108940, SIDE);
    compare(mode, "def f(x,n); i=0; s=0; while i<n; s=s+i%x; i=i+1; end; s; end; "
            "f(97,5000)+f(101,5000)", 487559, POLYMORPHIC);
    compare(mode, "def f(x,n); i=0; s=0; while i<n; s=s+(i-203)%x; i=i+1; end; s; end; "
            "f(13,350)+f(-101,500)+f(1,400)+f(37,200)+f(9999999999,300)",
            INT64_C(2029999964339), POLYMORPHIC);
    compare(mode, "def f(x,n); i=0; s=0; while i<n; s=s+i%x; i=i+1; end; s; end; "
            "f(5,200); f(7,200); begin; f(0,10); rescue ZeroDivisionError; 77; end", 77, POLYMORPHIC);
    compare(mode, "def f(d,x,n); i=0; z=0; while i<n; z=z+(x+i)%d; i=i+1; end; z; end; "
            "z=f(13,0,130)+f(97,0,150); z=z+f(4294967295,4294967200,105)+f(2147483647,2147483647,91); "
            "z=z+f(4294967296,1,101)+f(-7,-95,195)+f(1,200,145); z+f(289,21,260)+f(2,1,260)",
            INT64_C(408021943247), POLYMORPHIC);
    compare(mode, "s=0; i=0; d=1; while i<800; d=d+1; s=s+(i-450)%d; i=i+1; end; s",
            126615, NATIVE);
    compare(mode, "i=0; k=0; begin; while i<400; i=i+1; if i==240; raise 'stop'; end; "
            "k=k+1; end; rescue => e; k=k+1; ensure; k=k+i; end; k", 480, SIDE);
    compare(mode, "i=0; s=0; while i<20000; i=i+1; if i>99; s=s+'a'.bytesize; end; end; s",
            19901, BACKOFF);
    compare(mode, "def f(x,n); i=0; while i<n; x=x+1; i=i+1; end; x; end; "
            "f(0,100); 100.times { f(0.5,100) }; f(7,5000)", 5007, TYPE_BACKOFF);
    compare(mode, "i=0; x=0; while i<300; i=i+1; if i==100; "
            "eval('class Integer; def *(other); 41; end; end'); end; x=x*3; end; x", 41, RETIRED);
    compare(mode, "def f(n); i=0; s=2; while i<n; s=s+i; i=i+1; end; s; end; f(128); f(0)",
            2, NATIVE);
}

static rb_status collect_and_eval(rb_handle_scope *scope, rb_handle recv, uint32_t argc,
                                  const rb_handle *args, rb_handle *out, void *opaque) {
    (void)recv;
    int64_t i;
    CHECK(argc == 1);
    OK(rb_get_integer(scope, args[0], &i));
    CHECK(i == 140 && ++*(unsigned *)opaque == 1);
    rb_collect(scope->state);
    return rb_eval(scope, "40+2", 4, NULL, out);
}

static void reentry(unsigned mode) {
    const char *src = "i=0; z=0; while i<360; i=i+1; if i==140; z=z+collect_here(i); end; "
                      "z=z+1; end; z";
    rb_state *a = open_vm(0), *b = open_vm(mode);
    unsigned first = 0, second = 0;
    OK(rb_define_native(a, "collect_here", collect_and_eval, &first));
    OK(rb_define_native(b, "collect_here", collect_and_eval, &second));
    CHECK(eval(a, src) == 402 && eval(b, src) == 402 && first == 1 && second == 1);
    CHECK(a->instructions == b->instructions && a->next_identity == b->next_identity);
    rb_jit_cache *cache = (rb_jit_cache *)b->jit;
    CHECK(cache && cache->compiled == 1 && cache->side_exits == 1 && cache->iterations > 240);
    rb_close(a);
    rb_close(b);
}

static void competition(unsigned mode) {
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS) return;
    rb_state *s = open_vm(mode);
    OK(rb_set_jit_limit(s, 2 * RB_JIT_PAGE));
    s->jit_mode = (uint8_t)mode;
    /* b overwrites the scratch that recorded a's first path. The second
     * version must retain that path, including on a fresh invocation. */
    check_result(s, "def a(n); i=0; v=0; while i<n; if i<110; v=v+i; else; v=v-i; end; "
                 "i=i+1; end; v; end; def b; j=0; while j<120; j=j+1; end; j; end; "
                 "a(80)+b+a(300)+a(80)", -26420);
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    CHECK(cache->compiled == 3 && cache->recompiled == 1 && cache->side_exits == 4);
    CHECK(cache->peak == 2 * RB_JIT_PAGE && !cache->evicted && !cache->denied);
    rb_close(s);

    s = open_vm(mode);
    check_result(s, "def a(n); i=0; while i<n; i=i+1; end; i; end; "
                 "def b(n); j=0; while j<n; j=j+1; end; j; end; "
                 "a(90)+b(6000)+a(45000)+b(100000)+a(200000)", 351090);
    cache = (rb_jit_cache *)s->jit;
    CHECK(cache->peak == RB_JIT_PAGE && cache->committed == RB_JIT_PAGE);
    CHECK(cache->compiled >= 2 && cache->compiled <= 2 * RB_JIT_VERSIONS);
    CHECK(cache->evicted == cache->compiled - 1 && cache->ranked >= cache->evicted);
    CHECK(cache->recompiled == cache->compiled - 2 && cache->attempts < 24);
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i)
        CHECK(cache->loops[i].versions <= RB_JIT_VERSIONS);
    rb_close(s);
}

static void boundaries(unsigned mode) {
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS) return;
    reentry(mode);
    /* Two full batches. At least 16 instructions per trip give a batch
     * count larger than the 16-bit counter of an individual native slice. */
    rb_state *s = open_vm(mode);
    check_result(s, "i=0; s=0; while i<9216; s=s+1; s=s+1; s=s+1; s=s+1; s=s+1; s=s+1; "
                 "s=s+1; s=s+1; s=s+1; s=s+1; s=s+1; s=s+1; i=i+1; end; s", 110592);
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    CHECK(cache->iterations == 9216 - RB_JIT_HOT - 2);
    CHECK(cache->yields == cache->iterations / 64 && cache->entries == cache->yields + 1);
    CHECK(cache->steps >= cache->iterations * 16 && !cache->guards && !cache->side_exits);
    rb_close(s);
    /* The first trip after a poll must still take the exact cold exit. */
    compare(mode, "i=0; s=0; while i<500; i=i+1; if i==129; s=s+10; end; s=s+i; end; s",
            125260, SIDE);
    /* An operator replacement invalidates the generic second version and
     * the associated quickened interpreter instruction together. */
    s = open_vm(mode);
    check_result(s, "def f(d,n); i=0; z=0; while i<n; z=z+i%d; i=i+1; end; z; end; "
                 "f(17,300); f(19,300); class Integer; def %(v); 500; end; end; f(17,3)", 1500);
    cache = (rb_jit_cache *)s->jit;
    CHECK(cache->compiled == 2 && cache->recompiled == 1 && cache->retired == 2);
    CHECK(!cache->committed && !cache->used && !s->jit_trace && !cache->recorded);
    rb_close(s);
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
    rb_collect(s);
    CHECK(!s->jit_trace && !cache->recorded);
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
    if (RB_CALL_CACHE_SIZE >= LOOP_SENDS) {
        /* A failed replacement already released its old page. No stale
         * entry may run, or be released a second time by the next sweep. */
        for (unsigned reason = 1; reason <= 2; ++reason) {
            s = open_vm(RB_JIT_DIRECT);
            CHECK(eval(s, "def f(d); i=0; z=0; while i<300; z=z+i%d; i=i+1; end; z; end; "
                       "f(17)") == 2367);
            rb_jit_cache *cache = (rb_jit_cache *)s->jit;
            CHECK(cache->compiled == 1 && cache->committed == RB_JIT_PAGE);
            deny = reason;
            CHECK(eval(s, "f(19)") == 2670);
            deny = 0;
            CHECK(cache->retired == 1 && !cache->used && !cache->committed && cache->denied == 1);
            CHECK(eval(s, "f(17)") == 2367 && cache->attempts == 2 && s->pending_error == RB_NIL);
            rb_collect(s);
            rb_close(s);
            CHECK(!writing && mapped == unmapped);
        }
    }
#endif
}
#endif

int main(int argc, char **argv) {
    int run_corpus = argc == 2 && !strcmp(argv[1], "--corpus");
    CHECK(argc == 1 || run_corpus);
    rb_state *s;
    OK(rb_open(NULL, &s));
    CHECK(rb_set_jit_limit(NULL, 4096) == RB_BAD_HANDLE);
    OK(rb_set_jit_limit(s, 0));
#if RB_JIT_X64
    if (s->fast_alloc) {
        rb_close(s);
        if (run_corpus) { corpus(); return 0; }
        differential(RB_JIT_DIRECT);
        competition(RB_JIT_DIRECT);
        boundaries(RB_JIT_DIRECT);
#if RB_JIT_TEMPLATES
        differential(RB_JIT_COPY);
        competition(RB_JIT_COPY);
        boundaries(RB_JIT_COPY);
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
    if (run_corpus) {
        fputs("The differential corpus requires native JIT support.\n", stderr);
        return 1;
    }
    return 0;
}
