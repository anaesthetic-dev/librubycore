/* Private to the runtime and its diagnostics. PCs use logical bytecode units.
 * A loop at PC zero is distinct from entry to the enclosing method. */
#define RB_JIT_ENTRY UINT32_MAX
/* Logical PCs are multiples of four. The low bit denotes a call region.
 * Iterator keys end in 11 and distinguish a literal block from a Proc
 * yielded to by a library method. A send site always ends in 01. */
#define RB_JIT_CALL 1u
#define RB_JIT_ITER 3u
#define RB_JIT_YIELDED 7u
enum { RB_JIT_BATCH = 32 };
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

enum { RB_JIT_INLINE = 2, RB_JIT_TARGETS = 8 };
typedef struct {
    uint8_t key, ordinal, shape, relative;
    uint16_t super_key, cache_slot; /* One-based. Zero uses the primary IC. */
} rb_jit_dispatch;
typedef struct {
    uint64_t shapes; /* A bit per weak shape descriptor used by this page. */
    rb_jit_dispatch sends[RB_JIT_TARGETS];
    uint8_t count, groups, shape, write, array, capture, slot;
} rb_jit_objects;

/* Each conditional occupies a comparison followed by a branch. Use the
 * corresponding two bits for fallthrough and taken, respectively. */
typedef struct rb_jit_paths {
    uint8_t seen[RB_JIT_INSNS / 8];
    rb_jit_objects objects;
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
    uint64_t call_compiled, call_hits, call_frames, call_steps, call_exits;
    uint64_t inlined;
    uint64_t scheduled, wrapped;
    uint64_t iter_batches, iter_steps, iter_exits;
    uint64_t shapes; /* Conservative union. Clear a bit on descriptor release. */
    uint16_t blocks[16]; /* One-based site hints, validated against the weak key. */
    uint32_t committed, peak, used, clock;
    rb_jit_site *recorded;
    rb_jit_paths paths;
    uint8_t trace_fuel, block_hints;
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
uint32_t rb_jit_call(rb_state *s, const rb_frame *r, uint32_t pc, uint32_t word);
uint32_t rb_jit_yield(rb_state *s, const rb_frame *r, uint32_t arg, uint32_t dst);
uint32_t rb_jit_iter(rb_state *s, rb_frame *r, rb_cont *cont);
void rb_jit_forget_shape(rb_state *s, const rb_shape *shape);
size_t rb_jit_scratch_bytes(void);
size_t rb_jit_template_bytes(void);
enum { RB_JIT_DONE, RB_JIT_GUARD, RB_JIT_OVERFLOW, RB_JIT_POLL, RB_JIT_SIDE, RB_JIT_MISMATCH };
#endif

#define RB_JIT_LOOP(s,code,pc) do { \
    if ((s)->jit_enabled) rb_jit_record((s), (code), (pc)); \
} while (0)
#define RB_JIT_METHOD(s,code) RB_JIT_LOOP((s), (code), RB_JIT_ENTRY)

/* Internal compiler IR and target-backend boundary shared solely by rb_jit.c
 * and the architecture backend (rb_jit_x64.c, or future arm64/riscv64). */
#if defined(RB_JIT_INTERNAL) && RB_ENABLE_JIT && RB_JIT_X64

/* Independent switches for measuring these passes on the same VM build. */
#ifndef RB_JIT_MERGE_GUARDS
#define RB_JIT_MERGE_GUARDS 1
#endif
#ifndef RB_JIT_REUSE_REGS
#define RB_JIT_REUSE_REGS 1
#endif

enum {
    RB_JIT_MAX_TRIPS = 64,
    RB_JIT_MAX_SLOTS = 256,
    RB_JIT_READER_INSNS = 12,
    RB_JIT_MAX_TERMS = 6,
    RB_JIT_TERM_ARG = 1,
    RB_JIT_TERM_FIELD,
    RB_JIT_TERM_CONST,
    RB_JIT_TERM_RESULT
};
enum { RB_JIT_PATH_FALL = 1, RB_JIT_PATH_TAKEN = 2, RB_JIT_PATH_BOTH = 3 };
/* Architecture-independent condition codes. Even/odd pairs invert under ^ 1. */
enum {
    RB_JCC_NONE = 0,
    RB_JCC_EQ = 2, RB_JCC_NE = 3,
    RB_JCC_LT = 4, RB_JCC_GE = 5,
    RB_JCC_LE = 6, RB_JCC_GT = 7
};
enum {
    CALL_BODIES = 8, CALL_EDGES = 12, CALL_LOCALS = 8, CALL_REGS = 32,
    CALL_DEPTH = 32, CALL_BUDGET = 128, CALL_HEAT = 128,
    MAX_YIELDS = 64, STAGE_REGS = 256
};
enum { ITER_INDEX = 1, ITER_ITEMS, ITER_MAP };

typedef struct { uint8_t parent, ordinal, child; } call_edge;
typedef struct { uint8_t depth, slot, write, yielded; } call_local;
typedef struct {
    uint16_t slots;
    uint8_t shape, argc, bodies, edges, locals, depth;
    uint8_t block, lambda, callback, wrapper; /* One-based node or capture, zero for absent. */
    uint8_t iterator, yielded, frames_per_item;
    uint8_t keys[CALL_BODIES];
    call_edge edge[CALL_EDGES];
    call_local local[CALL_LOCALS];
} call_plan;
typedef struct {
    rb_value local[CALL_LOCALS];
    union { const rb_table *ivars; const rb_value *items; rb_value first; };
    union { rb_value callback; rb_value *output; };
    uint32_t counts[CALL_BODIES], steps;
} call_work;

