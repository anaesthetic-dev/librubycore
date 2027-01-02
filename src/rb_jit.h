/* Private to the runtime and its diagnostics. PCs use logical bytecode units.
 * A loop at PC zero is distinct from entry to the enclosing method. */
#define RB_JIT_ENTRY UINT32_MAX
/* Logical PCs are multiples of four. The low bit denotes a call region.
 * Iterator keys end in 11 and distinguish a literal block from a Proc
 * yielded to by a library method. A send site always ends in 01. */
#define RB_JIT_CALL 1u
#define RB_JIT_ITER 3u
#define RB_JIT_YIELDED 7u
#define RB_JIT_BODY 11u
enum { RB_JIT_BATCH = 32 };
enum { RB_JIT_CAPACITY = 1024, RB_JIT_PROBES = 16, RB_JIT_HOT = 64 };
_Static_assert(RB_JIT_HOT <= UINT8_MAX, "body warmup fits jit_hits");
enum { RB_JIT_OFF, RB_JIT_DIRECT, RB_JIT_COPY };
enum { RB_JIT_PAGE = 4096, RB_JIT_MAX_PAGES = 256, RB_JIT_LIMIT = RB_JIT_MAX_PAGES * RB_JIT_PAGE };
enum { RB_JIT_INSNS = 96, RB_JIT_SF_INSNS = 128, RB_JIT_RECORD = 16, RB_JIT_VERSIONS = 2 };
enum { RB_JIT_SF_MIN_WORK = 10, RB_JIT_WANT_CALLEE = 2045,
       RB_JIT_REJECTED_CALLEE = 2046, RB_JIT_REJECTED_BODY = 2047, RB_JIT_SEND_HINTS = 12 };
_Static_assert(RB_JIT_CAPACITY < (int)RB_JIT_WANT_CALLEE, "one-based slot plus sentinels");
enum { RB_JIT_K_LOOP = 0, RB_JIT_K_CALL = 1, RB_JIT_K_SF_LOOP = 2,
       RB_JIT_K_SF_BODY = 3, RB_JIT_K_SF_CALLEE = 4 };

#ifndef RB_JIT_TEMPLATES
#define RB_JIT_TEMPLATES 0
#endif
#ifndef RB_JIT_LEAF_OPS
#define RB_JIT_LEAF_OPS 1
#endif
#ifndef RB_JIT_ORM_OPS
#define RB_JIT_ORM_OPS 1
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
    uint16_t key, shape, super_key, cache_slot; /* One-based. Zero uses the primary IC. */
    uint8_t ordinal, relative;
} rb_jit_dispatch;
typedef struct {
    rb_jit_dispatch sends[RB_JIT_TARGETS];
    uint16_t shape;
    uint8_t count, groups, write, array, capture, slot, has_shapes;
} rb_jit_objects;

/* Each conditional occupies a comparison followed by a branch. Use the
 * corresponding two bits for fallthrough and taken, respectively. */
typedef struct rb_jit_paths {
    uint8_t seen[RB_JIT_INSNS / 8];
    rb_jit_objects objects;
} rb_jit_paths;

typedef struct rb_jit_arena_page {
    void *base;     /* Anonymous RX page (RB_JIT_PAGE bytes), or NULL. */
    uint16_t used;  /* Next 16-byte aligned offset inside the page. */
    uint16_t live;  /* Count of published regions currently on this page. */
} rb_jit_arena_page;

typedef struct rb_jit_loop {
    void *entry;    /* Entry pointer inside pages[page_index].base, or NULL. */
    void *meta;     /* Heap-owned rb_jit_paths, call_plan or rb_jit_sf_meta. */
    uint32_t retry, last_use;
    uint16_t size, page_index, meta_bytes;
    union {
        uint16_t handler;
        uint16_t retry_send; /* Unpublished body only, one-based relative word. */
    };
    uint8_t versions, misses, weight, cost_us;
#if RB_JIT_NEURAL && RB_JIT_X64
    uint8_t kind:3, nn_state:4;
    uint8_t sf_samples, sf_work;
    uint8_t sf_penalty:2, nn_left:6;
#else
    uint8_t kind, sf_samples, sf_work, sf_penalty;
#endif
} rb_jit_loop;

typedef struct rb_jit_helpers rb_jit_helpers;

