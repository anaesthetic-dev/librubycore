#include "../src/rb_internal.h"
#include <stdio.h>
#include <inttypes.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
#define OK(expr) CHECK((expr) == RB_OK)

#ifdef RB_TEST_JIT_POLLS
/* Check active polls in order, including cases where the final counters
 * happen to agree. No hook in the runtime or dependence on fixed step IDs. */
static struct { uint64_t step; uint32_t phase; } polls[1024];
static rb_state *traced;
static size_t poll_count, poll_index;
void __real_rb_gc_poll(rb_state *);
void __wrap_rb_gc_poll(rb_state *s) {
    if (s == traced && (s->gc.phase != RB_GC_IDLE || s->gc.debt >= s->gc.threshold)) {
        if (!s->jit_mode) {
            CHECK(poll_count < sizeof(polls) / sizeof(polls[0]));
            polls[poll_count].step = s->instructions;
            polls[poll_count++].phase = s->gc.phase;
        } else {
            CHECK(poll_index < poll_count);
            if (polls[poll_index].step != s->instructions || polls[poll_index].phase != s->gc.phase) {
                fprintf(stderr, "GC poll %zu, step %" PRIu64 "/%" PRIu64 ", phase %u/%u\n",
                        poll_index, polls[poll_index].step, s->instructions,
                        polls[poll_index].phase, s->gc.phase);
                exit(1);
            }
            ++poll_index;
        }
    }
    __real_rb_gc_poll(s);
}
#endif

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
    CHECK(addr && n == RB_JIT_PAGE &&
          (prot == (PROT_EXEC | PROT_READ) || prot == (PROT_READ | PROT_WRITE)));
    if (prot == (PROT_READ | PROT_WRITE)) {
        CHECK(!writing);
        if (deny == 2) { errno = EACCES; return -1; }
        writing = addr;
        return __real_mprotect(addr, n, prot);
    }
    CHECK(addr == writing);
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
       COLD, SIDE, EXPANDED, EVICTED, POLYMORPHIC, BACKOFF, TYPE_BACKOFF, PACKED };

/* The largest differential loop has 14 sends, and method definition hooks
 * share the same table. In small cache builds sites can stay unspecialized
 * due to displacement or a secondary-way hit. Still require native execution
 * for the isolated single-site loop, check every result and serial, and
 * validate all regions that did compile. */
enum { LOOP_SENDS = 32 };
static void check_execution(const rb_state *a, rb_state *b, const char *src, int64_t plain) {
    int64_t actual = eval(b, src);
    int identity_ok = (a->collections == b->collections)
        ? (a->next_identity == b->next_identity)
        : (b->collections < a->collections && b->next_identity <= a->next_identity);
    if (plain != actual || a->instructions != b->instructions || !identity_ok) {
        fprintf(stderr, "%s\nbackend=%u value=%" PRId64 "/%" PRId64 " steps=%" PRIu64 "/%" PRIu64
                " identity=%" PRIu64 "/%" PRIu64 " gc=%" PRIu64 "/%" PRIu64 "\n",
                src, b->jit_mode, plain, actual, a->instructions,
                b->instructions, a->next_identity, b->next_identity,
                a->collections, b->collections);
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
    char line[2048];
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
            t->native += cache->iterations || cache->call_hits || cache->iter_batches || cache->body_steps;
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
    /* With two cache entries, delayed quickening can skip f(0,100) and quicken
     * x+1 to Float#+ during f(0.5,100), where Float+Fixnum guards out cleanly
     * and backs off in safepoint mode. */
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS && kind == TYPE_BACKOFF &&
        cache->compiled == 1 && !cache->iterations) {
        CHECK(cache->peak == RB_JIT_PAGE && cache->backoffs && cache->guards && !cache->recompiled);
        rb_close(b);
        return;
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
        } else if (kind == PACKED) {
            CHECK(cache->compiled == 2 && !cache->retired && !cache->evicted && !cache->denied);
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
    /* Packed W^X arena: two small loops share one 4 KiB page cleanly. */
    compare(mode, "i=0; while i<150; i=i+1; end; j=0; while j<160; j=j+1; end; i+j", 310, PACKED);
    compare(mode, "i=0; while i<90; i=i+1; end; j=0; while j<6000; j=j+1; end; i+j", 6090, PACKED);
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
    /* Packed W^X arena fits all three regions inside a single 4 KiB page. */
    CHECK(cache->peak == RB_JIT_PAGE && cache->committed == RB_JIT_PAGE && !cache->evicted && !cache->denied);
    rb_close(s);

    /* Define all loops before invoking them so method publication does not
     * invalidate earlier regions; fill one 4 KiB page and force eviction. */
    s = open_vm(mode);
    char fill[4096];
    size_t pos = 0;
    for (unsigned k = 0; k < 10; ++k) {
        pos += (size_t)snprintf(fill + pos, sizeof(fill) - pos,
            "def f%u(n); i=0; x=1; y=2; z=3; while i<n; x=(x*3+i+1)%%97; "
            "y=(y*5+x+2)%%89; z=(z+x+y)%%101; i=i+1; end; z; end; ", k);
    }
    pos += (size_t)snprintf(fill + pos, sizeof(fill) - pos,
        "def hot(n); i=0; x=1; y=2; z=3; while i<n; x=(x*3+i+1)%%97; "
        "y=(y*5+x+2)%%89; z=(z+x+y)%%101; i=i+1; end; z; end; ");
    for (unsigned k = 0; k < 10; ++k)
        pos += (size_t)snprintf(fill + pos, sizeof(fill) - pos, "f%u(90); ", k);
    pos += (size_t)snprintf(fill + pos, sizeof(fill) - pos, "hot(50000)");
    CHECK(pos < sizeof(fill));
    rb_state *plain = open_vm(0);
    int64_t expected = eval(plain, fill);
    check_execution(plain, s, fill, expected);
    rb_close(plain);
    cache = (rb_jit_cache *)s->jit;
    CHECK(cache && cache->peak == RB_JIT_PAGE && cache->committed == RB_JIT_PAGE);
    CHECK(cache->evicted >= 4 && cache->ranked >= 1 && cache->compiled >= 5);
    CHECK(cache->iterations > 45000);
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
        if (flags & BATCHED) {
            if (!cache->iter_batches) fprintf(stderr, "No native iterator batches: %s\n", src);
            CHECK(cache->iter_batches && cache->iter_steps >= cache->iter_batches * RB_JIT_BATCH);
        }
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
    /* Verify JIT object specialization and retirement with > 64 live shapes. */
    {
        rb_state *s = open_vm(RB_JIT_DIRECT);
        char buf[8192];
        size_t pos = (size_t)snprintf(buf, sizeof(buf), "keep=[]; ");
        for (unsigned k = 0; k < 80; ++k) {
            pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
                "class S%u; def initialize; @f%u=%u; end; end; keep.push(S%u.new); ", k, k, k, k);
        }
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "class HighShape; def initialize; @high_a=5; @high_b=7; end; "
            "def sum; i=0; t=0; while i<400; t=t+@high_a+@high_b; i=i+1; end; t; end; end; 1");
        CHECK(pos < sizeof(buf));
        CHECK(eval(s, buf) == 1 && s->shape_chunk_count >= 2);
        CHECK(eval(s, "HighShape.new.sum") == 4800);
        const rb_jit_cache *c = (const rb_jit_cache *)s->jit;
        CHECK(c && c->iterations && c->committed == RB_JIT_PAGE && c->shapes);
        rb_collect(s);
        rb_collect(s);
        CHECK(c->retired == 1 && !c->committed && !c->used);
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
    CHECK(eval(s, loop) == 300 &&
          rb_jit_bytes(s) == sizeof(rb_jit_cache) + RB_JIT_PAGE + ((rb_jit_cache *)s->jit)->meta_bytes);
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

static void check_gc_region(const char *src, int64_t expected, int body) {
    rb_state *a = open_vm(0);
    uint64_t before = a->collections;
#ifdef RB_TEST_JIT_POLLS
    poll_count = 0;
    traced = a;
#endif
    CHECK(eval(a, src) == expected && a->collections > before);
    for (unsigned pages = 1; pages <= 4; pages *= 4) {
        rb_state *b = open_vm(RB_JIT_DIRECT);
        OK(rb_set_jit_limit(b, pages * RB_JIT_PAGE));
#ifdef RB_TEST_JIT_POLLS
        poll_index = 0;
        traced = b;
#endif
        check_execution(a, b, src, expected);
#ifdef RB_TEST_JIT_POLLS
        traced = NULL;
        CHECK(poll_count && poll_count == poll_index);
#endif
        CHECK(a->collections == b->collections && a->gc.phase == b->gc.phase);
        CHECK(a->gc.metrics.units == b->gc.metrics.units);
        CHECK(a->gc.debt == b->gc.debt && a->gc.threshold == b->gc.threshold);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        CHECK(c && c->safepoint_calls > 100 && c->peak <= pages * RB_JIT_PAGE);
        CHECK(body ? c->body_steps > 500 : c->steps > 500);
        rb_close(b);
    }
    rb_close(a);
}

static void adaptive_safepoints(void) {
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS) return;
    /* One unresolved send blocks a whole arm. Skip repeated analysis until
     * the interpreter quickens it, then compile at the next finite deadline. */
    {
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        const char *cold =
            "def later(x); if x>0; a=[x,x*2,x*3,x*4]; "
            "a[0]+a[1]+a[2]+a[3]; else; 0; end; end; "
            "def drive(x,n); i=0; t=0; while i<n; t=t+later(x); i=i+1; end; t; end; "
            "drive(0,450)";
        CHECK(eval(a, cold) == 0);
        check_execution(a, b, cold, 0);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        CHECK(c && c->sf_waits >= 2 && !c->body_retries && !c->body_compiled);
        CHECK(eval(a, "drive(1,1200)") == 12000);
        check_execution(a, b, "drive(1,1200)", 12000);
        CHECK(c->body_retries == 1 && c->body_finishes > 900);
        rb_close(a);
        rb_close(b);
    }
    /* Rejecting an unsupported callee must not suppress a replacement at
     * the same send. A cache release also discards the caller's hint. */
    {
        rb_state *s = open_vm(RB_JIT_DIRECT);
        const char *warm =
            "def convert(x); (x.to_s + '!').bytesize; end; "
            "def invoke(x); convert(x); end; "
            "def drive(n); i=0; t=0; while i<n; t=invoke(i); i=i+1; end; t; end; drive(500)";
        check_result(s, warm, 4);
        const rb_code *caller = NULL;
        for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
            const rb_jit_site *site = &s->jit->sites[i];
            if (site->code && site->code->jit_rejected) caller = site->code;
        }
        CHECK(caller && rb_jit_call_ready(caller, RB_JIT_SEND_HINTS));
        OK(rb_set_jit_limit(s, 0));
        CHECK(!caller->jit_rejected);
        OK(rb_set_jit_limit(s, RB_JIT_PAGE));
        CHECK(eval(s, "drive(500)") == 4 && caller->jit_rejected);
        CHECK(eval(s, "def convert(x); x*3+x*2+x*4+x*5; end; 1") == 1);
        CHECK(!caller->jit_rejected);
        CHECK(eval(s, "drive(500)") == 6986);
        CHECK(((const rb_jit_cache *)s->jit)->call_hits > 200);
        rb_close(s);
    }
    /* The first 64 calls can leave the sends in the other arm unquickened.
     * Reversing the same inputs should still compile the body either way. */
    const char *orders[] = {"i-99", "900-i"};
    for (unsigned i = 0; i < 2; ++i) {
        char src[512];
        snprintf(src, sizeof(src),
                 "def transform(x); if x>0; a=[x,x*2,x*3,x*4]; "
                 "a[0]+a[1]+a[2]+a[3]; else; 0; end; end; "
                 "i=0; t=0; while i<1000; t=t+transform(%s); i=i+1; end; t", orders[i]);
        rb_state *s = open_vm(RB_JIT_DIRECT);
        check_result(s, src, 4054500);
        const rb_jit_cache *c = (const rb_jit_cache *)s->jit;
        CHECK(c->body_retries == (i == 0) && c->body_compiled == 1);
        CHECK(c->body_finishes > 500 && !c->body_side_exits);
        CHECK(c->body_hits == c->body_finishes + c->body_polls);
        rb_close(s);
    }

    /* Keep one method alive through A -> B -> A. The unsupported send in
     * B should cost few native entries and leave the original code usable. */
    const char *warm =
        "def slow(x, *rest); x+1; end; "
        "def transform(x); if x>0; a=[x,x*2,x*3,x*4]; "
        "a[0]+a[1]+a[2]+a[3]; else; y=x+1; slow(y); end; end; "
        "def drive(x,n); i=0; t=0; while i<n; t=t+transform(x); i=i+1; end; t; end; "
        "drive(1,400)";
    rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
    CHECK(eval(a, warm) == 4000);
    check_execution(a, b, warm, 4000);
    rb_jit_cache *c = (rb_jit_cache *)b->jit;
    CHECK(c && c->body_finishes > 200 && !c->sf_pauses && !c->body_side_exits);
    /* A finite pause near counter saturation must still expire. */
    for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i)
        if (c->loops[i].entry && c->loops[i].kind == RB_JIT_K_SF_BODY)
            c->profile.sites[i].hits = UINT32_MAX - 1;
    const char *mixed = "drive(0,2000)", *again = "drive(1,1600)";
    CHECK(eval(a, mixed) == 4000);
    check_execution(a, b, mixed, 4000);
    CHECK(c->sf_pauses > 1 && !c->sf_resumes);
    CHECK(c->body_side_exits && c->body_side_exits < 250);
    uint64_t before = c->body_finishes;
    CHECK(eval(a, again) == 16000);
    check_execution(a, b, again, 16000);
    CHECK(c->sf_resumes && c->body_finishes > before + 900);
    CHECK(c->body_compiled == 1 && c->peak == RB_JIT_PAGE);

    /* Redefining another method invalidates the region while the code's
     * warmup byte and slot hint still survive. Reheat through the same site. */
    const char *redefine = "def slow(x); x+7; end; slow(1)";
    CHECK(eval(a, redefine) == 8);
    check_execution(a, b, redefine, 8);
    rb_collect(a);
    rb_collect(b);
    CHECK(c->committed == 0);
    uint64_t builds = c->body_compiled, retries = c->body_retries;
    before = c->body_hits;
    const char *rewarm = "drive(1,63)";
    CHECK(eval(a, rewarm) == 630);
    check_execution(a, b, rewarm, 630);
    CHECK(c->body_compiled == builds && c->body_hits == before);
    const char *hot = "drive(1,1)";
    CHECK(eval(a, hot) == 10);
    check_execution(a, b, hot, 10);
    CHECK(c->body_compiled == builds + 1 && c->body_hits == before + 1);
    CHECK(c->body_retries == retries);
    CHECK(eval(a, "drive(0,1)") == 8);
    check_execution(a, b, "drive(0,1)", 8);
    rb_close(b);
    rb_close(a);

    /* A short loop prefix ends at an unsupported varargs send, after allocating
     * a String. Both backedges and new loop entries must honor a pause. */
    b = open_vm(RB_JIT_DIRECT);
    check_result(b, "def slow_tag(*r); 'z'; end; def render; i=0; t=0; while i<4; "
                    "t=t+('x'+slow_tag(i%5)).bytesize; i=i+1; end; t; end; "
                    "total=0; 1000.times { total=total+render }; total", 8000);
    c = (rb_jit_cache *)b->jit;
    CHECK(c->sf_pauses && c->side_exits && c->entries < 400 && c->safepoint_calls);
    rb_close(b);

    /* A ~22-step loop prefix ending at an unsupported varargs send with zero
     * completed trips must pause promptly instead of exiting on every iteration,
     * then recover once behavior shifts to complete backedges (A->B->A). */
    {
        const char *setup_src =
            "def slow_tag(*r); 'z'; end; "
            "def run_stream(n, mode); i = 0; t = 0; while i < n; "
            "k = (i + 3) % 4; a = i * 7 + k; b = a % 53; c = b + k * 2; "
            "if mode == 0; s = 'k' + slow_tag(c % 6); t = t + s.bytesize + b; "
            "else; t = t + b + c; end; i = i + 1; end; t; end; 1";
        a = open_vm(0); b = open_vm(RB_JIT_DIRECT);
        CHECK(eval(a, setup_src) == 1);
        check_execution(a, b, setup_src, 1);
        int64_t r1 = eval(a, "run_stream(2000, 0)");
        check_execution(a, b, "run_stream(2000, 0)", r1);
        c = (rb_jit_cache *)b->jit;
        CHECK(c && c->sf_pauses >= 2 && c->side_exits && c->entries < 350 && c->iterations == 0);
        int64_t r2 = eval(a, "run_stream(1600, 1)");
        check_execution(a, b, "run_stream(1600, 1)", r2);
        CHECK(c->recompiled >= 1 && c->sf_resumes >= 1);
        CHECK(c->iterations > 500);
        /* Returning to the zero-trip arm re-pauses without losing exact parity. */
        uint64_t pauses_before = c->sf_pauses;
        int64_t r3 = eval(a, "run_stream(1200, 0)");
        check_execution(a, b, "run_stream(1200, 0)", r3);
        CHECK(c->sf_pauses > pauses_before);
        rb_close(b);
        rb_close(a);
    }

    /* Count initialize for exact VM steps, but do not credit its helper
     * replay as inline work when an unsupported send ends each iteration. */
    if (RB_IVAR_SHAPES) {
        b = open_vm(RB_JIT_DIRECT);
        check_result(b, "class Sample; def initialize(x,y); @x=x; @y=y; end; "
                        "def value(*r); @x+@y; end; end; "
                        "a=[]; i=0; t=0; while i<2000; v=Sample.new(i,i+1); "
                        "a[i%32]=v; t=t+v.value; i=i+1; end; t", 4000000);
        c = (rb_jit_cache *)b->jit;
        CHECK(c->sf_pauses && c->side_exits && c->entries < 300 && c->safepoint_calls);
        rb_close(b);
    }

    /* Local scalar replacement: temporary Array vanishes on the hot path
     * (zero allocations, zero helper calls), yet materializes cleanly on
     * Fixnum overflow mid-expression and respects heap_limit fallback. */
    {
        const char *def =
            "def transform(x); if x>0; a=[x,x*2,x*3,x*4]; "
            "a[0]+a[1]+a[2]+a[3]+a.length; else; 0; end; end; 1";
        a = open_vm(0); b = open_vm(RB_JIT_DIRECT);
        CHECK(eval(a, def) == 1 && eval(b, def) == 1);
        const char *warm_loop = "i=0; t=0; while i<300; t=t+transform(i+1); i=i+1; end; t";
        CHECK(eval(a, warm_loop) == 452700);
        check_execution(a, b, warm_loop, 452700);
        c = (rb_jit_cache *)b->jit;
        CHECK(c && c->body_compiled == 1 && c->body_finishes > 200 && !c->safepoint_calls);
        size_t alloc_before = b->gc.allocated_bytes;
        uint64_t col_before = b->collections;
        const char *hot_loop = "i=0; t=0; while i<400; t=t+transform(5); i=i+1; end; t";
        CHECK(eval(a, hot_loop) == 21600);
        check_execution(a, b, hot_loop, 21600);
        /* 400 calls would allocate ~41 KiB of Arrays; eval overhead alone is <4 KiB. */
        CHECK(b->gc.allocated_bytes - alloc_before < 4096 && b->collections == col_before);
        CHECK(!c->safepoint_calls);
        /* Trigger Fixnum overflow at a[0]+a[1]+a[2]+a[3]: x = 2^60 fits in x*2,
         * x*3, but x*4 overflows BEFORE OP_ARRAY; x = 2^59 fits x*4 = 2^61 < 2^62
         * and overflows at s2 + a[3] (10 * 2^59 = 5 * 2^60 > 2^62), exercising
         * cold materialization of `a` mid-expression. */
        const char *ovf = "(transform(576460752303423488) - 4) / 10";
        CHECK(eval(a, ovf) == 576460752303423488LL);
        check_execution(a, b, ovf, 576460752303423488LL);
        CHECK(c->guards >= 1 && c->safepoint_calls >= 1);
        /* Under a finite heap_limit, virtualized body declines native entry. */
        uint64_t finishes_before = c->body_finishes;
        b->heap_limit = b->gc.allocated_bytes + 65536;
        CHECK(eval(b, "transform(7)") == 74);
        CHECK(c->body_finishes == finishes_before);
        rb_close(b);
        rb_close(a);
    }
}

