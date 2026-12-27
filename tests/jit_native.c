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

/* The largest differential loop has 14 sends, and method definition hooks
 * share the same table. In small cache builds sites can stay unspecialized
 * due to displacement or a secondary-way hit. Still require native execution
 * for the isolated single-site loop, check every result and serial, and
 * validate all regions that did compile. */
enum { LOOP_SENDS = 32 };
static void check_execution(const rb_state *a, rb_state *b, const char *src, int64_t plain) {
    int64_t actual = eval(b, src);
    if (plain != actual || a->instructions != b->instructions ||
        a->next_identity != b->next_identity) {
        fprintf(stderr, "%s\nbackend=%u value=%" PRId64 "/%" PRId64 " steps=%" PRIu64 "/%" PRIu64
                " identity=%" PRIu64 "/%" PRIu64 "\n", src, b->jit_mode, plain, actual, a->instructions,
                b->instructions, a->next_identity, b->next_identity);
        exit(1);
    }
    CHECK(!a->jit);
}

static void check_result(rb_state *b, const char *src, int64_t expected) {
    rb_state *a = open_vm(0);
    CHECK(eval(a, src) == expected);
    check_execution(a, b, src, expected);
    CHECK(b->jit);
    rb_close(a);
}

/* Optional source corpus, one self-contained integer-valued Ruby program
 * per line. Keep the ordinary CTest suite independent of the generator. */
static void corpus(void) {
    struct totals {
        uint64_t native, trips, published, recompiled, exits, guards, calls, inlined, aborts, batches;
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
            /* Pure built-in iterations have no bytecode backedge. A
             * backend without block compilation need not allocate a table. */
            if (!cache) {
                rb_close(b);
                continue;
            }
            CHECK(cache->committed <= cache->peak && cache->peak <= RB_JIT_PAGE);
            for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i)
                CHECK(cache->loops[i].versions <= RB_JIT_VERSIONS);
            struct totals *t = &totals[mode];
            t->native += cache->iterations || cache->call_hits || cache->iter_batches;
            t->trips += cache->iterations;
            t->published += cache->compiled;
            t->recompiled += cache->recompiled;
            t->exits += cache->side_exits;
            t->guards += cache->guards;
            t->calls += cache->call_hits;
            t->inlined += cache->inlined;
            t->aborts += cache->call_exits + cache->iter_exits;
            t->batches += cache->iter_batches;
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
               " guards=%" PRIu64 " calls=%" PRIu64 " inlined=%" PRIu64 " aborts=%" PRIu64
               " batches=%" PRIu64 "\n",
               mode == RB_JIT_DIRECT ? "direct" : "copy", count, t->native, t->trips,
               t->published, t->recompiled, t->exits, t->guards, t->calls, t->inlined, t->aborts, t->batches);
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

enum { CALL = 1, SCHEDULE = 2, ABORTED = 4, INLINE = 8, EXITED = 16, INVALID = 32,
       FIELDS = 64, WRAPPED = 128, DYNAMIC = 256, SUPER = 512, ALTERNATING = 1024,
       BATCHED = 2048, ROLLBACK = 4096 };

static void call_case(const char *src, int64_t expected, unsigned flags) {
    rb_state *a = open_vm(0), *s = open_vm(RB_JIT_DIRECT);
    s->jit_enabled = 1;
    CHECK(eval(a, src) == expected);
    check_execution(a, s, src, expected);
    rb_close(a);
    const rb_jit_cache *cache = (const rb_jit_cache *)s->jit;
    if (cache) CHECK(cache->peak <= RB_JIT_PAGE);
    if (RB_CALL_CACHE_SIZE >= LOOP_SENDS && (RB_IVAR_SHAPES || !(flags & (FIELDS | INLINE)))) {
        CHECK(cache);
        if (flags & CALL) {
            CHECK(cache->call_hits && cache->call_frames >= cache->call_hits);
            CHECK(cache->call_steps >= cache->call_frames);
        }
        if (flags & SCHEDULE) CHECK(cache->scheduled);
        if (flags & WRAPPED) CHECK(cache->wrapped);
        if (flags & DYNAMIC) CHECK(!cache->scheduled);
        if (flags & ABORTED) CHECK(cache->call_exits);
        if (flags & INLINE) CHECK(cache->inlined);
        if (flags & SUPER) CHECK(cache->inlined == 2 * cache->iterations);
        if ((flags & ALTERNATING) && RB_CALL_CACHE_SIZE >= 256)
            CHECK(cache->iterations >= 300 && cache->inlined > cache->iterations);
        if (flags & FIELDS) CHECK(cache->iterations);
        if (flags & EXITED) CHECK(cache->guards);
        if (flags & INVALID) CHECK(cache->retired);
        if (flags & BATCHED) CHECK(cache->iter_batches && cache->iter_steps >= cache->iter_batches * RB_JIT_BATCH);
        if (flags & ROLLBACK) CHECK(cache->iter_exits);
        if (!flags) CHECK(!cache->call_hits && !cache->iter_batches);
    }
    rb_close(s);
}

