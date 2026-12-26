/* Private to the runtime and its diagnostics. PCs use logical bytecode units.
 * A loop at PC zero is distinct from entry to the enclosing method. */
#define RB_JIT_ENTRY UINT32_MAX
enum { RB_JIT_CAPACITY = 256, RB_JIT_PROBES = 8, RB_JIT_HOT = 64 };
enum { RB_JIT_OFF, RB_JIT_DIRECT, RB_JIT_COPY };
enum { RB_JIT_PAGE = 4096, RB_JIT_LIMIT = RB_JIT_CAPACITY * RB_JIT_PAGE };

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

typedef struct rb_jit_loop {
    void *page; /* Immutable RX while published. No frame holds this pointer. */
    uint32_t retry;
    uint16_t size, handler;
} rb_jit_loop;

typedef struct rb_jit_cache {
    rb_jit_profile profile; /* Prefix shared with the counters-only allocation. */
    rb_jit_loop loops[RB_JIT_CAPACITY];
    uint64_t attempts, compiled, denied, retired, compile_ns;
    uint64_t entries, iterations, steps, guards, overflows, yields;
    uint32_t committed, peak, used;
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
uint64_t rb_jit_run(rb_state *s, const rb_frame *r, uint32_t header, int backedge);
void rb_jit_compile(rb_state *s, const rb_frame *r, rb_jit_site *site, rb_jit_loop *loop);
void rb_jit_unmap(rb_state *s, rb_jit_loop *loop);
size_t rb_jit_scratch_bytes(void);
size_t rb_jit_template_bytes(void);
enum { RB_JIT_DONE, RB_JIT_GUARD, RB_JIT_OVERFLOW, RB_JIT_POLL };
#endif

#define RB_JIT_LOOP(s,code,pc) do { \
    if ((s)->jit_enabled) rb_jit_record((s), (code), (pc)); \
} while (0)
#define RB_JIT_METHOD(s,code) RB_JIT_LOOP((s), (code), RB_JIT_ENTRY)