static void allocating_readers(void) {
    if (!RB_IVAR_SHAPES || RB_CALL_CACHE_SIZE < LOOP_SENDS) return;
    const char *cells =
        "class Cell; def initialize(x,y); @x=x; @y=y; end; def value; @x+@y; end; end; "
        "a=[]; i=0; t=0; while i<2000; v=Cell.new(i,i+1); "
        "a[i%256]=v; t=t+v.value; i=i+1; end; t";
    rb_state *b = open_vm(RB_JIT_DIRECT);
    check_result(b, cells, 4000000);
    const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
    /* []= only quickens once the array stops growing, well past the
     * first compilation. The replacement must reach the reader. */
    CHECK(c && c->recompiled && c->inlined > 1000 && c->iterations > 1000 && c->safepoint_calls);
    rb_close(b);
    check_gc_region("class Dot; def initialize(x); @x=x; end; def value; @x; end; end; "
                    "a=[]; i=0; total=0; while i<6000; obj=Dot.new(i); a[i%256]=obj; "
                    "total=total+obj.value; i=i+1; end; total", 17997000, 0);

    /* The caller and callee stay alive after their last receiver dies.
     * Reusing a shape ID for a different field must retire the old code. */
    b = open_vm(RB_JIT_DIRECT);
    CHECK(eval(b, "class V; def initialize; @val=7; end; def value; @val; end; end; "
               "class W; def initialize; @other=9; end; end; "
               "def read_all(o); a=[]; t=0; i=0; while i<500; "
               "a.push(i); t=t+o.value; i=i+1; end; t; end; read_all(V.new)") == 3500);
    c = (const rb_jit_cache *)b->jit;
    CHECK(c && c->inlined && c->shapes);
    rb_collect(b);
    rb_collect(b);
    CHECK(c->retired && !c->shapes && !c->committed);
    CHECK(eval(b, "W.new; read_all(V.new)") == 3500 && c->recompiled);
    rb_close(b);

    /* The push is already visible on a class, layout, tag or overflow
     * exit. Resuming before it or after the SEND changes the checksum. */
    const char *defs =
        "class Part; def initialize(x,y); @x=x; @y=y; end; "
        "def pad; @extra=1; self; end; def value; @x*3-@y; end; end; "
        "class Other < Part; def value; 9; end; end; "
        "ONE=Part.new(3,4); TWO=Other.new(3,4); PAD=Part.new(3,4).pad; "
        "WIDE=Part.new(2305843009213693952,4); FLOAT=Part.new(3.0,4); "
        "def tally(v,n); a=[]; i=0; sum=0; while i<n; "
        "a.push(v); sum=sum+v.value; i=i+1; end; sum+a.length; end; 1";
    const char *warm = "tally(ONE,600)";
    const char *changes[] = {
        "tally(TWO,200)", "tally(PAD,200)", "tally(FLOAT,200).to_i",
        "tally(WIDE,200)/200/3", "tally(ONE,3000)",
        "class Part; def value; @x+@y+1; end; end; tally(ONE,600)"
    };
    const int64_t values[] = {2000, 1200, 1200, INT64_C(2305843009213693951), 18000, 5400};
    rb_state *a = open_vm(0);
    b = open_vm(RB_JIT_DIRECT);
    CHECK(eval(a, defs) == 1);
    check_execution(a, b, defs, 1);
    rb_collect(a); rb_collect(b);
    CHECK(eval(a, warm) == 3600);
    check_execution(a, b, warm, 3600);
    c = (const rb_jit_cache *)b->jit;
    CHECK(c && c->inlined > 400);
    uint64_t hits = c->inlined;
    for (unsigned i = 0; i < sizeof(changes)/sizeof(changes[0]); ++i) {
        CHECK(eval(a, changes[i]) == values[i]);
        check_execution(a, b, changes[i], values[i]);
        if (i < 4) CHECK(c->inlined == hits && c->guards);
        if (i == 4) CHECK(c->inlined > hits + 1000);
    }
    CHECK(c->retired);
    rb_close(b);
    rb_close(a);
}