static void guarded_iterators(void) {
#define ITEMS "a=[]; i=0; while i<600; a.push(i); i=i+1; end; "
    call_case("s=0; 600.times { |x| s=s+x }; s", 179700, BATCHED);
    call_case("s=0; (0...600).each { |x| s=s+x }; s", 179700, BATCHED);
    call_case("s=0; (-200..399).each { |x| s=s+x }; s", 59700, BATCHED);
    call_case("s=0; (4611686018427387500..4611686018427387903).each { |x| s=s+1 }; s",
              404, BATCHED);
    call_case("s=0; (-4611686018427387904...-4611686018427387000).each { |x| s=s+1 }; s",
              904, BATCHED);
    call_case("s=0; (1..600).each { |x| s=s+1 if x%2==0 }; s", 300, BATCHED);
    call_case(ITEMS "s=0; a.each { |x| s=s+x }; s", 179700, BATCHED);
    call_case(ITEMS "s=0; b=a.map { |x| s=s+x; x*3+1 }; b.length+b[124]+b[599]+s",
              182471, BATCHED);
    /* The failing batch includes writes both to the captured accumulator
     * and to the result buffer. The VM must see neither write twice. */
    call_case(ITEMS "a[212]=3.5; s=0; b=a.map { |x| s=s+1; x*2 }; "
              "s+b[212].to_i+b[213]+b[-1]+b.length", 2831, BATCHED | ROLLBACK);
    call_case(ITEMS "s=0; begin; a.map { |x| s=s+1; 37%(x-243) }; rescue ZeroDivisionError; s; end",
              244, BATCHED | ROLLBACK);
    call_case("s=0; begin; 600.times { |x| s=s+1; 37%(x-243) }; rescue ZeroDivisionError; s; end",
              244, BATCHED | ROLLBACK);
    call_case(ITEMS "s=0; b=a.map { |x| y=x; y=4 if x==400; s=s+y; y }; s+b[400]+b[-1]+b.length",
              180507, BATCHED);
    call_case(ITEMS "s=0; a.each { |x| s=s+x; a.clear if x==250 }; s", 31375, 0);
    call_case(ITEMS "s=0; b=a.map { |x| a.push(3) if x==401; s=s+x }; s+b.length+b[-1]",
              360007, 0);
    call_case("s=0; 600.times { |x| s=s+x; break if x==349 }; s", 61075, BATCHED | ROLLBACK);
    call_case(ITEMS "limit=447; a.detect {|x| x>limit}", 448, BATCHED | ROLLBACK);
    call_case(ITEMS "a.find(->(){42}) {|x| x>699}", 42, BATCHED);
    call_case(ITEMS "a[342]=3.5; a.find {|x| x>=514}", 514, BATCHED | ROLLBACK);
    call_case(ITEMS "def limit(x); ->(v){v>x}; end; a.find(&limit(470))", 471, BATCHED);
    call_case(ITEMS "s=0; a.find {|x| s=s+1; x>424}; s", 426, BATCHED | ROLLBACK);
    /* Ruby extensions use the same machinery, including a nested self
     * send, two yields, separate captures and a nonlocal return. */
    call_case(ITEMS "class Array; def double_sum; total=0; each {|x| total+=x*2 }; "
              "total; end; end; a.double_sum", 359400, BATCHED);
    call_case(ITEMS "class Array; def score(x); x*2; end; def scores; map {|x| score(x)+1 }; "
              "end; end; b=a.scores; b[311]+b[-1]+b.length", 2422, BATCHED);
    call_case(ITEMS "class Array; def scan(limit); each {|x| return x if x>=limit }; "
              "nil; end; end; a.scan(486)", 486, BATCHED | ROLLBACK);
    call_case(ITEMS "class Array; def call_twice; each {|x| yield(x); yield(x+1) }; end; end; "
              "s=0; a.call_twice {|x| s=s+x }; s", 360000, BATCHED);
    call_case(ITEMS "class Array; def add_map(c); map {|x| c=c+1; yield(x)+c}; end; end; "
              "s=0; b=a.add_map(4) {|x| s=s+1; 2*x }; s+b[305]+b[-1]+b.length", 3922, BATCHED);
    call_case(ITEMS "class Array; def adjust; map {|x| yield(x*3) }; end; end; "
              "s=0; begin; a.adjust {|x| s=s+1; 17%(x-1227) }; rescue ZeroDivisionError; s; end",
              410, BATCHED | ROLLBACK);
    call_case(ITEMS "class Array; def list; map {|x| yield(x)}; end; end; "
              "def sticky(s); ->(x){s=s+x}; end; f=sticky(1); b=a.list(&f); b[-1]+f.call(0)",
              359402, BATCHED);
#undef ITEMS
}