enum { RB_JIT_SF_MAX_DEPTH = 32, RB_JIT_SF_MAX_TAIL = 16 };
enum { SF_CALL_PLAIN = 0, SF_CALL_KW = 1, SF_CALL_SUPER = 2, SF_CALL_NEW = 3, SF_CALL_SEND = 4 };
enum { SF_EDGE_PLAIN = 0, SF_EDGE_GETTER = 1, SF_EDGE_NEW_NATIVE = 2, SF_EDGE_NEW_EMPTY = 3, SF_EDGE_SEED = 4 };
enum { SF_KW_CALLER = 1u, SF_KW_TARGET = 2u, SF_KW_TAIL = 4u };

typedef struct {
    rb_code *code;
    rb_method *body;
    rb_ancestor *origin;
    rb_value self, keywords;
    uint32_t base, pc, caller_dst;
    uint16_t argc, call_flags, frame_flags, pad;
    uint64_t invocation;
} rb_jit_sf_unwind;

typedef struct {
    rb_value self, arg0, arg1;
    uint64_t inv;
} rb_jit_sf_tail;
_Static_assert(sizeof(rb_jit_sf_tail) == 32, "power-of-two tail frame entry");

typedef struct rb_jit_sf_ctx {
    /* Fields up to `regs` stay within signed disp8 (< 128 B) for x86-64 access. */
    rb_state *s;
    const rb_frame *r;
    const rb_code *code;
    const rb_value *constants;
    rb_value *outer_regs;
    rb_table *self_ivars;
    rb_value self;
    rb_value keywords;
    rb_value hash_cached_val;
    const rb_jit_helpers *fns;
    const rb_class *cls_array;
    const rb_class *cls_string;
    const rb_class *cls_hash;
    const rb_class *reader_class;
    const rb_shape *reader_shape;
    uint32_t reader_hits, builtin_sends;
    /* C-only runtime state and cold nested-call unwind stack. */
    rb_value *regs;
    rb_method *cur_method;
    rb_ancestor *cur_origin;
    rb_fiber *f;
    struct rb_jit_sf_edge *sf_edges;
    uint64_t identities;
    uint32_t extra_steps;
    uint32_t call_steps;
    uint32_t helper_calls;
    uint32_t nested_hits, nested_inlined;
    uint32_t tail_depth, tail_max, tail_info, shape_writes;
    uint16_t reader_key, unwind_len, unwind_reason;
    uint8_t depth, promoting, slow_flags;
    rb_jit_sf_tail tail[RB_JIT_SF_MAX_TAIL];
    rb_jit_sf_unwind unwind[RB_JIT_SF_MAX_DEPTH];
#if RB_JIT_NEURAL && RB_JIT_X64
    const struct rb_jit_v11_ic *v11_ics;
#endif
} rb_jit_sf_ctx;

enum { RB_JIT_SF_EDGES = 512 };
typedef struct rb_jit_sf_edge {
    const rb_code *caller;
    const rb_class *klass;
    const rb_shape *shape;
    void *entry; /* NULL for inline readers and empty constructors. */
    rb_code *target;
    const rb_value *init_regs;
    rb_method *body;
    rb_ancestor *origin;
    const rb_ancestor *caller_origin;
    uint32_t packed;
    uint16_t nslot, slot;
    uint8_t args_off, argc, seed_self, finish_reg, reader_slot, call_flags, edge_kind, kw_mode;
} rb_jit_sf_edge;
_Static_assert(sizeof(rb_jit_sf_edge) <= 96, "compact call edge");