static void guarded_decisions(void) {
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS) return;
    /* A single case input crosses several forward edges. A subclass and a
     * singleton instance still belong to their public superclass. */
    const char *warm =
        "class Child<Hash; end; sub=Child.new; def sub.tag; 1; end; "
        "def kind(v); case v; when Array; 1; when String; 2; when Integer; 3; "
        "when Float; 4; when Hash; 5; else; 6; end; end; "
        "a=[[], 'a', 7, 0.0, sub, nil, false, :s]; i=0; t=0; "
        "while i<1600; t=t+kind(a[i%8]); i=i+1; end; t";
    rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
    CHECK(eval(a, warm) == 6600);
    check_execution(a, b, warm, 6600);
    const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
    CHECK(c && c->body_compiled && c->body_finishes > 500);
    /* Falling back at the send must preserve the receiver and argument.
     * Replacing === must invalidate even a previously hot case chain. */
    const char *changes[] = {
        "kind(Hash)",
        "def Integer.===(x); true; end; i=0; t=0; while i<500; t=t+kind(nil); i=i+1; end; t",
        "class Local; Hash=String; def tag(v); case v; when Hash; 8; when Array; 9; "
        "when String; 10; else; 11; end; end; end; "
        "o=Local.new; i=0; t=0; while i<500; t=t+o.tag('x'); i=i+1; end; t",
        "class Local; Hash=Array; end; Local.new.tag('x')"
    };
    const int64_t expected[] = {6, 1500, 4000, 10};
    for (size_t i = 0; i < sizeof(changes) / sizeof(changes[0]); ++i) {
        CHECK(eval(a, changes[i]) == expected[i]);
        check_execution(a, b, changes[i], expected[i]);
    }
    rb_close(a);
    rb_close(b);

    /* The VM charges a send for a mixed arithmetic operation, but not for
     * two immediate Floats. Out-of-range conversions exit before charging. */
    b = open_vm(RB_JIT_DIRECT);
    check_result(b, "def blend(x, y); case x; when Hash; 1; when Array; 2; "
                    "when String; 3; when Float; ((x+y)*2-y).to_i; else; 4; end; end; "
                    "i=0; t=0; while i<1200; t=t+blend(2.5,2)+blend(2.5,3.0); i=i+1; end; "
                    "t+blend(0.0,9007199254740993)", INT64_C(9007199254758992));
    c = (const rb_jit_cache *)b->jit;
    CHECK(c && c->body_finishes > 1000);
    rb_close(b);

    /* Defaults are taken only for absent names, even across allocating
     * expressions and GC polls. Explicit nil and false are both present. */
    check_gc_region(
        "def response(v, status: 7, label: 'ok'); "
        "a=[status, label, v, v+1, v+2]; "
        "if status; if label; a[0]+v; else; 2; end; else; 1; end; end; "
        "i=0; t=0; while i<1600; t=t+response(3)+response(3,status: nil)+"
        "response(3,label: false)+response(3,status: 8,label: true); i=i+1; end; t",
        38400, 1);
    b = open_vm(RB_JIT_DIRECT);
    check_result(b, "def total(a: 1, b: 2, c: 3, d: 4); x=a+b; y=c+d; x+y; end; "
                    "i=0; t=0; while i<600; t=t+total(c: 1, b: 4, a: 2)+total(d: 1); "
                    "i=i+1; end; t", 10800);
    c = (const rb_jit_cache *)b->jit;
    CHECK(c && c->body_finishes > 500);
    rb_close(b);

    /* The first missing keyword after warmup reaches a Ruby callback.
     * It must be safe to suspend and raise there, with no replay. */
    b = open_vm(RB_JIT_DIRECT);
    check_result(b, "def missing(log); log.push(1); Fiber.yield(7); raise 'missing'; end; "
                    "def charge(log, fee: missing(log)); x=fee+1; y=x*2; z=y+3; z+4; end; "
                    "log=[]; f=Fiber.new { i=0; t=0; while i<400; "
                    "t=t+charge(log,fee: 3); i=i+1; end; "
                    "begin; charge(log); rescue RuntimeError; t=t+1; ensure; log.push(2); end; t }; "
                    "raise 'bad suspend' if f.resume!=7 || log.length!=1; "
                    "v=f.resume; raise 'replay' if log.length!=2; v", 6001);
    c = (const rb_jit_cache *)b->jit;
    CHECK(c && c->body_finishes && c->body_side_exits);
    rb_close(b);
}

static void safepoint_regions(void) {
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS) return;
    /* The jump and the following allocation have distinct poll sites. */
    check_gc_region("i=0; a=[]; while i<1000; a.push([]); i=i+1; end; a.length", 1000, 0);
    check_gc_region("a=[]; 4000.times { |i| s='hello'+':'+'!'; a.push(s); "
                    "x=a.length; x+1+i+s.bytesize }; a.length", 4000, 1);
    /* A collection can become due either on the instance or on the
     * Hash allocated inside initialize. Keep both poll positions. */
    if (RB_IVAR_SHAPES)
        check_gc_region("class Item; def initialize(i); @value=i; @tags={}; end; "
                        "def read; @tags[:id]=@value; @tags[:id]; end; end; "
                        "a=[]; i=0; while i<1500; a.push(Item.new(i)); i=i+1; end; "
                        "a[1499].read+a[750].read+a[0].read", 2249, 0);

    /* A guard can fail after a write. Suspend in coerce, collect, change
     * the fee through an alias and redefine quote. Only subsequent calls
     * get the extra unit. Neither the write nor the ensure may repeat. */
    check_gc_region(
        "class Rate; def initialize(h); @h=h; end; "
        "def coerce(x); @h[:events]=@h[:events]+1; Fiber.yield(7); [x,4]; end; end; "
        "class Invoice; def quote(h,r); h[:seen]=h[:seen]+1; val=10*r; val+h[:fee]; end; end; "
        "h={:fee=>1,:seen=>0,:events=>0}; a=h; obj=Invoice.new; done=0; err=0; "
        "f=Fiber.new { i=0; sum=0; while i<1000; r=2; r=2.5 if i==200; "
        "r=nil if i==400; r=Rate.new(h) if i==500; "
        "begin; sum=sum+obj.quote(h,r); rescue TypeError; err=err+1; "
        "ensure; done=done+1; end; i=i+1; end; sum.to_i }; "
        "raise('bad suspend') if f.resume!=7 || done!=500 || h[:seen]!=501; "
        "a[:fee]=3; j=0; while j<3000; scratch=[j,'x']; j=j+1; end; "
        "class Invoice; def quote(h,r); h[:seen]=h[:seen]+1; 10*r+h[:fee]+1; end; end; "
        "v=f.resume; raise('replay') if done!=1000 || err!=1 || h[:seen]!=1000 || h[:events]!=1; v",
        22503, 1);

    /* Class.new and Array growth before sweep, then across multiple cycles. */
    const unsigned counts[] = {68, 200, 1000};
    for (unsigned i = 0; RB_IVAR_SHAPES && i < sizeof(counts) / sizeof(counts[0]); ++i) {
        unsigned n = counts[i];
        char src[512];
        int len = snprintf(src, sizeof(src),
            "class Box; def initialize(a, b); @a = a; @b = b; end; "
            "def sum; @a + @b; end; end; "
            "h = {}; arr = []; i = 0; acc = 0; "
            "while i < %u; "
            "  s = 'x' + 'y' + 'z'; "
            "  h[s] = i; "
            "  b = Box.new(i, s.bytesize); "
            "  arr.push(b); "
            "  if h.key?(s); acc = acc + h[s] + arr.length + h.length; end; "
            "  i = i + 1; "
            "end; acc + arr[%u].sum", n, n - 1);
        CHECK(len > 0 && (size_t)len < sizeof(src));
        int64_t expected = n * (n + 2) + 2;
        if (n > 68) {
            check_gc_region(src, expected, 0);
            continue;
        }
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        /* Keep the 68-iteration case strictly before the first GC sweep. */
        a->gc.threshold = b->gc.threshold = 131072;
        CHECK(eval(a, src) == expected);
        check_execution(a, b, src, expected);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        CHECK(c && c->iterations >= 4 && c->safepoint_calls > 10);
        rb_close(a);
        rb_close(b);
    }
    /* 2. Safepoint body with outer depth-1 capture, Hash/String ops, and rescue. */
    {
        const char *src =
            "def run_blk(n); yield(n); end; "
            "def test; totals = {}; labels = ['a', 'bb', 'ccc', 'dddd']; sum = 0; i = 0; "
            "while i < 200; "
            "  run_blk(i) { |idx| "
            "    k = labels[idx % 4] + ':' + labels[(idx + 1) % 4]; "
            "    prev = totals[k]; "
            "    if prev == nil; prev = 0; end; "
            "    totals[k] = prev + idx + k.bytesize; "
            "    sum = sum + totals[k]; "
            "  }; "
            "  i = i + 1; "
            "end; "
            "begin; raise 'err'; rescue RuntimeError; end; "
            "run_blk(5) { |idx| "
            "  k = labels[idx % 4] + ':' + labels[(idx + 1) % 4]; "
            "  sum = sum + totals[k]; "
            "}; sum; end; test";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        OK(rb_set_jit_limit(b, 4 * RB_JIT_PAGE));
        int64_t plain = eval(a, src);
        check_execution(a, b, src, plain);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        CHECK(c && c->body_compiled >= 1 && c->body_hits > 100 && c->body_steps > 1000);
        rb_close(a);
        rb_close(b);
    }
    /* 3. Deferred JIT release when tight heap_limit hits inside a safepoint helper. */
    {
        const char *src =
            "def work(n); out = []; i = 0; "
            "while i < n; h = {'k' => 'a' + 'b' + 'c'}; out.push(h); i = i + 1; end; "
            "out.length; end; work(100)";
        rb_state *s = open_vm(RB_JIT_DIRECT);
        OK(rb_set_jit_limit(s, 4 * RB_JIT_PAGE));
        CHECK(eval(s, src) == 100);
        const rb_jit_cache *c = (const rb_jit_cache *)s->jit;
        CHECK(c && c->iterations > 20 && c->committed > 0);
        /* Set heap_limit tight enough that allocations inside native safepoint
         * code must defer rb_jit_release, exit safely, free JIT, and succeed. */
        size_t jit_overhead = rb_jit_bytes(s);
        s->heap_limit = s->gc.allocated_bytes + 512;
        CHECK(jit_overhead > 4096);
        CHECK(eval(s, "work(80)") == 80);
        CHECK(!s->jit && !s->jit_mode && s->pending_error == RB_NIL);
        rb_close(s);
    }
    /* 4. Genuine OOM propagation from a safepoint helper when releasing JIT is not enough. */
    {
        const char *src =
            "def alloc_loop(n); out = []; i = 0; "
            "while i < n; out.push({'a' => 'hello' + 'world'}); i = i + 1; end; "
            "out.length; end; alloc_loop(100)";
        rb_state *s = open_vm(RB_JIT_DIRECT);
        OK(rb_set_jit_limit(s, 4 * RB_JIT_PAGE));
        CHECK(eval(s, src) == 100);
        CHECK(s->jit && ((const rb_jit_cache *)s->jit)->iterations > 20);
        /* Even after releasing JIT, 20000 retained Hashes cannot fit. */
        s->heap_limit = s->gc.allocated_bytes + 16384;
        rb_handle_scope scope;
        rb_handle res;
        OK(rb_scope_open(s, &scope));
        rb_status st = rb_eval(&scope, "alloc_loop(20000)", 17, NULL, &res);
        CHECK(st == RB_OOM);
        OK(rb_scope_close(&scope));
        rb_close(s);
    }
}

/* Long-lived dynamic churn: >200 dynamic classes, >400 shapes, singleton
 * methods, eval redefinition, and JIT compilation/invalidation across 1000 cycles. */