static const char lambda_program[] =
    "def twice(x); yield(x); yield(x+1); end; def inc(x); x+7; end; "
    "def apply(v,p); p.call(inc(v)); end; def run(cb); i=0; t=0; while i<360; "
    "twice(3) { |v| t=t+apply(v,cb) }; i=i+1; end; t; end; run(->(x){inc(x)*2})";

static void guarded_calls(void) {
    call_case("def drive(n,&b); if n>1; yield(n); drive(n-1,&b); else; yield(n); end; end; "
              "def run; i=0; s=0; while i<360; drive(4) { |v| s=(s*3+v)%577 }; "
              "i=i+1; end; s; end; run", 0, CALL | SCHEDULE);
    call_case(lambda_program, 25200, CALL | SCHEDULE);
    /* A result used by the producer controls the following yield. */
    call_case("def select_more(x); if yield(x)>3; yield(x+1); else; yield(x+2); end; end; "
              "def run; i=0; t=0; while i<360; select_more(3) { |v| t=t+v; (v+i)%10 }; "
              "i=i+1; end; t; end; run", 2664, CALL | DYNAMIC);
    /* A failed second yield must not publish the first one's increment. */
    call_case("def twice(x); yield(x); yield(x+1); end; def run; i=0; t=0; while i<360; d=3; "
              "begin; twice(4) { |v| t=t+1; x=v%d; d=0 if i==300 }; "
              "rescue ZeroDivisionError; t=t+7; end; i=i+1; end; t; end; run",
              727, CALL | SCHEDULE | ABORTED);
    call_case("def twice(x); yield(x); yield(x+1); end; i=0; s=0; while i<400; x=3; "
              "x=4611686018427387903 if i==301; twice(i){ |v| s=s+1; z=x+1 }; i=i+1; end; s",
              800, CALL | ABORTED);
    call_case("def visit(x,&b); if x>0; visit(x-1,&b); else; yield(x); end; end; "
              "def run; i=0; s=0; while i<300; n=5; n=40 if i==201; "
              "visit(n) { |v| s=s+v+1 }; i=i+1; end; s; end; run", 300, CALL | ABORTED);
    call_case("def apply(x,p); p.call(x+1); end; def pass(x); yield(x); end; "
              "def run(p,q); i=0; s=0; while i<400; pass(i) { |v| s=s+apply(v,p) }; "
              "i=i+1; p=q if i==280; end; s; end; run(->(n){n*2+3},->(n){n*4})",
              242960, CALL | ABORTED);
    call_case("def inc(x); x*3+2; end; def f(x); inc(x)+inc(x+1); end; i=0; z=0; "
              "while i<400; z=z+f(i); i=i+1; if i==300; eval('def inc(x); 7; end'); end; end; z",
              272600, CALL | INVALID);
    call_case("def twice(x); yield(x); yield(x+1); end; i=0; s=0; while i<400; "
              "twice(i) { |v| s=s+1; break if v==300 }; i=i+1; end; s", 799, 0);
    call_case("def twice(x); yield(x); yield(x+1); end; i=0; s=0; while i<400; "
              "twice(i) { |v| s=s+1; binding.eval('s') }; i=i+1; end; s", 800, 0);
    call_case("def pass(x); yield(x); end; def compute; i=0; s=0; while i<400; "
              "pass(i) { |v| s=s+v; Fiber.yield(s) if v==300 }; i=i+1; end; s; end; "
              "f=Fiber.new { compute }; f.resume; f.resume", 79800, 0);
    call_case("def repeat(x); yield(x); yield(x+1); end; def outer(n); yield(n); end; "
              "def run; s=0; other=3; i=0; while i<400; outer(i) { |x| t=x; "
              "repeat(7) { |y| t=t+y+other }; s=s+t; other=other+1 }; i=i+1; end; s; end; run",
              247800, CALL | SCHEDULE | WRAPPED);
    call_case("def repeat(x); yield(x); yield(x+1); end; def outer(n); yield(n); end; "
              "def apply(x,p); p.call(x+1); end; def run(p); s=0; i=0; while i<400; "
              "outer(i) { |x| t=x; repeat(3) { |y| t=t+apply(y,p) }; s=s+t }; "
              "i=i+1; end; s; end; run(->(v){v*3})", 90600, WRAPPED);
    /* A failure in the suffix must roll back both lexical levels. */
    call_case("def repeat(x); yield(x); yield(x+1); end; def outer(n); yield(n); end; "
              "def run; s=0; begin; i=0; while i<400; outer(i) { |x| t=x; "
              "repeat(7) { |y| t=t+y }; s=s+1; j=17%(x-350) }; i=i+1; end; s; "
              "rescue ZeroDivisionError; s; end; end; run", 351, WRAPPED | ABORTED);
}