typedef struct rb_jit_cache {
    rb_jit_profile profile; /* Prefix shared with the counters-only allocation. */
    rb_jit_loop loops[RB_JIT_CAPACITY];
    rb_jit_arena_page pages[RB_JIT_MAX_PAGES];
    rb_jit_sf_ctx sf_ctx;
    rb_jit_sf_edge *sf_edges;
    uint64_t attempts, compiled, denied, retired, compile_ns;
    uint64_t entries, iterations, steps, guards, overflows, yields;
    uint64_t side_exits, recompiled, evicted, backoffs, ranked, mismatches;
    uint64_t skipped, guard_tests, combined, forwarded;
    uint64_t call_compiled, call_hits, call_frames, call_steps, call_exits;
    uint64_t inlined;
    uint64_t scheduled, wrapped;
    uint64_t iter_batches, iter_steps, iter_exits;
    uint64_t body_compiled, body_hits, body_steps, safepoint_calls;
    uint64_t body_retries, body_finishes, body_side_exits, body_polls;
    uint64_t sf_pauses, sf_resumes, sf_waits;
    uint32_t shapes; /* Count of active JIT shape dependencies. */
    uint32_t committed, peak, used, meta_bytes, clock;
    uint16_t blocks[64]; /* One-based site hints, validated against the weak key. */
    rb_jit_site *recorded;
    rb_jit_paths paths;
    uint8_t trace_fuel, block_hints;
    uint8_t in_jit, deferred_release, deferred_unmap, sf_edges_used;
#if RB_JIT_X64 && defined(RB_JIT_DIAG)
    struct rb_jit_diag *diag;
#endif
#if RB_JIT_NEURAL && RB_JIT_X64
    uint64_t nn_target, nn_counts[6];
    uint64_t nn_partner;
    unsigned nn_mode, nn_other, nn_matched, nn_admission;
    unsigned nn_wakes, nn_lean_emits;
    uint64_t nn_path, nn_steps, nn_calls, nn_exits;
    unsigned nn_visits, nn_debug, nn_clipped, nn_reviews, nn_revisions;
    unsigned nn_changes, nn_eligible, nn_proposals, nn_direct, nn_infers;
    char nn_plan[32];
    /* One transient loop policy. No weak VM pointers or additional per-site storage. */
    uint64_t nn_owner;
    uint32_t nn_handler, nn_strategy, nn_groups[5], nn_members;
    /* V10 and V11 policies are mutually exclusive; share counters/plan buffer to stay <= 64 KiB. */
    struct rb_jit_v10_win *v10_win;
    uint8_t v10_fb_mode, v10_model;
    union {
        struct {
            uint32_t v10_admit[6], v10_fb[3], v10_fb_visits;
            char v10_fb_plan[32];
        };
        struct {
            uint32_t v11_act[8], v11_t2_visits, v11_act_pad;
            char v11_site_plan[32];
        };
    };
    /* V11 Level-2 tiered compositional compiler state (lazily allocated). */
    struct rb_jit_v11_ic *v11_ics;
    uint32_t v11_stale_mask;
    uint16_t v11_ic_next, v11_ic_high, v11_force_plan, v11_tier2_hits;
    uint16_t v11_tier2_compiled, v11_inlined_sites, v11_licm_hoisted;
    uint16_t v11_vhash_elided, v11_vobj_elided;
    uint8_t v11_mode, v11_eager;
#endif
} rb_jit_cache;

static inline size_t rb_jit_bytes(const rb_state *s) {
    if (!s->jit) return 0;
    if (!s->jit_mode) return sizeof(rb_jit_profile);
    const rb_jit_cache *c = (const rb_jit_cache *)s->jit;
    return sizeof(rb_jit_cache) + c->committed + c->meta_bytes;
}

void rb_jit_record(rb_state *s, const rb_code *code, uint32_t pc);
void rb_jit_prune(rb_state *s, uint8_t epoch, int minor);
void rb_jit_invalidate(rb_state *s);
void rb_jit_release(rb_state *s);
#if RB_JIT_X64
void rb_jit_branch(rb_state *s, const rb_code *code, uint32_t index, int yes);
uint64_t rb_jit_run(rb_state *s, const rb_frame *r, uint32_t header, int backedge);
uint64_t rb_jit_body(rb_state *s, const rb_frame *r);
uint32_t rb_jit_call(rb_state *s, const rb_frame *r, uint32_t pc, uint32_t word);
uint32_t rb_jit_yield(rb_state *s, const rb_frame *r, uint32_t arg, uint32_t dst);
uint32_t rb_jit_iter(rb_state *s, rb_frame *r, rb_cont *cont);
void rb_jit_forget_shape(rb_state *s, const rb_shape *shape);
size_t rb_jit_scratch_bytes(void);
size_t rb_jit_template_bytes(void);
#ifdef RB_JIT_DIAG
enum {
    RB_JIT_REJ_NONE = 0,
    RB_JIT_REJ_TOO_SHORT,
    RB_JIT_REJ_TOO_LONG,
    RB_JIT_REJ_WIDE,
    RB_JIT_REJ_HANDLERS,
    RB_JIT_REJ_UNSUPPORTED,
    RB_JIT_REJ_RETRY_SEND,
    RB_JIT_REJ_NO_FINISH,
    RB_JIT_REJ_LOW_WORK,
    RB_JIT_REJ_NO_PROGRESS,
    RB_JIT_REJ_EMIT,
    RB_JIT_REJ_DENIED
};
typedef struct rb_jit_diag_site {
    uint64_t entries, steps, trips, zero_trip_exits;
    uint64_t finishes, side_exits, guard_exits, poll_exits, oom_exits, unwind_exits;
    uint64_t helpers, pauses, resumes, waits;
    uint64_t nested_hits, nested_inlined;
    uint32_t start_pc, last_exit_pc, last_exit_op;
    uint32_t reject_reason, reject_pc, reject_op;
} rb_jit_diag_site;
typedef struct rb_jit_diag {
    rb_jit_diag_site sites[RB_JIT_CAPACITY];
    uint64_t edge_hits, edge_misses, edge_inlined;
    uint64_t call_entries, call_regs_copied, invalidations;
} rb_jit_diag;
const rb_jit_diag *rb_jit_diagnostics(const rb_state *s);
const char *rb_jit_opcode_name(uint32_t op);
const char *rb_jit_reject_name(uint32_t reason);
#endif
enum { RB_JIT_DONE, RB_JIT_GUARD, RB_JIT_OVERFLOW, RB_JIT_POLL, RB_JIT_SIDE, RB_JIT_MISMATCH, RB_JIT_OOM };
#define RB_JIT_RET_OOM     UINT32_C(0x80000000)
#define RB_JIT_RET_POLL    UINT32_C(0x40000000)
#define RB_JIT_RET_UNWOUND UINT32_C(0x20000000)
#define RB_JIT_RET_MASK    UINT32_C(0x1fffffff)