static void memory_plateau(void) {
    rb_state *s = open_vm(RB_JIT_DIRECT);
    OK(rb_set_jit_limit(s, 16 * RB_JIT_PAGE));
    const char *setup =
        "def work(x); i = 0; t = 0; while i < 80; t = t + (x + i) % 17; i = i + 1; end; t; end; 0";
    CHECK(eval(s, setup) == 0);
    size_t mid_heap = 0, end_heap = 0;
    for (unsigned c = 0; c < 1000; ++c) {
        char src[512];
        int len;
        if (c % 5 == 0) {
            unsigned id = c / 5; /* 200 distinct dynamic classes, >400 distinct shapes. */
            len = snprintf(src, sizeof(src),
                "class Dyn%u; def go(v); @a%u = v; @b%u = v + 1; @a%u + @b%u; end; end; "
                "o = Dyn%u.new; r = o.go(%u); def o.tag; 7; end; r + o.tag + work(%u)",
                id, id, id, id, id, id, c % 31, c % 13);
            CHECK(len > 0 && (size_t)len < sizeof(src));
            (void)eval(s, src);
        } else if (c % 50 == 1) {
            len = snprintf(src, sizeof(src),
                "def work(x); i = 0; t = 0; while i < 80; t = t + (x + i + %u) %% 17; i = i + 1; end; t; end; work(3)",
                c % 7);
            CHECK(len > 0 && (size_t)len < sizeof(src));
            (void)eval(s, src);
        } else {
            (void)eval(s, "work(5)");
        }
        if (c == 499) { rb_collect(s); mid_heap = (size_t)s->gc.allocated_bytes; }
    }
    rb_collect(s);
    end_heap = (size_t)s->gc.allocated_bytes;
    const rb_jit_cache *cache = (const rb_jit_cache *)s->jit;
    CHECK(cache && cache->peak <= 16 * RB_JIT_PAGE);
    CHECK(s->shape_chunk_count <= RB_SHAPE_CHUNKS);
    /* Heap must plateau once old temporary classes/shapes are collected. */
    CHECK(end_heap < mid_heap + 512u * 1024u && end_heap < 2u * 1024u * 1024u);
    rb_close(s);

    /* Regression: returning from Array#each into a compiled safepoint body
     * mid-method must resume at caller->pc, never re-entering from seed_pc. */
    {
        const char *qsort_src =
            "def bq(values)\n"
            "  if values.length <= 1; values\n"
            "  else\n"
            "    pivot = values[values.length / 2]\n"
            "    lo = []; eq = []; hi = []\n"
            "    values.each { |v| if v < pivot; lo.push(v); else; if v > pivot; hi.push(v); else; eq.push(v); end; end }\n"
            "    res = []\n"
            "    bq(lo).each { |v| res.push(v) }\n"
            "    eq.each { |v| res.push(v) }\n"
            "    bq(hi).each { |v| res.push(v) }\n"
            "    res\n"
            "  end\n"
            "end\n"
            "a = []; i = 0; while i < 120; v = (i * 73 + 19) % 257; if i % 4 == 0; v = v + 0.5; end; a.push(v); i = i + 1; end\n"
            "out = bq(a); prev = -1; sum = 0; out.each { |v| raise('order') if prev > v; prev = v; sum = sum + (v.to_f * 2).to_i }; sum";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, qsort_src);
        check_execution(a, b, qsort_src, expected);
        rb_close(a);
        rb_close(b);
    }
    /* Regression: x != nil must not infer Fixnum when x holds a String or Float. */
    {
        const char *nil_src2 =
            "def check_nz(x); if x != nil; if x == 0; 1; else; 2; end; else; 3; end; end\n"
            "t = 0; i = 0; while i < 200; v = nil; if i % 3 == 1; v = 's'; end; if i % 3 == 2; v = 0; end; t = t + check_nz(v); i = i + 1; end; t";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, nil_src2);
        check_execution(a, b, nil_src2, expected);
        rb_close(a);
        rb_close(b);
    }
}

/* Native-to-native calls, in-place self-tail recursion, guard-free nil
 * comparisons, optional-default constructors, Hash key?+[] reuse and
 * polymorphic Fixnum/String +. */
static void nested_calls_and_tail(void) {
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS) return;

    /* 1. RB_FAST_NIL_CMP: user objects, Strings and Symbol case, then
     * invalidation via ==, !=, singleton ==, Range.=== and String#==. */
    {
        const char *warm =
            "class Box; end; class Flag; end; "
            "def probe(x, s, op); r = 0; "
            "r = r + 1 if x != nil; r = r + 2 if x == nil; "
            "r = r + 4 if s == nil; "
            "case op; when :a; r + 10; when :b; r + 20; else; r + 30; end; end; "
            "BX = Box.new; FL = Flag.new; "
            "t = 0; i = 0; while i < 300; "
            "x = if i % 3 == 0; nil; elsif i % 3 == 1; BX; else; FL; end; "
            "s = if i % 2 == 0; 'ok'; else; nil; end; "
            "op = if i % 3 == 0; :a; elsif i % 3 == 1; :b; else; :c; end; "
            "t = t + probe(x, s, op); i = i + 1; end; t";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, warm);
        check_execution(a, b, warm, expected);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        CHECK(c && c->body_compiled >= 1 && c->body_finishes > 200);

        const char *overrides[] = {
            "class Box; def ==(o); true; end; end; probe(BX, 'ok', :a)",
            "class Flag; def !=(o); false; end; end; probe(FL, 'ok', :b)",
            "o = Object.new; def o.==(x); x == nil; end; probe(o, 'ok', :a)",
            "def Range.===(x); true; end; probe(FL, nil, :c)",
            "class String; def ==(o); true; end; end; probe(nil, 'hi', :a)"
        };
        for (size_t k = 0; k < sizeof(overrides) / sizeof(overrides[0]); ++k) {
            int64_t ev = eval(a, overrides[k]);
            check_execution(a, b, overrides[k], ev);
        }
        rb_close(a);
        rb_close(b);
    }

    /* 2. Optional-default positional initialize(parent = nil) in fast_construct,
     * inline shaped ivars and sf_class_new, plus redefinition and OOM. */
    if (RB_IVAR_SHAPES) {
        const char *src =
            "class Frame; def initialize(parent = nil); @parent = parent; @v = {}; end; "
            "def val; if @parent == nil; 1; else; 2; end; end; end; "
            "class Opt2; def initialize(a, b = 10, c = 20); @a = a; @b = b; @c = c; end; "
            "def sum; @a + @b + @c; end; end; "
            "def build(n); i = 0; t = 0; p = nil; while i < n; "
            "f = if i % 4 == 0; Frame.new; else; Frame.new(p); end; "
            "p = f; o = if i % 3 == 0; Opt2.new(i); elsif i % 3 == 1; Opt2.new(i, 5); else; Opt2.new(i, 5, 7); end; "
            "t = t + f.val + o.sum; i = i + 1; end; t; end; build(300)";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        const char *redef =
            "class Frame; def initialize(parent = nil); @parent = parent; @v = { :k => 9 }; end; end; build(100)";
        check_execution(a, b, redef, eval(a, redef));
        rb_close(a);
        rb_close(b);

        /* OOM inside optional-default constructor under tight heap_limit. */
        b = open_vm(RB_JIT_DIRECT);
        CHECK(eval(b, src) == expected);
        b->heap_limit = b->gc.allocated_bytes + 4096;
        rb_handle_scope sc; rb_handle res;
        OK(rb_scope_open(b, &sc));
        const char *oom_frame = "a=[]; i=0; while i<2000; a.push(Frame.new(nil)); i=i+1; end; a.length";
        CHECK(rb_eval(&sc, oom_frame, strlen(oom_frame), NULL, &res) == RB_OOM);
        OK(rb_scope_close(&sc));
        rb_close(b);
    }

    /* 3. Hash key? + [] probe reuse (SF_OP_HASH_CACHED): local & @ivar,
     * small & table-backed, falsy values, default_proc and intervening writes. */
    {
        const char *src =
            "class Store; def initialize(h); @h = h; end; "
            "def read_ivar(k); if @h.key?(k); v = @h[k]; if v == nil; 100; elsif v == false; 200; else; v; end; else; -1; end; end; "
            "def mutate_after(k); if @h.key?(k); @h[k] = 77; @h[k]; else; 0; end; end; end; "
            "def read_local(h, k); if h.key?(k); v = h[k]; if v == nil; 10; elsif v == false; 20; else; v; end; else; h[k] || -5; end; end; "
            "hs = {'a' => nil, 'b' => false}; "
            "ht = {'a' => 1, 'b' => 2, 'c' => nil, 'd' => false, 'e' => 5, 'f' => 6}; "
            "hd = Hash.new { |h, k| k.bytesize * 3 }; hd['x'] = 9; "
            "s1 = Store.new(hs); s2 = Store.new(ht); "
            "ks = ['a', 'b', 'c', 'd', 'e', 'f', 'z']; "
            "t = 0; i = 0; while i < 350; k = ks[i % 7]; "
            "t = t + s1.read_ivar(k) + s2.read_ivar(k) + read_local(hs, k) + read_local(ht, k) + read_local(hd, k); "
            "i = i + 1; end; "
            "s3 = Store.new({'m' => 1, 'n' => 2}); "
            "j = 0; while j < 100; t = t + s3.mutate_after('m'); j = j + 1; end; t";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        rb_close(a);
        rb_close(b);
    }

    /* 4. Polymorphic Fixnum/String + (RB_FAST_INT_ADD): String-first, Fixnum-first,
     * Bignum overflow and redefinition of Integer#+ and String#+. */
    {
        const char *src =
            "def add_sf(a, b); a + b; end; "
            "def add_fs(a, b); a + b; end; "
            "t = 0; i = 0; while i < 120; t = t + add_sf('a', 'bc').bytesize + add_fs(i, 3); i = i + 1; end; "
            "i = 0; while i < 200; "
            "if i % 2 == 0; t = t + add_sf(i, 7) + add_fs('x', 'yz').bytesize; "
            "else; t = t + add_sf('p', 'q').bytesize + add_fs(i, 11); end; "
            "i = i + 1; end; "
            "big = add_sf(2305843009213693952, 2305843009213693952); "
            "t + (big / 2305843009213693952)";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        const char *redef1 = "class Integer; alias _p +; def +(o); _p(o)._p(1); end; end; add_sf(10, 20)";
        check_execution(a, b, redef1, eval(a, redef1));
        const char *redef2 = "class String; def +(o); 'override'; end; end; add_sf('a', 'b').bytesize";
        check_execution(a, b, redef2, eval(a, redef2));
        rb_close(a);
        rb_close(b);
    }

    /* 5. Native-to-native calls (SF_OP_CALL_RUBY) and self-tail recursion
     * (SF_OP_TAIL_SELF): argc 0/1/2, local reset, depth > MAX_TAIL, subclass
     * & shape guards, exact backtrace on raise, SystemStackError, GC polls,
     * caller self-shape mutation, Fiber yield and heap_limit OOM. */
    {
        const char *src =
            "class Chain; def initialize(p, v); @p = p; @v = v; end; "
            "def last; if @p != nil; @p.last; else; @v; end; end; "
            "def find(k); if @v == k; @v; else; if @p != nil; @p.find(k); else; raise('miss'); end; end; end; "
            "def acc(n, s); if n == 0; s; else; acc(n - 1, s + n); end; end; "
            "def nil_local(n); if n > 0; x = 42; end; if n == 0; if x == nil; 1; else; 99; end; else; nil_local(n - 1); end; end; "
            "def tag; @extra = 1; self; end; end; "
            "class SubChain < Chain; def find(k); 777; end; end; "
            "class Wrap; def initialize(c); @c = c; end; def go(k); @c.find(k); end; end; "
            "class Lit; def initialize(v); @v = v; end; def go(k); @v; end; end; "
            "class Pair; def initialize(a, b); @a = a; @b = b; end; "
            "def run(k); a = @a.go(k); b = @b.go(k); d = @b.go(k); if a >= 0; a + b + d + 1; else; a - b; end; end; end; "
            "c = Chain.new(nil, 0); i = 1; while i <= 28; c = Chain.new(c, i); i = i + 1; end; CHAIN_C = c; "
            "sub = Chain.new(Chain.new(SubChain.new(nil, 0), 1), 2); "
            "sh = Chain.new(Chain.new(Chain.new(nil, 0).tag, 1), 2); "
            "w1 = Wrap.new(c); w2 = Wrap.new(Chain.new(Chain.new(Chain.new(Chain.new(nil, 0), 1), 2), 3)); "
            "lit = Lit.new(5); p1 = Pair.new(w2, lit); p2 = Pair.new(lit, w2); "
            "t = 0; i = 0; while i < 240; "
            "t = t + c.last + c.find(24) + c.find(0) + c.acc(20, 0) + c.nil_local(5) + "
            "sub.find(99) + sh.find(0) + (if i % 2 == 0; p1.run(0); else; p2.run(0); end); "
            "i = i + 1; end; t";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        OK(rb_set_jit_limit(b, 8 * RB_JIT_PAGE));
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        CHECK(c && c->body_compiled >= 4 && c->body_finishes > 2000 &&
              (!RB_IVAR_SHAPES || c->inlined > 30));

        /* Exact Ruby backtrace parity on raise inside SF_OP_TAIL_SELF (both
         * top-level and nested inside SF_OP_CALL_RUBY). */
        const char *bt_src =
            "def check_bt(obj, nested); "
            "begin; if nested; Wrap.new(obj).go(-1); else; obj.find(-1); end; "
            "rescue RuntimeError => e; bt = e.backtrace; "
            "h = bt.length * 1000; i = 0; while i < bt.length; h = h + bt[i].bytesize * (i + 1); i = i + 1; end; h; "
            "end; end; "
            "small = Chain.new(Chain.new(Chain.new(Chain.new(Chain.new(nil, 0), 1), 2), 3), 4); "
            "check_bt(small, false) + check_bt(small, true) + check_bt(CHAIN_C, true)";
        int64_t bt_expected = eval(a, bt_src);
        check_execution(a, b, bt_src, bt_expected);

        /* Unbounded self-tail recursion under a finite heap_limit must hit RB_OOM
         * cleanly rather than spinning forever without frame growth. */
        {
            rb_state *lim = open_vm(RB_JIT_DIRECT);
            OK(rb_set_jit_limit(lim, 4 * RB_JIT_PAGE));
            const char *inf_def = "class Inf; def spin(n); if n == 0; 0; else; spin(n - 1); end; end; end; "
                                  "INF = Inf.new; i = 0; t = 0; while i < 80; t = t + INF.spin(3); i = i + 1; end; t";
            CHECK(eval(lim, inf_def) == 0);
            lim->heap_limit = lim->gc.allocated_bytes + 65536;
            rb_handle_scope sc; rb_handle res;
            OK(rb_scope_open(lim, &sc));
            const char *inf_run = "INF.spin(-1)";
            CHECK(rb_eval(&sc, inf_run, strlen(inf_run), NULL, &res) == RB_OOM);
            OK(rb_scope_close(&sc));
            rb_close(lim);
        }

        /* Callee mutating caller's self shape must invalidate caller's cached ivar table. */
        const char *shape_src =
            "class Mut; def initialize; @x = 10; end; "
            "def grow(flag); @y = 20 if flag; 1; end; "
            "def run(flag); a = @x; grow(flag); a + @x; end; end; "
            "m = Mut.new; t = 0; i = 0; while i < 200; t = t + m.run(i == 150); i = i + 1; end; t";
        int64_t sh_expected = eval(a, shape_src);
        check_execution(a, b, shape_src, sh_expected);

        /* Fiber.yield + GC + method redefinition inside nested SF_OP_CALL_RUBY. */
        const char *fib_src =
            "class Stepper; def leaf(x); Fiber.yield(x) if x == 120; x + 1; end; "
            "def mid(x); leaf(x) + 2; end; end; "
            "st = Stepper.new; f = Fiber.new { i = 0; s = 0; while i < 200; s = s + st.mid(i); i = i + 1; end; s }; "
            "r1 = f.resume; raise('yield') if r1 != 120; "
            "j = 0; while j < 1500; tmp = [j, 'x']; j = j + 1; end; "
            "class Stepper; def leaf(x); x + 10; end; end; "
            "r1 + f.resume";
        int64_t fib_expected = eval(a, fib_src);
        check_execution(a, b, fib_src, fib_expected);

        rb_close(a);
        rb_close(b);

        /* Active GC polls mid-recursion with allocating nodes and tail chains. */
        check_gc_region(
            "class Env; def initialize(p = nil); @p = p; @h = {}; end; "
            "def put(k, v); @h[k] = v; v; end; "
            "def get(k); if @h.key?(k); @h[k]; else; if @p != nil; @p.get(k); else; 0; end; end; end; end; "
            "class Ref; def initialize(k); @k = k; end; def eval(e); e.get(@k); end; end; "
            "class Add; def initialize(l, r); @l = l; @r = r; end; def eval(e); @l.eval(e) + @r.eval(e); end; end; "
            "tree = Add.new(Ref.new('a'), Add.new(Ref.new('b'), Ref.new('c'))); "
            "i = 0; t = 0; while i < 300; "
            "e0 = Env.new(nil); e0.put('a', i % 17); e0.put('b', i % 13); "
            "e1 = Env.new(e0); e1.put('c', i % 7); e2 = Env.new(e1); e2.put('d', 1); "
            "t = t + tree.eval(e2); i = i + 1; end; t",
            5058, 1);

        /* Tight heap_limit deferred JIT release inside nested SF_OP_CALL_RUBY. */
        b = open_vm(RB_JIT_DIRECT);
        OK(rb_set_jit_limit(b, 8 * RB_JIT_PAGE));
        const char *oom_src =
            "class Maker; def leaf(i); h = {}; h['k'] = 'a' + 'b'; h['v'] = i * 2 + 1; h; end; "
            "def outer(n); out = []; i = 0; while i < n; out.push(leaf(i)); i = i + 1; end; out.length; end; end; "
            "MK = Maker.new; MK.outer(200)";
        CHECK(eval(b, oom_src) == 200);
        CHECK(b->jit && ((const rb_jit_cache *)b->jit)->body_compiled >= 1 &&
              ((const rb_jit_cache *)b->jit)->body_hits >= 16 &&
              ((const rb_jit_cache *)b->jit)->committed > 0);
        b->heap_limit = b->gc.allocated_bytes + 512;
        CHECK(eval(b, "MK.outer(80)") == 80);
        CHECK(!b->jit && !b->jit_mode && b->pending_error == RB_NIL);
        rb_close(b);
    }
}