static void call_lifetime(void) {
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS) return;
    rb_state *s = open_vm(RB_JIT_DIRECT);
    check_result(s, lambda_program, 25200);
    const rb_jit_cache *c = (const rb_jit_cache *)s->jit;
    CHECK(c->scheduled && c->committed == RB_JIT_PAGE);
    /* The method containing the send lives on. Only the argument lambda and
     * its code lose their strong roots. Recycle the weak key with new code. */
    rb_collect(s);
    rb_collect(s);
    CHECK(!c->committed && !c->used && c->retired == 1);
    CHECK(eval(s, "run(->(x){inc(x)*3})") == 37800);
    CHECK(c->committed == RB_JIT_PAGE && c->compiled == 2);
    OK(rb_set_jit_limit(s, 0));
    CHECK(!s->jit && !s->jit_mode && eval(s, "run(->(x){inc(x)*4})") == 50400);
    rb_close(s);
#ifdef RB_TEST_JIT_MAP
    for (unsigned reason = 1; reason <= 2; ++reason) {
        s = open_vm(RB_JIT_DIRECT);
        deny = reason;
        check_result(s, lambda_program, 25200);
        deny = 0;
        c = (const rb_jit_cache *)s->jit;
        CHECK(c->denied && !c->committed && !c->call_hits && s->pending_error == RB_NIL);
        rb_close(s);
        CHECK(!writing && mapped == unmapped);
    }
#endif
}

static rb_status freeze_receiver(rb_handle_scope *scope, rb_handle recv, uint32_t argc,
                                 const rb_handle *args, rb_handle *out, void *opaque) {
    (void)recv; (void)opaque;
    rb_value value;
    CHECK(argc == 1);
    OK(rb_handle_get(scope, args[0], &value));
    CHECK(rb_type(value, RB_T_OBJECT));
    rb_header_of(value)->flags |= RB_OBJ_FROZEN;
    *out = args[0];
    return RB_OK;
}

static void shape_lifetime(void) {
    if (!RB_IVAR_SHAPES || RB_CALL_CACHE_SIZE < LOOP_SENDS) return;
    /* A living class retains the method and its loop but not the receiver.
     * Only releasing the layout used by that loop should retire its page. */
    for (int keep = 0; keep < 2; ++keep) {
        rb_state *s = open_vm(RB_JIT_DIRECT);
        CHECK(eval(s, "class V; def initialize; @hot=3; end; def run; i=0; sum=0; "
                   "while i<400; sum=sum+@hot; i=i+1; end; sum; end; end; "
                   "class W; def initialize; @cold=4; end; end; 1") == 1);
        CHECK(eval(s, keep ? "W.new; K=V.new; K.run" : "V.new.run") == 1200);
        const rb_jit_cache *c = (const rb_jit_cache *)s->jit;
        CHECK(c->iterations && c->committed == RB_JIT_PAGE && c->shapes);
        uint64_t before = c->iterations;
        rb_collect(s);
        rb_collect(s);
        if (keep) {
            CHECK(!c->retired && c->committed == RB_JIT_PAGE);
            CHECK(eval(s, "K.run") == 1200);
        } else {
            CHECK(c->retired == 1 && !c->committed && !c->used);
            CHECK(eval(s, "W.new; V.new.run") == 1200);
            CHECK(c->compiled == 2 && c->recompiled == 1);
        }
        CHECK(c->iterations > before);
        rb_close(s);
    }
}