/* The first twelve sites fit in rb_code. Larger methods keep one bit per
 * additional ordinal immediately after the weak ICs. A rejected call graph
 * is still eligible for safepoint compilation in the callee. */
static inline size_t rb_jit_call_tail_size(unsigned count) {
    return count>RB_JIT_SEND_HINTS ? (count-RB_JIT_SEND_HINTS+7u)/8u : 0;
}
static inline uint8_t *rb_jit_call_tail(const rb_code *code) {
    return (uint8_t *)(code->ics+code->ic_count);
}
static inline int rb_jit_call_ready(const rb_code *code, unsigned ordinal) {
    if (ordinal<RB_JIT_SEND_HINTS) return !(code->jit_rejected & (1u<<ordinal));
    if (ordinal>=code->ic_count) return 1;
    unsigned bit=ordinal-RB_JIT_SEND_HINTS;
    return !(rb_jit_call_tail(code)[bit>>3] & (1u<<(bit&7u)));
}

#if RB_JIT_NEURAL
enum { NN_CHECKED = 1, NN_WATCHING = 2, NN_ADAPTIVE = 3, NN_GROUP_WATCH = 5 };

/* Before publication last_use can hold the low bits of an invocation ID.
 * A collision only postpones a probe until its bounded retry deadline. */
static inline uint32_t rb_jit_owner(const rb_fiber *f, const rb_frame *r, unsigned depth) {
    /* A deferred inner method is owned by the invocation containing the
     * observed loop, not by a new intermediate frame on every iteration. */
    while (depth>1 && r->previous<f->frame_count) {
        r=&f->frames[r->previous];
        --depth;
    }
    return (uint32_t)(r->previous < f->frame_count ?
                      f->frames[r->previous].invocation : r->invocation);
}
#endif

static inline int rb_jit_body_ready(rb_state *s, const rb_code *code, const rb_frame *r) {
    (void)r;
    uint16_t slot = code->jit_slot;
    if (slot >= RB_JIT_REJECTED_CALLEE) return 0;
    if (RB_LIKELY(slot && slot <= RB_JIT_CAPACITY)) {
        rb_jit_cache *c = (rb_jit_cache *)s->jit;
        if (RB_LIKELY(c && c->profile.sites[slot - 1].code == code &&
                      c->profile.sites[slot - 1].pc == RB_JIT_BODY)) {
            if (c->loops[slot - 1].kind == RB_JIT_K_SF_CALLEE) return 0;
            uint32_t retry = c->loops[slot - 1].retry;
            if (retry == UINT32_MAX) return 0;
            /* Count skipped visits here. rb_jit_body counts the visit
             * that reaches the deadline, including a retry after eviction. */
            rb_jit_site *site = &c->profile.sites[slot - 1];
            if (retry && site->hits < retry - 1) {
#if RB_JIT_NEURAL
                rb_jit_loop *loop = &c->loops[slot - 1];
                int wake = loop->nn_state == NN_WATCHING &&
                           loop->last_use != rb_jit_owner(s->current, r, loop->nn_left);
                if (loop->nn_state == NN_GROUP_WATCH) {
                    /* A direct and an indirect call may share the same loop
                     * owner. A change of depth alone is not evidence of reuse. */
                    const rb_fiber *f = s->current;
                    const rb_frame *owner = r;
                    wake = 1;
                    for (unsigned depth=0; depth<3 && owner->previous<f->frame_count; ++depth) {
                        owner = &f->frames[owner->previous];
                        if ((uint32_t)owner->invocation == loop->last_use) {
                            wake = 0;
                            break;
                        }
                    }
                }
                if (wake) {
                    loop->nn_state = NN_CHECKED;
                    loop->retry = 0;
                    ++c->nn_wakes;
                    return 1;
                }
#endif
                ++site->hits;
                return 0;
            }
        }
    }
    return 1;
}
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
enum { ITER_INDEX = 1, ITER_ITEMS, ITER_MAP, ITER_FIND };