static void fast_keywords_super_enum(void) {
    /* Fast sealed keyword entry (pre + keyreq + key + keyrest), keyword lambdas,
     * zero-env keyword super with prepend/include, public_send with kwargs,
     * OP_KEY_DEFAULT fast dispatch, and Enumerator#next/#feed/StopIteration#result leaves. */
    const char *src =
        "module KwTrace; def call(v, **opts); super(v + 1, **opts) + (opts[:bonus] || 0); end; end; "
        "class KwBase; def call(v, scale: 2, **opts); v * scale + (opts[:extra] || 0); end; "
        "def req_only(x, mult:); x * mult; end; "
        "def defaults_only(x, a: 3, b: 5); x + a * b; end; end; "
        "class KwSub < KwBase; prepend KwTrace; "
        "def call(v, flag: false, **opts); r = super(v, **opts); if flag; r + 100; else; r; end; end; end; "
        "obj = KwSub.new; "
        "lam = ->(a, b, k:) { a * k + b }; "
        "def make_enum(n); i = 0; fed = 0; while i < n; fed = fed + yield(i * 2 + 1); i = i + 1; end; fed; end; "
        "t = 0; i = 0; while i < 120; "
        "t = t + obj.call(i % 7, flag: (i % 2 == 0), scale: 3, extra: i % 5, bonus: 2); "
        "t = t + obj.defaults_only(i); "
        "t = t + obj.defaults_only(i, a: 4); "
        "t = t + obj.public_send(:req_only, i % 11, mult: 3); "
        "t = t + lam.call(i % 5, 1, k: 4); "
        "i = i + 1; end; "
        "en = to_enum(:make_enum, 12); es = 0; "
        "while true; begin; p = en.peek; v = en.next; raise('m') if p != v; en.feed(v % 5); es = es + v; "
        "rescue StopIteration => st; es = es + st.result; break; end; end; "
        "err = 0; "
        "begin; obj.req_only(1); rescue ArgumentError; err = err + 1; end; "
        "begin; obj.defaults_only(1, nope: 9); rescue ArgumentError; err = err + 2; end; "
        "begin; lam.call(1, 2); rescue ArgumentError; err = err + 4; end; "
        "begin; lam.call(1, 2, k: 1, bad: 2); rescue ArgumentError; err = err + 8; end; "
        "begin; en2 = to_enum(:make_enum, 2); en2.feed(1); en2.feed(2); rescue TypeError; err = err + 16; end; "
        "t + es + err";
    rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
    int64_t expected = eval(a, src);
    check_execution(a, b, src, expected);
    /* Verify multi-value Enumerator yield packet and OOM during **opts hash copy. */
    const char *multi =
        "def pairs; yield(1, 2); yield(3, 4); 99; end; "
        "e = to_enum(:pairs); p1 = e.peek; n1 = e.next; n2 = e.next; "
        "r = 0; begin; e.next; rescue StopIteration => st; r = st.result; end; "
        "p1[0] + p1[1] + n1[0] + n1[1] + n2[0] + n2[1] + r";
    CHECK(eval(a, multi) == 112);
    check_execution(a, b, multi, 112);
    rb_close(a);
    rb_close(b);

    /* Verify Fiber#alive? leaf, fast builtin dispatch/resume/yield, shape transition cache
     * across many child shapes, and caller self_ivars invalidation when a callee mutates shape. */
    {
        const char *fb_src =
            "f = Fiber.new { |n| s = 0; while n > 0; s = s + n; n = Fiber.yield(s); end; s }; "
            "i = 1; t = 0; while i <= 120; a = f.alive? && 1 || 0; t = t + a + f.resume(i); i = i + 1; end; "
            "t = t + f.resume(0) + (f.alive? && 1000 || 0); "
            "class BaseBox; def initialize(k); @a = k; @x1 = k + 1; @x2 = k + 2; @x3 = k + 3; end; end; "
            "class ShapeBox < BaseBox; def initialize(k); super(k); @s1 = k + 4; @s2 = k + 5; @s3 = k + 6; @s4 = k + 7; @s5 = k + 8; end; "
            "def mutate; @b = @a + 1; end; "
            "def read_after; x = @a; mutate; y = @a + @s1 + @s5 + (@b || 0); x + y; end; "
            "def pub(v, add: 1); v + add; end; end; "
            "sb = ShapeBox.new(1); st = 0; j = 0; "
            "while j < 100; b = ShapeBox.new(j); st = st + b.read_after + b.public_send(:pub, j, add: 3); j = j + 1; end; "
            "t + st";
        rb_state *fa = open_vm(0), *fb = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(fa, fb_src);
        check_execution(fa, fb, fb_src, expected);
        rb_close(fa);
        rb_close(fb);
    }

    /* Tight heap_limit OOM during **opts copy inside super and send. */
    rb_state *lim = open_vm(RB_JIT_DIRECT);
    CHECK(eval(lim, "class B; def f(x, **kw); kw; end; end; "
                    "class S < B; def f(x, **kw); super(x, **kw); end; end; "
                    "O = S.new; def run_oom; a = []; i = 0; "
                    "while i < 500; a.push(O.f(i, a: 1, b: 2, c: 3)); i = i + 1; end; a.length; end; "
                    "i = 0; while i < 80; O.f(i, a: 1, b: 2, c: 3); i = i + 1; end; 1") == 1);
    rb_collect(lim);
    lim->heap_limit = lim->gc.allocated_bytes + 4096;
    rb_handle_scope sc; rb_handle res;
    OK(rb_scope_open(lim, &sc));
    CHECK(rb_eval(&sc, "run_oom", 7, NULL, &res) == RB_OOM);
    OK(rb_scope_close(&sc));
    rb_close(lim);
}

/* Phase 4.8.7: generic SF_OP_LEAF (rb_leaf_call with explicit effect/type
 * contract) and early OP_RETURN in safepoint bodies and nested calls. */