/* Refreshed on entry. No object or class address is embedded in code. */
typedef struct {
    const rb_class *klass[RB_JIT_TARGETS], *array;
    const rb_shape *shape[RB_JIT_INLINE];
    rb_table *ivars;
    rb_value capture;
    uint8_t counts[RB_JIT_TARGETS];
} loop_inputs;

typedef struct { uint64_t words[RB_JIT_MAX_SLOTS / 64]; } rb_jit_slots;
typedef struct {
    uint8_t op, dst, left, right, target, condition, predicate, paths;
    rb_value literal;
} rb_jit_op;
typedef struct { uint8_t kind, slot, op; int32_t value; } rb_jit_term;
typedef struct {
    rb_jit_term terms[RB_JIT_MAX_TERMS];
    uint8_t n, steps, group, variants;
} rb_jit_inline_method;
typedef struct {
    rb_jit_op ops[RB_JIT_INSNS];
    rb_jit_slots inputs, written, fixed, booleans, specialized, proven;
    rb_jit_slots bounded_mul; /* Indexed by instruction, not by slot. */
    rb_jit_slots omit_store;  /* Dead scratch result, only for atomic call regions. */
    uint8_t reached[RB_JIT_INSNS + 1], label[RB_JIT_INSNS + 1];
    uint8_t pinned[RB_JIT_MAX_SLOTS]; /* Backend-chosen loop-carried regs, zero for memory. */
    int32_t value[RB_JIT_MAX_SLOTS];  /* Tagged, equality-guarded live-in constants. */
    unsigned length, skipped, divisor; /* One-based slot for the shared reciprocal. */
    rb_jit_objects objects;
    rb_jit_inline_method methods[RB_JIT_TARGETS];
    rb_jit_slots opaque, numeric;
} rb_jit_region;

typedef struct {
    const rb_code *code;
    uint32_t initial, written;
    unsigned start, end;
} rb_jit_call_node;
typedef struct {
    uint8_t width, steps, child, receiver;
    uint32_t used, changed;
} rb_jit_call_insn;
typedef struct {
    rb_value regs[STAGE_REGS], values[MAX_YIELDS];
    unsigned pc[CALL_DEPTH], count, calls, steps, depth;
    unsigned counts[CALL_BODIES], expanded, branches, height, slots, block_steps;
    unsigned scale, fix_captures, small_input;
} rb_jit_yield_schedule;
typedef struct {
    rb_jit_region body;
    call_plan plan;
    rb_jit_call_node nodes[CALL_BODIES];
    rb_jit_call_insn info[RB_JIT_INSNS];
    unsigned count, send_pc;
    int scheduled;
    const rb_frame *caller;
    const rb_proc *yielded;
    const rb_class *klass;
    rb_value receiver;
    const rb_value *args;
    rb_jit_yield_schedule schedule;
} rb_jit_call_ir;

typedef struct {
    unsigned size, guard_tests, combined, forwarded;
} rb_jit_emit_stats;

_Static_assert(RB_JIT_CAPACITY <= 256 && RB_SHAPE_LIMIT <= 64, "call guard indices");
_Static_assert(sizeof(loop_inputs) < 128, "disp8 input offsets");
_Static_assert(sizeof(call_work) < 128, "disp8 work offsets");
_Static_assert(CALL_BUDGET * 2 <= 512, "identity reserve");
_Static_assert(RB_JIT_MAX_TRIPS * (RB_JIT_INSNS + 2 * RB_JIT_INLINE * RB_JIT_READER_INSNS) < UINT16_MAX,
               "native step counter");
_Static_assert(RB_JIT_MAX_TRIPS <= UINT8_MAX && 2 * RB_JIT_INLINE * RB_JIT_MAX_TRIPS <= 512,
               "dispatch counter and identity reserve");
_Static_assert(RB_JIT_PAGE < UINT16_MAX, "relative fixup width");

static inline int jit_slot_has(const rb_jit_slots *set, unsigned i) {
    return (int)((set->words[i >> 6] >> (i & 63)) & 1u);
}
static inline void jit_slot_mark(rb_jit_slots *set, unsigned i) {
    set->words[i >> 6] |= UINT64_C(1) << (i & 63);
}
static inline void jit_slot_clear(rb_jit_slots *set, unsigned i) {
    set->words[i >> 6] &= ~(UINT64_C(1) << (i & 63));
}
static inline uint32_t jit_slot_bit(unsigned slot) { return UINT32_C(1) << slot; }

static inline const rb_jit_objects *loop_info(const rb_jit_loop *loop) {
    const uint8_t *data = loop->page;
    return &((const rb_jit_paths *)(data + RB_JIT_PATH_OFFSET))->objects;
}
static inline const call_plan *call_info(const rb_jit_loop *loop) {
    return (const call_plan *)((const uint8_t *)loop->page + RB_JIT_PAGE - sizeof(call_plan));
}
static inline const rb_code *call_code(const rb_state *s, const call_plan *plan, unsigned i) {
    return s->jit->sites[plan->keys[i]].code;
}
static inline unsigned block_hash(const rb_code *code) {
    return (unsigned)((uintptr_t)code >> 4) & 15u;
}

/* Architecture backend entry points (implemented by rb_jit_x64.c). */
void *rb_jit_arch_publish(const void *code, size_t size, const void *tail, size_t tail_bytes);
void rb_jit_arch_unmap(void *page);
int rb_jit_arch_emit_loop(rb_jit_region *body, unsigned mode, uint8_t *out_code,
                          rb_jit_emit_stats *stats);
int rb_jit_arch_emit_call(rb_jit_call_ir *ir, uint8_t *out_code, rb_jit_emit_stats *stats);
size_t rb_jit_arch_buffer_bytes(void);

#endif /* RB_JIT_INTERNAL && RB_ENABLE_JIT && RB_JIT_X64 */