typedef struct { uint8_t parent, ordinal, child; } call_edge;
typedef struct { uint8_t depth, slot, write, yielded; } call_local;
typedef struct {
    uint16_t slots, shape;
    uint16_t keys[CALL_BODIES];
    uint8_t argc, bodies, edges, locals, depth;
    uint8_t block, lambda, callback, wrapper; /* One-based node or capture, zero for absent. */
    uint8_t iterator, yielded, frames_per_item;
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
    const rb_env *caller_env;
    const rb_proc *yielded;
    const rb_class *klass;
    rb_value receiver;
    const rb_value *args;
    rb_jit_yield_schedule schedule;
} rb_jit_call_ir;

typedef struct {
    unsigned size, guard_tests, combined, forwarded;
} rb_jit_emit_stats;

/* Safepoint region metadata (heap-owned in loop->meta) and runtime context
 * passed to native safepoint code in r13. No heap pointers appear in RX code. */
enum { SF_META_LOOP = 1u, SF_META_IVAR = 2u, SF_META_OUTER = 4u, SF_META_VIRTUAL = 8u,
       SF_META_TAIL = 16u, SF_META_V11_VMAT = 32u };
typedef struct {
    uint16_t self_shape; /* Monomorphic self shape hint, or 0 if polymorphic/unused. */
    uint16_t reader_shape; /* Zero if the region does not inline a reader. */
    uint16_t reader_key:10, flags:6;
    uint8_t reader_pc, retry_send; /* 1..SF_INSNS: single send; 255: multiple unresolved sends. */
} rb_jit_sf_meta;
#define RB_JIT_RETRY_MULTI 255u
_Static_assert((unsigned)RB_JIT_SF_INSNS < RB_JIT_RETRY_MULTI, "multi-send sentinel fits retry_send");
_Static_assert(RB_JIT_CAPACITY <= 1024, "reader key fits the profile index");
_Static_assert(sizeof(rb_jit_sf_meta) == 8, "compact region metadata");

/* Compact transient facts per bytecode slot (8 bytes/slot, stack-only during
 * safepoint compilation). Immutable value facts survive heap mutations; mutable
 * container facts are invalidated conservatively on potentially aliasing writes. */
enum {
    JIT_T_ANY      = 0u,
    JIT_T_FIXNUM   = 1u << 0,
    JIT_T_NIL      = 1u << 1,
    JIT_T_TRUE     = 1u << 2,
    JIT_T_FALSE    = 1u << 3,
    JIT_T_BOOL     = JIT_T_TRUE | JIT_T_FALSE,
    JIT_T_SYMBOL   = 1u << 4,
    JIT_T_FLONUM   = 1u << 5,
    JIT_T_STRING   = 1u << 6, /* Plain RB_CORE_STRING instance. */
    JIT_T_ARRAY    = 1u << 7, /* Plain RB_CORE_ARRAY instance. */
    JIT_T_HASH     = 1u << 8, /* Plain RB_CORE_HASH instance. */
    JIT_T_OBJECT   = 1u << 9,

    JIT_F_CONST      = 1u << 0, /* Exact constant at code->constants[aux]. */
    JIT_F_IMM_NONNEG = 1u << 1, /* Proven non-negative Fixnum. */
    JIT_F_TRUTHY     = 1u << 2, /* Proven neither nil nor false. */
    JIT_F_FALSY      = 1u << 3, /* Proven nil or false. */
    JIT_F_INTERNED   = 1u << 4, /* Plain RB_STR_INTERNED fstring at constants[aux]. */
    JIT_F_FRESH      = 1u << 5, /* Freshly allocated in region, not yet aliased/escaped. */
    JIT_F_HASH_PLAIN = 1u << 6, /* Mutable: fresh Hash with !table, !frozen, !identity, !iterators. */
    JIT_F_ARR_LEN    = 1u << 7, /* Mutable: Array with exact known length in aux. */
    JIT_F_MUTABLE    = JIT_F_FRESH | JIT_F_HASH_PLAIN | JIT_F_ARR_LEN
};