static void leaf_and_return_ops(void) {
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS) return;
    /* 1. gc_churn-style inner loop with Integer#to_s + Ephemeral.new + fold
     * now completes native backedges with zero side exits. */
    {
        const char *src =
            "class Eph; def initialize(a, b, tag); @a = a; @b = b; @tag = tag; end; "
            "def fold; @a * 3 + @b + @tag.bytesize; end; end; "
            "def run_ephemeral(n); total = 0; i = 0; while i < n; j = 0; s = 0; "
            "while j < 4; tag = 'e' + ((i + j) % 19).to_s + ':' + j.to_s; "
            "tmp = Eph.new(i % 97, j * 5, tag); h = {'k' => tag, 'v' => tmp.fold}; "
            "arr = [h['v'], tag.bytesize, i % 13]; s = s + arr[0] + arr[1] + arr[2]; "
            "j = j + 1; end; total = total + s; i = i + 1; end; total; end; run_ephemeral(120)";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        if (RB_IVAR_SHAPES && RB_JIT_LEAF_OPS)
            CHECK(c && c->iterations > 200 && !c->side_exits && c->safepoint_calls);
        else
            (void)c;
        rb_close(b);
        rb_close(a);
    }

    /* 2. Polymorphic respond_to? (including singleton methods and respond_to_missing?),
     * Fixnum + Float, Float == nil, bit shifts, succ, <=>, empty?, delete, and
     * String subclass soundness (must NOT skip class guard after to_s). */
    {
        const char *src =
            "class M1; def initialize(v); @v = v; end; def bonus; @v + 2; end; end; "
            "class M2; def initialize(v); @v = v; end; end; "
            "class M3; def initialize(v); @v = v; end; "
            "def respond_to_missing?(m, inc = false); m == :ghost; end; "
            "def method_missing(m, *a); @v + 9; end; end; "
            "def work(obj, x, extra, h, txt); "
            "r = 0; if obj.respond_to?(:bonus); r = r + 3; end; "
            "if obj.respond_to?(:ghost); r = r + 5; end; "
            "f = x + 0.5; if extra == nil; r = r + 1; else; r = r + extra.to_i; end; "
            "k = (x % 7).to_s; s = :sym.to_s; "
            "b = ((x & 15) << 2) + ((x >> 1) & 7) + x.succ + (x <=> 10) + (-1); "
            "e = (h.empty? && 1 || 0) + (s.empty? && 2 || 0) + (x.class && 4 || 0); "
            "fr = (txt.frozen? && 8 || 0) + txt.to_s.bytesize; "
            "r + f.to_i + b + e + fr + k.bytesize; end; "
            "o1 = M1.new(4); o2 = M2.new(5); def o2.bonus; 13; end; o3 = M3.new(6); "
            "objs = [o1, o2, M2.new(7)]; ss = 'abc'; def ss.bytesize; 77; end; "
            "i = 0; t = 0; while i < 360; "
            "h = if i % 2 == 0; {'0' => 11, '3' => 17}; else; {}; end; "
            "obj = if i == 50 || i == 250; o3; else; objs[i % 3]; end; "
            "ex = if i >= 100 && i % 4 == 0; nil; else; i + 0.5; end; "
            "tx = if i == 150; ss; else; 'hi'; end; "
            "t = t + work(obj, i, ex, h, tx); i = i + 1; end; t";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        if (RB_JIT_LEAF_OPS)
            CHECK(c && c->body_compiled >= 1 && c->body_finishes > 100);
        else
            (void)c;
        rb_close(b);
        rb_close(a);
    }

    /* 3. Adversarial effect contract: aliasing mutating Array#pop to :to_s on a
     * singleton class must be rejected by sf_leaf_call's effect/return contract. */
    {
        const char *setup =
            "def fmt(x, a); t = x.to_s; a.length + (Integer === t && t || t.bytesize); end; 1";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        CHECK(eval(a, setup) == 1);
        check_execution(a, b, setup, 1);
        const char *warm = "i = 0; t = 0; while i < 120; t = t + fmt(i, [1, 2]); i = i + 1; end; t";
        int64_t rw = eval(a, warm);
        check_execution(a, b, warm, rw);
        const char *attack =
            "ba = [10, 20, 30]; class << ba; alias_method :to_s, :pop; end; fmt(ba, ba) * 100 + ba.length";
        int64_t ra = eval(a, attack);
        check_execution(a, b, attack, ra);
        rb_close(b);
        rb_close(a);
    }

    /* 4. Redefining Integer#to_s mid-run invalidates compiled SF_OP_LEAF regions. */
    {
        const char *def = "def tag_len(x); ('p:' + x.to_s + ':q').bytesize + x % 7; end; 1";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        CHECK(eval(a, def) == 1);
        check_execution(a, b, def, 1);
        const char *run = "i = 0; t = 0; while i < 120; t = t + tag_len(i); i = i + 1; end; t";
        int64_t r1 = eval(a, run);
        check_execution(a, b, run, r1);
        const char *redef = "class Integer; def to_s; 'fixed'; end; end; 1";
        CHECK(eval(a, redef) == 1);
        check_execution(a, b, redef, 1);
        int64_t r2 = eval(a, run);
        check_execution(a, b, run, r2);
        CHECK(r2 != r1);
        rb_close(b);
        rb_close(a);
    }

    /* 5. Early OP_RETURN in safepoint bodies (top-level and nested SF_OP_CALL_RUBY
     * with distinct return registers across branches). */
    {
        const char *src =
            "class Gate; def initialize(lim); @lim = lim; end; "
            "def check(x, flag); "
            "if flag && x == 0; a = @lim + 100; return a; end; "
            "if x < 0; b = @lim - x; return b; end; "
            "c = x * 3 + @lim; c + 1; end; "
            "def outer(n); i = 0; t = 0; while i < n; "
            "v = if i % 5 == 0; 0; else; if i % 7 == 0; -i; else; i; end; end; "
            "t = t + check(v, i % 2 == 0); i = i + 1; end; t; end; end; "
            "g = Gate.new(11); g.outer(300)";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        if (RB_IVAR_SHAPES)
            CHECK(c && c->body_compiled >= 1 && c->body_finishes > 150 && c->iterations > 150);
        else
            (void)c;
        rb_close(b);
        rb_close(a);
    }

    /* 6. Tight heap_limit OOM during allocating SF_OP_LEAF (Integer#to_s). */
    {
        rb_state *lim = open_vm(RB_JIT_DIRECT);
        CHECK(eval(lim, "def make_tags(n); a = []; i = 0; while i < n; "
                        "a.push('k:' + i.to_s); i = i + 1; end; a.length; end; "
                        "make_tags(120)") == 120);
        rb_collect(lim);
        lim->heap_limit = lim->gc.allocated_bytes + 4096;
        rb_handle_scope sc; rb_handle res;
        OK(rb_scope_open(lim, &sc));
        CHECK(rb_eval(&sc, "make_tags(2000)", 15, NULL, &res) == RB_OOM);
        OK(rb_scope_close(&sc));
        rb_close(lim);
    }
}

/* Pick two names with the same low index bits. In one lexical scope
 * each read displaces the other, independent of the allocator or ASLR. */
static void constant_collisions(void) {
    rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
    unsigned seen[RB_CONST_CACHE_SIZE] = {0};
    unsigned first = 0, last = 0;
    char name[40], src[256];
    for (unsigned i = 1; i <= RB_CONST_CACHE_SIZE + 1u; ++i) {
        snprintf(name, sizeof(name), "JitCollision%u", i);
        rb_value sa = rb_intern(a, name, strlen(name));
        rb_value sb = rb_intern(b, name, strlen(name));
        CHECK(rb_is_symbol(sa) && rb_is_symbol(sb));
        OK(rb_const_store(a, (rb_class *)rb_header_of(a->core[RB_CORE_OBJECT]), sa, rb_fixnum(i)));
        OK(rb_const_store(b, (rb_class *)rb_header_of(b->core[RB_CORE_OBJECT]), sb, rb_fixnum(i)));
        unsigned slot = rb_symbol_index(sb) & (RB_CONST_CACHE_SIZE - 1u);
        if (seen[slot]) { first = seen[slot]; last = i; break; }
        seen[slot] = i;
    }
    CHECK(first && last);
    snprintf(src, sizeof(src), "def read_pair; i = 0; x = 0; while i < 600; "
             "x = x + JitCollision%u + JitCollision%u; i = i + 1; end; x; end; read_pair",
             first, last);
    rb_collect(a);
    rb_collect(b);
    int64_t expected = 600 * (first + last);
    CHECK(eval(a, src) == expected);
    check_execution(a, b, src, expected);
    if (RB_CALL_CACHE_SIZE >= LOOP_SENDS)
        CHECK(b->jit && ((rb_jit_cache *)b->jit)->iterations > 100);
    snprintf(src, sizeof(src), "JitCollision%u = 101; read_pair", last);
    expected = 600 * (first + 101u);
    CHECK(eval(a, src) == expected);
    check_execution(a, b, src, expected);
    rb_close(b);
    rb_close(a);
}

/* A one-page arena must fall back cleanly. Coverage requires room for
 * both the caller and several different constructors and super methods. */
static void check_orm_regions(const char *src) {
    rb_state *a = open_vm(0);
    int64_t expected = eval(a, src);
    for (unsigned pages = 1; pages <= 16; pages *= 16) {
#ifdef RB_TEST_JIT_MAP
        unsigned live = mapped - unmapped;
#endif
        rb_state *b = open_vm(RB_JIT_DIRECT);
        OK(rb_set_jit_limit(b, pages * RB_JIT_PAGE));
        check_execution(a, b, src, expected);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        CHECK(c && c->committed <= c->peak && c->peak <= pages * RB_JIT_PAGE);
        if (pages > 1 && RB_IVAR_SHAPES && RB_JIT_ORM_OPS) {
            if (c->iterations <= 100 || c->body_finishes <= 400) {
                fprintf(stderr, "ORM trips=%" PRIu64 " finishes=%" PRIu64 " peak=%u denied=%" PRIu64 "\n",
                        c->iterations, c->body_finishes, c->peak, c->denied);
#ifdef RB_JIT_DIAG
                const rb_jit_diag *diag = rb_jit_diagnostics(b);
                for (unsigned i = 0; diag && i < RB_JIT_CAPACITY; ++i) {
                    const rb_jit_site *site = &c->profile.sites[i];
                    const rb_jit_diag_site *d = &diag->sites[i];
                    if (!site->code || ((site->pc & 3u) && site->pc != RB_JIT_BODY)) continue;
                    const rb_code *code = site->code;
                    int body = site->pc == RB_JIT_BODY;
                    if (body && d->finishes && !d->reject_reason && !d->guard_exits && !d->side_exits) continue;
                    fprintf(stderr, "%s pc=%u hits=%u retry=%u versions=%u entries=%" PRIu64
                            " guards=%" PRIu64 " sides=%" PRIu64 " unwinds=%" PRIu64
                            " polls=%" PRIu64 " last=%s@%u rejected=%s:%s@%u\n",
                            body ? "body" : "loop", d->start_pc, site->hits, c->loops[i].retry, c->loops[i].versions,
                            d->entries, d->guard_exits, d->side_exits, d->unwind_exits, d->poll_exits,
                            d->last_exit_op ? rb_jit_opcode_name(d->last_exit_op - 1u) : "-", d->last_exit_pc,
                            rb_jit_reject_name(d->reject_reason),
                            d->reject_op ? rb_jit_opcode_name(d->reject_op - 1u) : "-", d->reject_pc);
                    for (uint32_t pc = d->start_pc; pc < code->word_count; pc += 4u) {
                        uint32_t word = code->words[pc >> 2];
                        if ((word & 255u) == OP_LOOP_LEAVE) break;
                        if (code->orig_words && pc == d->last_exit_pc) word = code->orig_words[pc >> 2];
                        if ((word & 255u) != OP_SEND || word >> 24 >= code->metadata_bytes / sizeof(rb_site)) continue;
                        const rb_site *sp = &((const rb_site *)code->metadata)[word >> 24];
                        rb_value sel = code->constants[sp->selector];
                        if (!rb_is_symbol(sel)) continue;
                        const rb_name *name = (const rb_name *)b->symbols[rb_symbol_index(sel)].name;
                        if (name) fprintf(stderr, "  SEND@%u %.*s flags=%u\n",
                                          pc, (int)name->length, (const char *)name->bytes, sp->flags);
                    }
                }
#endif
            }
            CHECK(c->iterations > 100 && c->body_finishes > 400);
        }
        rb_close(b);
#ifdef RB_TEST_JIT_MAP
        CHECK(mapped - unmapped == live && !writing);
#endif
    }
    rb_close(a);
}

