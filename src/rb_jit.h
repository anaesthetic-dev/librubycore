/* Private to the runtime and its diagnostics. PCs use logical bytecode units.
 * A loop at PC zero is distinct from entry to the enclosing method. */
#define RB_JIT_ENTRY UINT32_MAX
enum { RB_JIT_CAPACITY = 256, RB_JIT_PROBES = 8, RB_JIT_HOT = 64 };
enum { RB_JIT_OFF, RB_JIT_DIRECT, RB_JIT_COPY };
enum { RB_JIT_PAGE = 4096, RB_JIT_LIMIT = RB_JIT_CAPACITY * RB_JIT_PAGE };
enum { RB_JIT_INSNS = 96, RB_JIT_RECORD = 16, RB_JIT_VERSIONS = 2 };

#ifndef RB_JIT_TEMPLATES
#define RB_JIT_TEMPLATES 0
#endif
#if defined(__linux__) && defined(__x86_64__) && RB_THREADED_DISPATCH && \
    RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE && !RB_CODE_FORCE_WIDE && \
    !defined(RB_MEASURE_LOOKUP) && !defined(RB_PROFILE_VM)
#define RB_JIT_X64 1
#else
#define RB_JIT_X64 0
#endif

typedef struct rb_jit_site {
    const rb_code *code; /* Weak. Cleared before its allocation is recycled. */
    uint32_t pc, hits;
} rb_jit_site;

typedef struct rb_jit_profile {
    rb_jit_site sites[RB_JIT_CAPACITY];
    uint64_t dropped;
} rb_jit_profile;

/* Each conditional occupies a comparison followed by a branch. Use the
 * corresponding two bits for fallthrough and taken, respectively. */
typedef struct rb_jit_paths {
    uint8_t seen[RB_JIT_INSNS / 8];
} rb_jit_paths;

typedef struct rb_jit_loop {
    void *page; /* Immutable RX while published. No frame holds this pointer. */
    uint32_t retry, last_use;
    uint16_t size, handler;
    uint8_t versions, misses, weight, cost_us;
} rb_jit_loop;

/* A page stores the observed edges after the executable body. They seed
 * the next recording if another loop used the shared scratch in between. */
#define RB_JIT_PATH_OFFSET (RB_JIT_PAGE - sizeof(rb_jit_paths))

typedef struct rb_jit_cache {
    rb_jit_profile profile; /* Prefix shared with the counters-only allocation. */
    rb_jit_loop loops[RB_JIT_CAPACITY];
    uint64_t attempts, compiled, denied, retired, compile_ns;
    uint64_t entries, iterations, steps, guards, overflows, yields;
    uint64_t side_exits, recompiled, evicted, backoffs, ranked, mismatches;
    uint64_t skipped, guard_tests, combined, forwarded;
    uint32_t committed, peak, used, clock;
    rb_jit_site *recorded;
    rb_jit_paths paths;
    uint8_t trace_fuel;
} rb_jit_cache;

static inline size_t rb_jit_bytes(const rb_state *s) {
    if (!s->jit) return 0;
    return s->jit_mode ? sizeof(rb_jit_cache) + ((const rb_jit_cache *)s->jit)->committed
                       : sizeof(rb_jit_profile);
}

void rb_jit_record(rb_state *s, const rb_code *code, uint32_t pc);
void rb_jit_prune(rb_state *s, uint8_t epoch);
void rb_jit_invalidate(rb_state *s);
void rb_jit_release(rb_state *s);
#if RB_JIT_X64
void rb_jit_branch(rb_state *s, const rb_code *code, uint32_t index, int yes);
uint64_t rb_jit_run(rb_state *s, const rb_frame *r, uint32_t header, int backedge);
void rb_jit_compile(rb_state *s, const rb_frame *r, rb_jit_site *site, rb_jit_loop *loop);
void rb_jit_unmap(rb_state *s, rb_jit_loop *loop);
size_t rb_jit_scratch_bytes(void);
size_t rb_jit_template_bytes(void);
enum { RB_JIT_DONE, RB_JIT_GUARD, RB_JIT_OVERFLOW, RB_JIT_POLL, RB_JIT_SIDE, RB_JIT_MISMATCH };
#endif

#define RB_JIT_LOOP(s,code,pc) do { \
    if ((s)->jit_enabled) rb_jit_record((s), (code), (pc)); \
} while (0)
#define RB_JIT_METHOD(s,code) RB_JIT_LOOP((s), (code), RB_JIT_ENTRY)