typedef struct {
    uint16_t types, flags, aux, origin;
} rb_jit_fact;
_Static_assert(sizeof(rb_jit_fact) == 8, "compact JIT fact");

enum {
    SF_OPT_B_FIX        = 1u << 0,
    SF_OPT_C_FIX        = 1u << 1,
    SF_OPT_B_NONNEG     = 1u << 2,
    SF_OPT_B_CLASS      = 1u << 3,
    SF_OPT_C_NIL        = 1u << 4,
    SF_OPT_C_IMM        = 1u << 5,
    SF_OPT_IN_BOUNDS    = 1u << 6,
    SF_OPT_B_NIL        = 1u << 7,
    SF_OPT_HASH_FRESH0  = 1u << 8,
    SF_OPT_HASH_FRESH1  = 1u << 9,
    SF_OPT_KEY_INTERNED = 1u << 10,
    SF_OPT_KEY_SYM      = 1u << 11,
    SF_OPT_KEY_FIX      = 1u << 12,
    SF_OPT_HASH_DEFAULT = 1u << 13,
    SF_OPT_FOLD_CONST   = 1u << 14,
    SF_OPT_B_TRUTHY     = 1u << 15
};

struct rb_jit_helpers {
    int (*const_str)(rb_jit_sf_ctx *ctx, uint32_t kidx, rb_value *dst);
    int (*get_outer)(rb_jit_sf_ctx *ctx, uint32_t depth, uint32_t slot, rb_value *dst);
    int (*set_outer)(rb_jit_sf_ctx *ctx, uint32_t depth, uint32_t slot, rb_value val);
    int (*ivar_get)(rb_jit_sf_ctx *ctx, uint32_t kidx, uint32_t check, rb_value *dst);
    int (*ivar_set)(rb_jit_sf_ctx *ctx, uint32_t kidx, rb_value val);
    int (*const_get)(rb_jit_sf_ctx *ctx, uint32_t kidx, rb_value *dst);
    int (*hash_new)(rb_jit_sf_ctx *ctx, rb_value *dst);
    int (*array_new)(rb_jit_sf_ctx *ctx, const rb_value *src, uint32_t count, rb_value *dst);
    int (*str_add)(rb_jit_sf_ctx *ctx, rb_value recv, rb_value arg, uint32_t ordinal, rb_value *dst);
    int (*str_eq)(rb_jit_sf_ctx *ctx, rb_value recv, rb_value other, rb_value *dst);
    int (*hash_get)(rb_jit_sf_ctx *ctx, rb_value recv, rb_value key, rb_value *dst);
    int (*hash_set)(rb_jit_sf_ctx *ctx, rb_value recv, rb_value key, rb_value val, rb_value *dst);
    int (*hash_key)(rb_jit_sf_ctx *ctx, rb_value recv, rb_value key, rb_value *dst);
    int (*arr_set)(rb_jit_sf_ctx *ctx, rb_value recv, rb_value idx, rb_value val, rb_value *dst);
    int (*arr_push)(rb_jit_sf_ctx *ctx, rb_value recv, const rb_value *args, uint32_t argc, rb_value *dst);
    int (*arr_pop)(rb_jit_sf_ctx *ctx, rb_value recv, rb_value *dst);
    int (*class_new)(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t ordinal, rb_value *dst);
    int (*flt_op)(rb_jit_sf_ctx *ctx, uint32_t op, rb_value left, rb_value right, rb_value *dst);
    int (*key_given)(rb_jit_sf_ctx *ctx, uint32_t local);
    const rb_class *(*case_class)(rb_jit_sf_ctx *ctx, rb_value value);
    int (*call_ruby)(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t packed, rb_value *dst);
    int (*leaf_call)(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t packed, rb_value *dst);
    int (*symbol_send)(rb_jit_sf_ctx *ctx, rb_value recv, uint32_t packed, rb_value *dst);
#if RB_JIT_NEURAL
    int (*v11_mat)(rb_jit_sf_ctx *ctx, const uint64_t *vf, uint64_t vobj_meta, uint64_t vhash_meta);
#endif
};

enum { SF_OP_EXIT = 256, SF_OP_CONST_IMM, SF_OP_CONST_TBL, SF_OP_CONST_STR,
       SF_OP_VARRAY, SF_OP_VLOAD, SF_OP_VNOP, SF_OP_CORE, SF_OP_CLASS_MATCH,
       SF_OP_HASH_CACHED, SF_OP_CALL_RUBY, SF_OP_TAIL_SELF, SF_OP_LEAF,
       SF_OP_VHASH_NEW, SF_OP_VHASH_SET, SF_OP_VHASH_GET, SF_OP_VOBJ_NEW };