static void cold_sends(void) {
    /* Check against a known answer too. The interpreter and JIT share
     * quickening, including on a positional send to a keyword constructor. */
    const char *src =
        "class Empty; def initialize(**rest); @n = rest.length; rest[:seen] = 1; end; "
        "def count; @n; end; end; "
        "class Keys; def initialize(x: 7, **rest); @n = x + rest.length; end; def count; @n; end; end; "
        "class Required; def initialize(x:); @n = x; end; def count; @n; end; end; "
        "i = 0; s = 0; while i < 120; "
        "s = s + Empty.new.count + Empty.new(**{}).count + Empty.new(a: 1).count; "
        "s = s + Keys.new.count + Keys.new(x: 3, y: 1).count + Required.new(x: 5).count; "
        "if i == 59; class Empty; def initialize(**rest); @n = 1 + rest.length; end; end; end; "
        "i = i + 1; end; "
        "begin; Required.new; rescue ArgumentError; s = s + 11; end; "
        "begin; Required.new(x: 1, bad: 2); rescue ArgumentError; s = s + 13; end; s";
    rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
    int64_t expected = 120 * (1 + 7 + 4 + 5) + 60 * 3 + 11 + 13;
    CHECK(eval(a, src) == expected);
    check_execution(a, b, src, expected);
    rb_close(b);
    rb_close(a);

    /* Flush just the weak call cache on one side. The Hash#each SEND
     * must consume the same steps and serials on both dispatch paths. */
    a = open_vm(0);
    b = open_vm(0);
    src = "def pairs; n = 0; {a: 1, b: 2, c: 3}.each { |k,v| n = n + v }; n; end; pairs";
    CHECK(eval(a, src) == 6);
    check_execution(a, b, src, 6);
    memset(b->call_cache, 0, sizeof(b->call_cache));
    memset(b->fixnum_op, 0, sizeof(b->fixnum_op));
    CHECK(eval(a, "pairs") == 6);
    check_execution(a, b, "pairs", 6);
    rb_close(b);
    rb_close(a);
}

/* Phase 4.8.8: polymorphic ORM JIT (Class#new, OP_SUPER, simple keywords,
 * prefix-shape inline ivars, singleton constants, and RB_F_CONSTRUCT unwind). */
static void orm_ops(void) {
    if (RB_CALL_CACHE_SIZE < LOOP_SENDS) return;

    /* 1. Eight-class model_hydrate-style polymorphic Class#new, super, keywords,
     * alias_method, prefix-shape inline ivars, and rare singleton bonus. */
    {
        const char *src =
            "module V; def valid?(strict: false); @vc = @vc + 1; "
            "if strict; @score > 0; else; @score >= 0; end; end; end; "
            "class BM; include V; "
            "def initialize(r); @id = r['id']; @score = r['score']; @tag = r['tag']; @vc = 0; end; "
            "def summary(weight: 1); @id + @score * weight + @tag.bytesize; end; "
            "alias_method(:metric, :summary); end; "
            "class M1 < BM; def initialize(r); super(r); @a1 = r['a']; @b1 = r['b']; end; def summary(weight: 1); super(weight: weight) + @a1 + @b1; end; end; "
            "class M2 < BM; def initialize(r); super(r); @a2 = r['a']; @b2 = r['b']; end; def summary(weight: 1); super(weight: weight) + @a2 + @b2; end; end; "
            "class M3 < BM; def initialize(r); super(r); @a3 = r['a']; @b3 = r['b']; end; def summary(weight: 1); super(weight: weight) + @a3 + @b3; end; end; "
            "class M4 < BM; def initialize(r); super(r); @a4 = r['a']; @b4 = r['b']; end; def summary(weight: 1); super(weight: weight) + @a4 + @b4; end; end; "
            "class M5 < BM; def initialize(r); super(r); @a5 = r['a']; @b5 = r['b']; @c5 = r['c']; end; def summary(weight: 1); super(weight: weight) + @a5 + @b5 + @c5; end; end; "
            "class M6 < BM; def initialize(r); super(r); @a6 = r['a']; @b6 = r['b']; @c6 = r['c']; end; def summary(weight: 1); super(weight: weight) + @a6 + @b6 + @c6; end; end; "
            "class M7 < BM; def initialize(r); super(r); @a7 = r['a']; @b7 = r['b']; @c7 = r['c']; end; def summary(weight: 1); super(weight: weight) + @a7 + @b7 + @c7; end; end; "
            "class M8 < BM; def initialize(r); super(r); @a8 = r['a']; @b8 = r['b']; @c8 = r['c']; end; def summary(weight: 1); super(weight: weight) + @a8 + @b8 + @c8; end; end; "
            "MS = [M1, M2, M3, M4, M5, M6, M7, M8]; TS = ['red', 'blue', 'amber']; "
            "items = []; i = 0; while i < 320; "
            "row = {'id' => i, 'score' => (i * 13 + 7) % 101, 'tag' => TS[i % 3], 'a' => i % 11}; "
            "row['b'] = (i * 3) % 17; row['c'] = (i * 5) % 19; "
            "obj = MS[i % 8].new(row); if i % 53 == 0; def obj.bonus; 13; end; end; "
            "items.push(obj); i = i + 1; end; "
            "total = 0; items.each { |o| if o.valid?(strict: true); "
            "v = o.metric(weight: 2); if o.respond_to?(:bonus); v = v + o.bonus; end; "
            "total = total + v; end }; total";
        check_orm_regions(src);
    }

    /* 2. 4-tier prepend + 2 includes + multi-keyword super + nested Meta +
     * late dynamic ivars in mixed orders + rare singleton super override. */
    {
        const char *src =
            "module Aud; def initialize(r, tenant: 0); @rev = tenant + 1; super(r, tenant: tenant); end; "
            "def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias) + @rev; end; end; "
            "module Val; def valid?(strict: false, floor: 0); @vc = @vc + 1; "
            "if strict; @score > floor; else; @score >= floor; end; end; end; "
            "module Sco; def base_score(weight: 1, bias: 0); @id + @score * weight + @meta.w + bias; end; end; "
            "class Meta; def initialize(t, w); @t = t; @w = w; end; def w; @w + @t; end; end; "
            "class Base; prepend Aud; include Val; include Sco; "
            "def initialize(r, tenant: 0); @id = r['id']; @score = r['score']; @vc = 0; @meta = Meta.new(tenant, r['w']); end; "
            "def score_total(weight: 1, bias: 0); base_score(weight: weight, bias: bias); end; "
            "alias_method(:metric, :score_total); "
            "def attach(n, f, ord); if ord == 0; @n = n; @f = f; else; @f = f; @n = n; end; end; "
            "def late; a = @n; b = @f; (if a == nil; 0; else; a.bytesize; end) + (if b == nil; 0; else; b; end); end; end; "
            "class MidA < Base; def initialize(r, tenant: 0); super(r, tenant: tenant); @ma = r['x']; end; "
            "def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias) + @ma * 2; end; end; "
            "class MidB < Base; def initialize(r, tenant: 0); super(r, tenant: tenant); @mb = r['x']; end; "
            "def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias) + @mb * 3; end; end; "
            "class L1 < MidA; def initialize(r, tenant: 0); super(r, tenant: tenant); @l1 = r['a']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias) + @l1; end; end; "
            "class L2 < MidA; def initialize(r, tenant: 0); super(r, tenant: tenant); @l2 = r['a']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias) + @l2; end; end; "
            "class L3 < MidB; def initialize(r, tenant: 0); super(r, tenant: tenant); @l3 = r['a']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias) + @l3; end; end; "
            "class L4 < MidB; def initialize(r, tenant: 0); super(r, tenant: tenant); @l4 = r['a']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias) + @l4; end; end; "
            "LS = [L1, L2, L3, L4]; items = []; i = 0; while i < 240; "
            "row = {'id' => i, 'score' => (i * 7 + 3) % 50, 'w' => (i % 5) + 1, 'x' => i % 9}; row['a'] = i % 11; "
            "obj = LS[i % 4].new(row, tenant: i % 3); "
            "if i % 4 == 0; obj.attach('ok', i % 7, i % 2); end; "
            "if i % 71 == 0; def obj.score_total(weight: 1, bias: 0); super(weight: weight, bias: bias) + 7; end; end; "
            "items.push(obj); i = i + 1; end; "
            "idx = 0; s = 0; items.each { |o| idx = idx + 1; "
            "if o.valid?(strict: idx % 3 != 0, floor: 3); "
            "s = s + o.score_total(weight: 2, bias: idx % 4) + o.metric(weight: 1, bias: 0) + o.late; end }; s";
        check_orm_regions(src);
    }

    /* 3. Adversarial ORM semantics: return inside initialize (including GC poll
     * unwind!), overridden Sub.new, super forwarding implicit block, alias+super
     * selector, missing/unknown keywords, 0-kw calls, false/nil explicit kw,
     * empty default initialize, **keyrest fallback, and mid-run redefinition. */
    {
        const char *src =
            "class Bare; end; "
            "class EarlyInit; def initialize(x, flag: false); @x = x; "
            "if flag; a = [x, x + 1]; @x = @x + a[0]; return 999; end; "
            "@x = @x + 2; end; def val; @x; end; end; "
            "class CustomNew; def self.new(x); super(x * 10); end; "
            "def initialize(v); @v = v; end; def val; @v; end; end; "
            "class BlkBase; def calc(x, k: 3); v = x + k; if defined?(yield); yield(v); else; v; end; end; "
            "def req(x, must:); x + must; end; "
            "def rest(x, **kw); x + kw.length; end; end; "
            "class BlkSub < BlkBase; def calc(x, k: 3); super(x, k: k) + 1; end; "
            "alias_method(:alt_calc, :calc); end; "
            "sub = BlkSub.new; cs = [EarlyInit, CustomNew]; total = 0; i = 0; "
            "while i < 180; "
            "o = cs[i % 2].new(i); total = total + o.val; "
            "e = EarlyInit.new(i, flag: i % 3 == 0); total = total + e.val; "
            "b = Bare.new; total = total + (b == nil && 0 || 1); "
            "total = total + sub.alt_calc(i) + sub.alt_calc(i, k: 5); "
            "if i % 9 == 0; total = total + sub.calc(i, k: 2) { |v| v * 2 }; end; "
            "total = total + sub.req(i, must: 4) + sub.rest(i, a: 1, b: 2); "
            "if i == 100; total = total + (begin; sub.req(i); rescue ArgumentError; 17; end); "
            "total = total + (begin; sub.calc(i, bogus: 1); rescue ArgumentError; 23; end); end; "
            "i = i + 1; end; total";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        rb_close(b);
        rb_close(a);
    }

    /* 4. Mid-run superclass method redefinition invalidates sf_edges super cache. */
    {
        const char *setup =
            "class P; def f(x, k: 1); x + k; end; end; "
            "class C < P; def f(x, k: 1); super(x, k: k) * 2; end; end; "
            "def drive(o, n); i = 0; s = 0; while i < n; s = s + o.f(i, k: 3); i = i + 1; end; s; end; 1";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        CHECK(eval(a, setup) == 1);
        check_execution(a, b, setup, 1);
        const char *run = "drive(C.new, 120)";
        int64_t r1 = eval(a, run);
        check_execution(a, b, run, r1);
        const char *redef = "class P; def f(x, k: 1); x + k + 10; end; end; 1";
        CHECK(eval(a, redef) == 1);
        check_execution(a, b, redef, 1);
        int64_t r2 = eval(a, run);
        check_execution(a, b, run, r2);
        CHECK(r2 != r1);
        rb_close(b);
        rb_close(a);
    }

    /* 5. Tight heap_limit OOM during polymorphic keyword Class#new + nested super initialize. */
    {
        rb_state *lim = open_vm(RB_JIT_DIRECT);
        CHECK(eval(lim,
            "class B; def initialize(x, k: 1); @x = x + k; end; end; "
            "class S1 < B; def initialize(x, k: 1); super(x, k: k); @a = [x, k]; end; end; "
            "class S2 < B; def initialize(x, k: 1); super(x, k: k); @b = [x, k]; end; end; "
            "KS = [S1, S2]; def build_many(n); out = []; i = 0; "
            "while i < n; out.push(KS[i % 2].new(i, k: 2)); i = i + 1; end; out.length; end; "
            "build_many(100)") == 100);
        rb_collect(lim);
        lim->heap_limit = lim->gc.allocated_bytes + 4096;
        rb_handle_scope sc; rb_handle res;
        OK(rb_scope_open(lim, &sc));
        CHECK(rb_eval(&sc, "build_many(2000)", 16, NULL, &res) == RB_OOM);
        OK(rb_scope_close(&sc));
        rb_close(lim);
    }
}