static void guarded_objects(void) {
    shape_lifetime();
    call_case("class V; def initialize; @a=3; @b=7; end; def f(n); i=0; s=0; "
              "while i<n; s=s+@a+@b; @a=i; i=i+1; end; s; end; end; V.new.f(400)",
              82204, FIELDS);
    call_case("class V; def initialize; @a=3; end; def f(n); i=0; while i<n; @a=i; "
              "if i==170; raise 'bad'; end; i=i+1; end; end; def a; @a; end; end; "
              "v=V.new; begin; v.f(300); rescue RuntimeError; v.a; end", 170, FIELDS);
    call_case("class Item; def initialize(w); @w=w; @n=self; end; def weight; @w; end; "
              "def step; @n; end; end; p=Item.new(7); i=0; s=0; while i<300; "
              "s=s+p.weight; p=p.step; i=i+1; end; s", 2100, INLINE);
    call_case("class V; def initialize(x); @a=x; end; def v(i); i+@a; end; end; "
              "a=[V.new(3),V.new(5)]; i=0; s=0; while i<400; s=s+a[i%2].v(i); i=i+1; end; s",
              81400, INLINE);
    call_case("class V; def initialize(x); @a=x; end; def v(i); i+@a; end; end; "
              "class W<V; def v(i); super(i)+2; end; alias_method(:score,:v); end; "
              "x=W.new(4); i=0; s=0; while i<400; s=s+x.score(i); i=i+1; end; s",
              82200, INLINE | SUPER);
    call_case("class V; def initialize(x); @a=x; end; def v(i); i+@a; end; end; "
              "class W<V; def v(i); super(i)+2; end; end; a=[V.new(3),W.new(5)]; "
              "i=0; s=0; while i<400; s=s+a[i%2].v(i); i=i+1; end; s",
              81800, INLINE | ALTERNATING);
    /* The old parent must be retired before the next super dispatch. */
    call_case("class V; def initialize; @a=4; end; def v(i); i+@a; end; end; "
              "class W<V; def v(i); super(i)+2; end; end; x=W.new; i=0; s=0; "
              "while i<400; s=s+x.v(i); i=i+1; if i==300; "
              "eval('class V; def v(i); 5; end; end'); end; end; s",
              47350, INLINE | INVALID);
    call_case("class V; def initialize(x); @a=x; end; def v; @a; end; end; "
              "class W<V; def v; 8; end; end; x=V.new(3); y=W.new(6); i=0; s=0; "
              "while i<400; s=s+x.v; i=i+1; if i==300; x=y; end; end; s", 1700, INLINE | EXITED);
    call_case("class Item; def initialize(w); @w=w; end; def weight; @w; end; "
              "def bump; @w=12; @new=7; end; end; x=Item.new(4); i=0; s=0; while i<300; "
              "s=s+x.weight; i=i+1; x.bump if i==200; end; s", 2000, INLINE | EXITED);
    call_case("class Item; def initialize(w); @w=w; end; def weight; @w*2; end; end; "
              "x=Item.new(4); i=0; s=0; while i<300; s=s+x.weight; i=i+1; if i==200; "
              "eval('class Integer; def *(v); 17; end; end'); end; end; s", 3300, INLINE | INVALID);
    /* Freeze from C between two entries to the same write loop. */
    const char *src = "class V; def initialize; @a=0; end; def f(n); i=0; "
        "while i<n; @a=i; i=i+1; end; @a; end; def value; @a; end; end; "
        "v=V.new; v.f(300); freeze_here(v); begin; v.f(2); rescue FrozenError; v.value; end";
    rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
    OK(rb_define_native(a, "freeze_here", freeze_receiver, NULL));
    OK(rb_define_native(b, "freeze_here", freeze_receiver, NULL));
    CHECK(eval(a, src) == 299);
    check_execution(a, b, src, 299);
    CHECK(b->jit);
    if (RB_IVAR_SHAPES && RB_CALL_CACHE_SIZE >= LOOP_SENDS)
        CHECK(((rb_jit_cache *)b->jit)->iterations);
    rb_close(a);
    rb_close(b);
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
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS && !cache->committed) {
        rb_collect(s);
        CHECK(eval(s, "1+2; f(300)") == 300);
    }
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
    CHECK(value == 300 && s->jit == &limited->profile);
    CHECK(RB_CALL_CACHE_SIZE >= LOOP_SENDS ? limited->denied == 1 : limited->denied <= 1);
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
    unsigned unprotected_before = mapped - protected;
    for (deny = 1; deny <= 2; ++deny) {
        s = open_vm(RB_JIT_DIRECT);
        CHECK(eval(s, loop) == 300);
        rb_jit_cache *cache = (rb_jit_cache *)s->jit;
        CHECK(cache && cache->denied == 1 && !cache->committed && !cache->entries);
        CHECK(s->pending_error == RB_NIL && !writing);
        rb_close(s);
    }
    deny = 0;
    CHECK(mapped && protected && unmapped == mapped && mapped - protected == unprotected_before + 1);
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
        guarded_calls();
        guarded_iterators();
        call_lifetime();
        guarded_objects();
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