typedef struct {
    uint16_t op;
    uint8_t width, dst, a, cond, target;
    uint16_t b, c;
    int16_t field_slot; /* >= 0 for inline self_ivars load or key encoding, else -1. */
    uint16_t opt;       /* SF_OPT_* flags proven by rb_jit_fact dataflow. */
    rb_value literal;
} rb_jit_sf_op;
_Static_assert(sizeof(rb_jit_sf_op) == 24, "compact safepoint IR op");

enum { SF_VARR_MAX = 8, SF_VARR_ALIASES = 4 };
#if RB_JIT_NEURAL
enum { SF_PLAN_INLINE=1, SF_PLAN_TYPES=2, SF_PLAN_ESCAPE=4, SF_PLAN_REGS=8,
       SF_PLAN_PROBE=16, SF_PLAN_NOHASH=32, SF_PLAN_XREGS=64 };
/* V11 Level-2 compositional compiler plan bits (512+ orthogonal combinations). */
enum {
    V11_INLINE_MASK  = 3u,   /* 0=off, 1=tiny(<=10), 2=med(<=24), 3=large(<=40) */
    V11_PIC2         = 4u,   /* 2-way bimorphic inline cache at SF_OP_CALL_RUBY */
    V11_ESCAPE       = 8u,   /* loop hoisted-const + dead-after-loop Array escape */
    V11_XREGS        = 16u,  /* cross-op Belady r8..r11 register cache */
    V11_ALIAS        = 32u,  /* Fixnum alias type propagation */
    V11_NOHASH       = 64u,  /* compact hash emission */
    V11_LICM         = 128u, /* loop-invariant guard hoisting before loop header */
    V11_TIER2_RETIRE = 256u, /* retire permanently zero-progress side-exit regions */
    V11_VHASH        = 512u, /* dead-after-use small Hash scalar replacement */
    V11_VOBJ         = 1024u,/* interprocedural virtual Object.new scalar replacement */
    V11_TABLE_PROBE  = 2048u /* multi-entry rb_table scan + atomic IVAR_SET inlining */
};
enum { V11_IC_CAP = 512, V11_MAX_INLINE_SITES = 6, V11_MAX_INLINE_OPS = 56,
       V11_MAX_INLINE_REGS = 24, V11_VOBJ_MAX_FIELDS = 4 };