static rb_status jit_test_getbyte(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                  const rb_handle *args, rb_handle *out, void *ctx) {
    const char *bytes; size_t len; int64_t idx;
    (void)ctx;
    if (argc != 1) {
        rb_handle err;
        rb_status st = rb_get_constant(sc, NULL, "ArgumentError", &err);
        return st == RB_OK ? rb_raise(sc, err, "wrong number of arguments") : st;
    }
    if (rb_string_view(sc, self, &bytes, &len) != RB_OK) return RB_EXCEPTION;
    if (rb_get_integer(sc, args[0], &idx) != RB_OK) return RB_EXCEPTION;
    if (idx < 0) idx += (int64_t)len;
    if (idx < 0 || (uint64_t)idx >= len) return rb_make_nil(sc, out);
    return rb_make_integer(sc, (unsigned char)bytes[idx], out);
}

static rb_status jit_test_gem_init(rb_handle_scope *sc) {
    rb_handle str;
    rb_status st = rb_get_constant(sc, NULL, "String", &str);
    if (st != RB_OK) return st;
    return rb_define_leaf_method(sc, str, "jit_getbyte", jit_test_getbyte, NULL,
                                 1, 1, RB_LEAF_READ_ONLY, RB_LEAF_RET_ANY_VAL);
}

static void large_ivar_reads(void) {
    /* One method runs on receivers with different field orders, fewer pairs
     * than the cached index, inline fields, and no fields at all. */
    const char *warm =
        "class WideRecord; def prepare(k); "
        "if k==1; @target=11; end; "
        "if k<3; @a=1; @b=2; @c=3; @d=4; @e=5; @f=6; @g=7; @h=8; end; "
        "if k<2; @i=9; @j=10; @k=11; @l=12; @m=13; @n=14; @o=15; @p=16; end; "
        "@target=40+k unless k==1; self; end; "
        "def total(n); i=0; t=0; while i<n; t+=(@target || 7); i+=1; end; t; end; end; "
        "WIDE=WideRecord.new.prepare(0); WIDE.total(500)";
    const char *others =
        "WideRecord.new.prepare(1).total(10)+WideRecord.new.prepare(2).total(10)+"
        "WideRecord.new.prepare(3).total(10)+WideRecord.new.total(10)+WIDE.total(10)";
    rb_state *a=open_vm(0), *b=open_vm(RB_JIT_DIRECT);
    CHECK(eval(a,warm)==20000);
    check_execution(a,b,warm,20000);
    const rb_jit_cache *cache=(const rb_jit_cache *)b->jit;
    if (RB_CALL_CACHE_SIZE>=LOOP_SENDS)
        CHECK(cache && cache->iterations>300 && !cache->safepoint_calls);
    CHECK(eval(a,others)==1430);
    check_execution(a,b,others,1430);
    if (RB_CALL_CACHE_SIZE>=LOOP_SENDS) CHECK(cache->safepoint_calls);
    rb_close(b);
    rb_close(a);
}

static void large_send_hints(void) {
    /* Put the hot send beyond both the inline hints and the first spill byte.
     * Skipped sites are distinct even when they share a selector. */
    rb_state *s=open_vm(RB_JIT_DIRECT);
    const char *warm=
        "def format_int(x); (x.to_s+'!').bytesize; end; "
        "def later(n); if n<0; "
        "n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; "
        "n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; n.to_s; "
        "end; format_int(n); end; "
        "def repeat(n); i=0; t=0; while i<n; t=later(i); i+=1; end; t; end; repeat(600)";
    check_result(s,warm,4);
    const rb_code *caller=NULL;
    unsigned ordinal=0;
    for (unsigned i=0;i<RB_JIT_CAPACITY;++i) {
        const rb_jit_site *site=&s->jit->sites[i];
        if (!site->code || (site->pc&3u)!=RB_JIT_CALL) continue;
        unsigned k=site->code->words[site->pc>>2]>>24;
        if (k>=RB_JIT_SEND_HINTS+8 && !rb_jit_call_ready(site->code,k)) {
            caller=site->code;
            ordinal=k;
            break;
        }
    }
    CHECK(caller && rb_jit_call_ready(caller,ordinal-1) && rb_jit_call_ready(caller,ordinal-8));
    CHECK(eval(s,"def format_int(x); x+1; end; 1")==1);
    CHECK(rb_jit_call_ready(caller,ordinal));
    CHECK(eval(s,"repeat(500)")==500);
    rb_close(s);
}

static void range_map_frames(void) {
    static const char src[] =
        "r=(-20...220).map {|i| x=i*2; x+3}; r.length + r[0] + r[239]";
    rb_state *a=open_vm(0), *b=open_vm(RB_JIT_DIRECT);
    /* A finite limit keeps the allocating path as the reference. Isolate
     * serial accounting from collections caused by those extra allocations. */
    a->heap_limit=SIZE_MAX-1;
    a->gc.threshold=b->gc.threshold=SIZE_MAX;
    CHECK(eval(a,src)==644);
    check_execution(a,b,src,644);
    CHECK(a->next_identity==b->next_identity);
    rb_close(b);
    rb_close(a);
}

static void symbol_sends(void) {
    static const struct { const char *src; int64_t result; } cases[] = {
        {"class D; def plus(x); x+1; end; def minus(x); x-1; end; end; "
         "o=D.new; n=0; t=0; rows=[[:plus,42],[:minus,42]]; "
         "while n<500; t+=o.send(*rows[n&1]); n+=1; end; t", 21000},
        /* A plain post-test loop can stay native across a seeded return.
         * Check returns of both the receiver and an immediate. */
        {"class D; def me; self; end; def value; 3; end; end; o=D.new; "
         "n=0; t=0; begin; t+=o.send(:me).value; n+=1; end until n==500; t", 1500},
        {"class D; def value; 7; end; end; o=D.new; n=0; t=0; "
         "begin; t+=o.value; n+=1; eval('class D; def value; 2; end; end') if n==300; "
         "end while n<500; t", 2500},
        /* The reader creates the edge cache. A seeded return of self must
         * use the current receiver, even after a change of receiver. */
        {"class D; def initialize(x); @x=x; end; def x; @x; end; "
         "def me; self; end; def offset; 3; end; end; a=[D.new(1),D.new(3)]; n=0; t=0; "
         "begin; o=a[n&1]; t+=o.send(:me).x+o.offset; n+=1; end while n<500; t", 2500},
        /* Identical class and selector, but the ivar slot differs. */
        {"class D; def initialize(first); if first; @x=0; end; "
         "@a=1; @b=2; @c=3; @d=4; @e=5; @f=6; @g=7; @h=8; "
         "@i=9; @j=10; @k=11; @l=12; @m=13; @n=14; @o=15; @p=16; "
         "if first; @x=1; else; @x=2; end; end; def tick; @x+=1; @x; end; end; "
         "a=[D.new(true),D.new(false)]; row=[:tick]; n=0; t=0; "
         "begin; t+=a[n&1].send(*row); n+=1; end while n<500; t", 63500},
        /* Each callee changes the selector for the next iteration. */
        {"class D; def ping(a); a[0]=:pong; 41; end; def pong(a); a[0]=:ping; 43; end; end; "
         "row=[:ping]; row<<row; o=D.new; n=0; t=0; "
         "while n<500; t+=o.public_send(*row); n+=1; end; t", 21000},
        /* An early exit must reconstruct both send frames in order. */
        {"class D; def inner(x); if x==450; raise('boom'); end; x+1; end; "
         "def outer(k,x); send(k,x); end; end; o=D.new; n=0; t=0; rows=[:outer,:outer]; "
         "begin; while n<500; t+=o.public_send(rows[n&1],:inner,n); n+=1; end; "
         "rescue RuntimeError => e; t+=e.backtrace.length; end; t", 101478},
        {"class D; def ping(n); Fiber.yield(n) if n==390; n+2; end; end; "
         "o=D.new; rows=[:ping,:ping]; f=Fiber.new { n=0; t=0; "
         "while n<500; t+=o.send(rows[n&1],n); n+=1; end; t }; f.resume+f.resume", 126140},
        {"class D; def one(x); x+1; end; end; o=D.new; n=0; t=0; rows=[:one,:one]; "
         "while n<500; t+=o.send(rows[n&1],1); n+=1; "
         "eval('class D; def one(x); x+3; end; end') if n==300; end; t", 1400},
        {"class D; def one(x); x+1; end; end; o=D.new; n=0; t=0; rows=[:one,:one]; "
         "while n<500; t+=o.send(rows[n&1],1); n+=1; "
         "eval('class D; def send(k,x); x+3; end; end') if n==300; end; t", 1400},
        {"class D; def one(x); x+1; end; end; o=D.new; n=0; t=0; rows=[:one,:one]; "
         "begin; while n<500; t+=o.public_send(rows[n&1],1); n+=1; "
         "eval('class D; private(:one); end') if n==300; end; rescue NoMethodError; t+=9; end; t", 609},
        {"class D; def plus(x); x+1; end; end; class P; def to_a; [:plus,49]; end; end; "
         "o=D.new; n=0; t=0; rows=[[:plus,1],[:plus,1]]; while n<500; "
         "t+=o.send(*rows[n&1]); n+=1; rows[0]=P.new if n==300; end; t", 5800}
    };
    for (size_t i=0; i<sizeof(cases)/sizeof(cases[0]); ++i) {
        rb_state *a=open_vm(0), *b=open_vm(RB_JIT_DIRECT);
        OK(rb_set_jit_limit(b, 16 * RB_JIT_PAGE));
        CHECK(eval(a,cases[i].src)==cases[i].result);
        check_execution(a,b,cases[i].src,cases[i].result);
        CHECK(a->next_identity==b->next_identity);
        if (!i && RB_CALL_CACHE_SIZE>=256) {
            const rb_jit_cache *cache=(const rb_jit_cache *)b->jit;
            CHECK(cache && cache->iterations>300 && cache->body_hits>300);
        } else if (i==1 && RB_CALL_CACHE_SIZE>=256 && RB_JIT_LEAF_OPS) {
            const rb_jit_cache *cache=(const rb_jit_cache *)b->jit;
            CHECK(cache && cache->iterations>300 && cache->inlined>600);
        }
        rb_close(b);
        rb_close(a);
    }
}

static void native_leaf_ops(void) {
    /* 1. Built-in Math.sqrt fast leaf compiles into SF_OP_LEAF natively,
     * preserving exact vm_steps and DomainError fallback. */
    {
        const char *src =
            "i = 1; total = 0; "
            "while i <= 250; total = total + Math.sqrt(i * i).to_i; i = i + 1; end; "
            "err = begin; Math.sqrt(-1); 0; rescue Math::DomainError; 1; end; "
            "total + err";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        CHECK(c && c->iterations > 150 && !c->retired);
        rb_close(b);
        rb_close(a);
    }

    /* 2. Custom C gem fast leaf registered via rb_define_leaf_method on String
     * executes natively inside SF_OP_LEAF with exact parity and TypeError fallback. */
    {
        const char *src =
            "s = 'ABCDEFGH'; i = 0; total = 0; "
            "while i < 300; total = total + s.jit_getbyte(i % 8); i = i + 1; end; "
            "err = begin; s.jit_getbyte('x'); 0; rescue TypeError; 1; end; "
            "total + err";
        rb_state *a = open_vm(0), *b = open_vm(RB_JIT_DIRECT);
        OK(rb_install_builtin(a, jit_test_gem_init));
        OK(rb_install_builtin(b, jit_test_gem_init));
        int64_t expected = eval(a, src);
        check_execution(a, b, src, expected);
        const rb_jit_cache *c = (const rb_jit_cache *)b->jit;
        CHECK(c && c->iterations > 200 && !c->retired);
        rb_close(b);
        rb_close(a);
    }
}

#endif /* RB_JIT_X64 */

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
        cold_sends();
        constant_collisions();
        orm_ops();
        guarded_calls();
        guarded_iterators();
        call_lifetime();
        guarded_objects();
        adaptive_safepoints();
        allocating_readers();
        guarded_decisions();
        safepoint_regions();
        nested_calls_and_tail();
        fast_keywords_super_enum();
        large_ivar_reads();
        large_send_hints();
        range_map_frames();
        symbol_sends();
        leaf_and_return_ops();
        native_leaf_ops();
        memory_plateau();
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