typedef struct rb_jit_v11_ic {
    const rb_class *klass;
    const rb_shape *shape;
    const rb_code *target;
    uint64_t shape_sig; /* Packed up to 4 exact (kidx:12, slot:4) pairs + count in nfields. */
    uint16_t owner_slot;
    uint8_t nfields;
} rb_jit_v11_ic;
enum {
    V11_MOP_MOVE = 1, V11_MOP_CONST, V11_MOP_SELF, V11_MOP_IVAR, V11_MOP_IVAR_SET,
    V11_MOP_FIX_ADD, V11_MOP_FIX_SUB, V11_MOP_FIX_MUL,
    V11_MOP_FIX_MOD_K, V11_MOP_FIX_DIV_POW2, V11_MOP_FIX_MOD_POW2,
    V11_MOP_FIX_LT, V11_MOP_FIX_LE, V11_MOP_FIX_GT, V11_MOP_FIX_GE,
    V11_MOP_FIX_EQ, V11_MOP_FIX_NE, V11_MOP_OBJ_EQ, V11_MOP_OBJ_NEQ,
    V11_MOP_STR_BYTESIZE, V11_MOP_ARR_LEN, V11_MOP_ARR_EMPTY, V11_MOP_ARR_AT,
    V11_MOP_HASH_LEN, V11_MOP_HASH_KEY, V11_MOP_HASH_GET,
    V11_MOP_GUARD_TRUTHY, V11_MOP_GUARD_FALSY,
    V11_MOP_SUB_GUARD, V11_MOP_RESTORE_SELF,
    V11_MOP_FINISH
};
typedef struct {
    uint8_t op, dst, a, b;
    uint16_t slot;
    rb_value literal;
} rb_jit_v11_mop;
typedef struct {
    uint16_t ic_idx;
    uint8_t has_shape, argc, nregs, nops, steps, id_delta;
    uint8_t has_self, has_ivar_set, ret_fixnum;
    rb_jit_v11_mop ops[V11_MAX_INLINE_OPS];
} rb_jit_v11_way;
typedef struct {
    uint8_t ir_pc, nways;
    int8_t vobj_way;
    rb_jit_v11_way ways[2];
} rb_jit_v11_call;
typedef struct {
    uint8_t active, alloc_ip, end_ip, nkeys, nalias;
    uint8_t alias[SF_VARR_ALIASES];
    uint16_t key_kidx[2];
} rb_jit_v11_vhash;
typedef struct {
    uint8_t active, alloc_ip, end_ip, argc, args_base, nfields, init_steps, nalias;
    uint8_t alias[SF_VARR_ALIASES];
    uint8_t field_kind[V11_VOBJ_MAX_FIELDS]; /* 0=const, 1=caller arg */
    uint8_t field_arg[V11_VOBJ_MAX_FIELDS];
    rb_value field_const[V11_VOBJ_MAX_FIELDS];
    uint16_t ic_idx;
} rb_jit_v11_vobj;
#endif
typedef struct {
    rb_jit_sf_op ops[RB_JIT_SF_INSNS];
    uint8_t label[RB_JIT_SF_INSNS + 1];
    uint32_t start_ip, length;
    uint16_t self_shape;
    uint8_t is_loop, flags, retry_send;
    rb_jit_inline_method reader;
    uint16_t reader_key, reader_shape;
    uint8_t reader_pc;
    uint8_t varr_count, varr_ip, varr_end, varr_nalias;
    uint8_t varr_alias[SF_VARR_ALIASES];
#if RB_JIT_NEURAL
    uint8_t plan, tag_elided, arrays_elided, argument_reader;
    uint8_t tag_pc[RB_JIT_SF_INSNS];
    uint16_t v11_plan;
    uint8_t v11_ncalls, v11_licm_n;
    uint8_t v11_licm_slot[4], v11_licm_kind[4];
    rb_jit_v11_call *v11_calls;
    rb_jit_v11_vhash v11_vhash;
    rb_jit_v11_vobj v11_vobj;
#endif
    uint8_t has_tail, tail_argc, tail_args, tail_seed_self, tail_locals, tail_fin_steps;
#ifdef RB_JIT_DIAG
    uint32_t diag_reject_reason, diag_reject_pc, diag_reject_op;
#endif
} rb_jit_sf_ir;

_Static_assert(RB_JIT_CAPACITY <= UINT16_MAX && RB_SHAPE_LIMIT <= UINT16_MAX, "call guard indices");
_Static_assert(sizeof(loop_inputs) < 128, "disp8 input offsets");
_Static_assert(sizeof(call_work) < 128, "disp8 work offsets");
_Static_assert(offsetof(rb_jit_sf_ctx, regs) <= 128, "disp8 safepoint ctx offsets");
_Static_assert(sizeof(rb_jit_helpers) <= 256, "safepoint helper table");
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
    return &((const rb_jit_paths *)loop->meta)->objects;
}
static inline const call_plan *call_info(const rb_jit_loop *loop) {
    return (const call_plan *)loop->meta;
}
static inline const rb_jit_sf_meta *sf_info(const rb_jit_loop *loop) {
    return (const rb_jit_sf_meta *)loop->meta;
}
static inline const rb_code *call_code(const rb_state *s, const call_plan *plan, unsigned i) {
    return s->jit->sites[plan->keys[i]].code;
}
static inline unsigned block_hash(const rb_code *code) {
    return (unsigned)((uintptr_t)code >> 4) & 63u;
}

/* Architecture backend entry points (implemented by rb_jit_x64.c). */
void *rb_jit_arch_alloc_page(void);
int rb_jit_arch_seal_page(void *page, int writable);
void rb_jit_arch_unmap(void *page);
int rb_jit_arch_emit_loop(rb_jit_region *body, unsigned mode, uint8_t *out_code,
                          rb_jit_emit_stats *stats);
int rb_jit_arch_emit_call(rb_jit_call_ir *ir, uint8_t *out_code, rb_jit_emit_stats *stats);
#if RB_JIT_NEURAL
unsigned rb_jit_arch_reg_opportunities(const rb_jit_sf_ir *ir);
unsigned rb_jit_arch_xreg_opportunities(const rb_jit_sf_ir *ir);
#endif
int rb_jit_arch_emit_safepoint(const rb_jit_sf_ir *ir, uint8_t *out_code, rb_jit_emit_stats *stats);
size_t rb_jit_arch_buffer_bytes(void);

#endif /* RB_JIT_INTERNAL && RB_ENABLE_JIT && RB_JIT_X64 */
