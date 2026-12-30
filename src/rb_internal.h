#ifndef RB_INTERNAL_H
#define RB_INTERNAL_H
#include "rb_machine.h"
#include "rb_opcode.h"
#include <string.h>
#include <stdlib.h>
#include <assert.h>

#if defined(__GNUC__) || defined(__clang__)
#define RB_NOINLINE __attribute__((noinline))
#define RB_ALWAYS_INLINE __attribute__((always_inline)) inline
#define RB_LIKELY(x) __builtin_expect(!!(x), 1)
#define RB_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define RB_PREFETCH(p) __builtin_prefetch((p), 0, 1)
#elif defined(_MSC_VER)
#define RB_NOINLINE __declspec(noinline)
#define RB_ALWAYS_INLINE __forceinline
#define RB_LIKELY(x) (x)
#define RB_UNLIKELY(x) (x)
#define RB_PREFETCH(p) ((void)(p))
#else
#define RB_NOINLINE
#define RB_ALWAYS_INLINE inline
#define RB_LIKELY(x) (x)
#define RB_UNLIKELY(x) (x)
#define RB_PREFETCH(p) ((void)(p))
#endif

#ifndef RB_THREADED_DISPATCH
#if defined(__GNUC__) || defined(__clang__)
#define RB_THREADED_DISPATCH 1
#else
#define RB_THREADED_DISPATCH 0
#endif
#endif

#ifdef RB_PROFILE_VM
enum { RB_PROF_OPCODE, RB_PROF_FRAME, RB_PROF_BUILTIN, RB_PROF_PARAMETERS,
       RB_PROF_PARAMETER_PAIRS, RB_PROF_INTERN, RB_PROF_INTERN_HASH, RB_PROF_INTERN_EQL,
       RB_PROF_SEND_SUCCESSOR, RB_PROF_FAST_FRAME, RB_PROF_ALLOC, RB_PROF_EVENTS };
void rb_profile_vm(unsigned event,unsigned detail);
#define RB_PROFILE(event,detail) rb_profile_vm(event,detail)
#else
#define RB_PROFILE(event,detail) ((void)0)
#endif

#ifndef RB_IVAR_SHAPES
#define RB_IVAR_SHAPES 1
#endif

enum { RB_BOOT = 1u, RB_STRESS = 2u, RB_IN_ALLOCATOR = 4u, RB_COMPILE_RBC = 16u,
       RB_STATE_CUSTOM_EQ = 32u, RB_IN_LEAF = 64u };
#define RB_PORTABLE_CODE RB_COMPILE_RBC
enum { RB_GLOBAL_READ, RB_GLOBAL_WRITE, RB_CONSTANT_WRITE };
#define RB_SOURCE_LIMIT (8u * 1024u * 1024u)
enum { C_PROC = 1u << 16, C_METHOD = 1u << 17, C_CLASS = 1u << 18, C_BLOCK = 1u << 19,
        C_RAW_ARGS = 1u << 20, C_ARGMAP = 1u << 21, C_FORWARD = 1u << 22 }; /* RAW_ARGS: private Enumerator sink. */
/* Live counts and spare builder capacity have independent ownership. */
enum { C_SPARE_WORDS=1u<<25, C_SPARE_CONSTANTS=1u<<26, C_SPARE_LOCALS=1u<<27,
       C_SPARE_HANDLERS=1u<<28, C_SPARE_METADATA=1u<<29 };
#define C_SPARE_MASK (C_SPARE_WORDS|C_SPARE_CONSTANTS|C_SPARE_LOCALS|C_SPARE_HANDLERS|C_SPARE_METADATA)
/* Scalar for uses an ordinary yielded block with one anonymous argument. */
#define C_FOR (1u<<30)
/* Checked one-argument decomposition, before the block body or its positional default. */
#define C_DECOMPOSE UINT32_C(0x80000000)
#define RB_PARAMETER_LIMIT 128u
/* Packed into rb_code.simple_arity when RB_CODE_SIMPLE_PARAMETERS is clear. */
#define RB_SIMPLE_KW_FLAG 0x8000u
_Static_assert(RB_PARAMETER_LIMIT < RB_SIMPLE_KW_FLAG, "simple_arity keyword flag");
/* RB_T_CODE header bit, derived from the code tree; never an image field. */
#define RB_CODE_REDO_CATCH 4u
#define RB_CODE_SEALED 8u
#define RB_CODE_SIMPLE_PARAMETERS 16u
#define RB_CODE_INITIAL_IVAR 32u
#define RB_CODE_BLOCK_BORROW 64u
_Static_assert(!((unsigned)RB_GC_FAST_FREE & ((unsigned)RB_GC_QUEUED | (unsigned)RB_OBJ_FROZEN | (unsigned)RB_TABLE_PAIRS | (unsigned)RB_TABLE_SHAPED | (unsigned)RB_FIBER_REMEMBERED | RB_CODE_REDO_CATCH | RB_CODE_SEALED | RB_CODE_SIMPLE_PARAMETERS | RB_CODE_INITIAL_IVAR | RB_CODE_BLOCK_BORROW)),
               "fast free header flag");
_Static_assert(!(RB_CODE_BLOCK_BORROW & (RB_GC_QUEUED | RB_OBJ_FROZEN | RB_CODE_REDO_CATCH | RB_CODE_SEALED | RB_CODE_SIMPLE_PARAMETERS | RB_CODE_INITIAL_IVAR)),
               "block borrow flag");
_Static_assert(!(RB_CODE_INITIAL_IVAR & (RB_GC_QUEUED | RB_OBJ_FROZEN | RB_CODE_REDO_CATCH | RB_CODE_SEALED | RB_CODE_SIMPLE_PARAMETERS)),
               "initial ivar flag");
_Static_assert(!(RB_CODE_SIMPLE_PARAMETERS & (RB_GC_QUEUED | RB_OBJ_FROZEN | RB_CODE_REDO_CATCH | RB_CODE_SEALED)),
               "simple parameter flag");
_Static_assert(!(RB_CODE_SEALED & (RB_GC_QUEUED | RB_OBJ_FROZEN | RB_CODE_REDO_CATCH)),
               "sealed code flag");
static inline size_t rb_code_capacity(size_t count) {
    size_t capacity=8;
    if (!count) return 0;
    while (capacity<count) capacity*=2;
    return capacity;
}
static inline size_t rb_code_storage(const rb_code *c, size_t count, size_t stride, unsigned flag) {
    return (c->flags & flag ? rb_code_capacity(count) : count)*stride;
}
static inline uint32_t rb_code_flags(const rb_code *c) { return c->flags & ~C_WORD_MASK; }
static inline size_t rb_code_bytes(const rb_code *c) {
    size_t slots=c->word_count/4;
    if (c->flags&C_WIDE) return (slots+1+c->words[slots])*sizeof(*c->words);
    if (c->flags&C_COMPACT) return slots*sizeof(*c->words);
    return rb_code_storage(c,c->word_count,sizeof(*c->words),C_SPARE_WORDS);
}
/* Raw representation operation; production code producers go through seal. */
rb_status rb_code_pack(rb_state *s, rb_code *code);
enum rb_code_origin { RB_SEAL_SOURCE, RB_SEAL_UNITS, RB_SEAL_ENUM_DRIVER, RB_SEAL_ENUM_SINK };
rb_status rb_code_seal(rb_state *s, rb_code *code, enum rb_code_origin origin);
uint32_t rb_code_redo_body(const rb_code *code);
rb_status rb_frame_environment(rb_state *s, uint32_t frame);
rb_status rb_method_environment(rb_state *s, uint32_t frame, rb_env **out);
#include "rb_insn.h"
enum { RB_PROBE_CALL, RB_PROBE_IMPLICIT, RB_PROBE_CONST, RB_PROBE_AT, RB_PROBE_YIELD, RB_PROBE_SUPER };
#define RB_META_CLASS UINT32_C(0x80000000)
#define RB_META_YIELD UINT32_C(0x40000000)
#define RB_META_SUPER UINT32_C(0x20000000)
#define RB_META_SINGLE_DEF UINT32_C(0x10000000)
#define RB_META_PARAMETER UINT32_C(0x08000000)
/* Source records: logical PC, signed line split low/high, tag | (file constant + 1). */
#define RB_META_LINE UINT32_C(0x02000000)
#define RB_LINE_FILE UINT32_C(0x00ffffff)
#define RB_ARGS_PACKED 256u
#define RB_CALL_LITERAL 512u
#define RB_ARGS_KEYWORDS 1024u
#define RB_CALL_HASH_MERGE 2048u
#define RB_CALL_PUBLIC 4096u
#define RB_CALL_TO_A 8192u
#define RB_CALL_TO_HASH 16384u
#define RB_CALL_TO_ARY 32768u
#define RB_CALL_RANGE_SIZE 65536u
#define RB_CALL_AUTOLOAD 1048576u
/* A source-only send can borrow the first literal argument until a miss.
 * Clear this flag before lookup or publishing a Ruby request. */
#define RB_ARGS_TEXT 131072u
/* A source-only pair marks a private result and its sole receiver use.
 * These hints never enter a lookup key or a Ruby request. */
#define RB_TEXT_PRODUCE 262144u
#define RB_TEXT_CONSUME 524288u
#define RB_TEXT_CHAIN (RB_TEXT_PRODUCE|RB_TEXT_CONSUME)
/* A single borrowed local can use the result slot as a snapshot if its
 * cell becomes authoritative. Packed and keyword windows stay in temps. */
static inline int rb_yield_window(rb_site site, uint32_t slots, uint32_t locals, uint32_t dest) {
    uint32_t extra=(site.flags&RB_ARGS_KEYWORDS)!=0;
    return (site.flags&~(RB_ARGS_PACKED|RB_ARGS_KEYWORDS))==RB_META_YIELD &&
        site.args<=slots && site.argc<=slots-site.args && site.argc>=extra &&
        (!(site.flags&RB_ARGS_PACKED) || site.argc==extra+1) &&
        (!site.argc || site.args>=locals ||
         (site.flags==RB_META_YIELD && site.argc==1 && dest>=locals));
}
/* OP_ARG_APPEND mode 2: append one ordinary Hash only when it has entries. */
#define RB_APPEND_NONEMPTY_HASH 2u
enum { RB_PROC_LAMBDA = 1u };
enum { RB_CLASS_SUPER = 1u, RB_CLASS_MODULE = 2u, RB_CLASS_SINGLETON = 4u };
enum { RB_ANCESTOR_OWN = 1u, RB_ANCESTOR_SPLIT = 2u, M_VISIBILITY = 1u };
/* Internal literal insertion selects a rooted builtin descriptor, bypassing
 * replaceable Hash#[]=. It is never set by ordinary source method calls. */
#define RB_CALL_HASH_STORE 8u
#define RB_CALL_ENUM_RESUME 16u
/* Private lookup returns RB_UNDEF for absence and never executes a default. */
#define RB_CALL_HASH_PROBE 32u
#define RB_CALL_SUPER 64u
#define RB_SUPER_FORWARD 128u
#define RB_FIBER_ENUMERATOR 1u
/* Four-word metadata record, distinguished from rb_site by flags. */
typedef struct rb_class_site { uint32_t name, body, superclass, flags; } rb_class_site;
enum { RB_PARAM_PRE, RB_PARAM_OPTIONAL, RB_PARAM_REST, RB_PARAM_POST,
       RB_PARAM_KEYREQ, RB_PARAM_KEY, RB_PARAM_KEYREST, RB_PARAM_NOKEY, RB_PARAM_BLOCK };
typedef struct rb_parameters { uint32_t pre, optional, post, rest, block, keyreq, key, keyrest, nokey; } rb_parameters;
static inline int rb_accepts_keywords(const rb_parameters *p) {
    return p->keyreq || p->key || p->keyrest!=RB_NO_INDEX || p->nokey;
}
_Static_assert(sizeof(rb_site)==16 && sizeof(rb_class_site)==16,"metadata record width");
enum { RB_NATIVE_KW = 1u, RB_NATIVE_PRIMITIVE = 2u };
/* Private to built-in gems. No allocation, reentry or mutation. The arguments
 * are borrowed for this call only. RB_UNDEF selects the handle-based leaf. */
typedef struct rb_leaf_primitive {
    rb_value (*apply)(rb_value, const rb_value *, uint32_t);
} rb_leaf_primitive;
rb_status rb_define_primitive(rb_handle_scope *, rb_handle, const char *,
                              rb_native_function, rb_leaf_primitive *,
                              uint8_t, uint8_t, uint8_t);
typedef struct rb_native_entry {
    rb_native_function function;
    void *context;
    uint8_t min_argc, max_argc, leaf_flags, leaf_ret;
    uint8_t native_flags;
} rb_native_entry;
#include "rb_core.h"
#include "rb_thread.h"

static RB_ALWAYS_INLINE uint64_t rb_hash_finalize(uint64_t x) {
    x ^= x >> 33;
    x *= UINT64_C(0xff51afd7ed558ccd);
    x ^= x >> 32;
    return x & (uint64_t)RB_FIX_MAX;
}
static RB_ALWAYS_INLINE uint64_t rb_hash_symbol_code(rb_value value) {
    return rb_hash_finalize(value ^ UINT64_C(0x9e3779b97f4a7c15));
}
static RB_ALWAYS_INLINE uint64_t rb_hash_fixnum_code(rb_value value) {
    return rb_hash_finalize(value ^ UINT64_C(0xbf58476d1ce4e5b9));
}

static RB_ALWAYS_INLINE uint64_t rb_string_hash_from32(uint32_t h32) {
    return rb_hash_finalize((uint64_t)h32 * UINT64_C(0x9e3779b97f4a7c15));
}

static RB_ALWAYS_INLINE int rb_eql_string_fast(const rb_string *a, const rb_string *b) {
    uint32_t len = a->length;
    if (len != b->length) return 0;
    if (RB_LIKELY(a->encoding == b->encoding)) {
        if (!len) return 1;
        if (a->bytes[0] != b->bytes[0]) return 0;
        if (len == 1) return 1;
        if (len <= 4)
            return a->bytes[len - 1] == b->bytes[len - 1] &&
                (len <= 2 || (a->bytes[1] == b->bytes[1] && a->bytes[len - 2] == b->bytes[len - 2]));
        return memcmp(a->bytes, b->bytes, len) == 0;
    }
    return rb_eql_string(a, b);
}
#if RB_FAST_FIXNUM
enum {
    RB_FOP_NONE, RB_FOP_ADD, RB_FOP_SUB, RB_FOP_MUL, RB_FOP_DIV, RB_FOP_MOD,
    RB_FOP_AND, RB_FOP_OR, RB_FOP_XOR,
    RB_FOP_EQ, RB_FOP_LT, RB_FOP_LE, RB_FOP_GT, RB_FOP_GE
};
static inline uint8_t rb_fixnum_op(unsigned id) {
    switch (id) {
    case B_ADD: return RB_FOP_ADD;
    case B_SUB: return RB_FOP_SUB;
    case B_INTEGER_MUL: return RB_FOP_MUL;
    case B_INTEGER_DIVIDE: return RB_FOP_DIV;
    case B_MOD: case B_MODULO: return RB_FOP_MOD;
    case B_BIT_AND: return RB_FOP_AND;
    case B_BIT_OR: return RB_FOP_OR;
    case B_BIT_XOR: return RB_FOP_XOR;
    case B_INTEGER_EQUAL: return RB_FOP_EQ;
    case B_LESS: return RB_FOP_LT;
    case B_LESS_EQUAL: return RB_FOP_LE;
    case B_GREATER: return RB_FOP_GT;
    case B_GREATER_EQUAL: return RB_FOP_GE;
    default: return RB_FOP_NONE;
    }
}
#endif
#include "rb_prelude.h"
_Static_assert((unsigned)B_AUTOLOAD_DRIVER < (unsigned)B_CORE_FIRST,"basic builtin ID range");
_Static_assert((unsigned)B_CORE_LAST <= (unsigned)B_NATIVE, "builtin ID ranges");
enum { RB_H_ENSURE = 1u, RB_H_RESCUE = 2u, RB_H_LOOP = 4u };
enum { RB_REGION_BODY, RB_REGION_MATCH, RB_REGION_RESCUE, RB_REGION_ELSE, RB_REGION_ENSURE };
/* LOOP_CONTROL: {op,value_register,handler,loop_transfer_kind}; redo uses a=0.
 * Loop transfers and retry carry the region index in origin_pc. Method-body
 * returns keep their real logical PC; only their private kind distinguishes
 * them from Proc/lambda/eval returns while in the originating invocation. */

/* Branches carry absolute word PCs: {op,condition_register,word_pc,0}.
 * OP_JUMP ignores its condition operand. Truth tests never dispatch methods. */

void *rb_mem(rb_state *s, void *old, size_t before, size_t after);
#if RB_ENABLE_JIT
#include "rb_jit.h"
#else
#define RB_JIT_METHOD(s,code) ((void)0)
#define RB_JIT_LOOP(s,code,pc) ((void)0)
#endif
/* The interpreter and native tiers share the same weak site table. */
static inline size_t rb_site_bytes(unsigned count) {
    size_t size=(size_t)count*sizeof(rb_site_ic);
#if RB_ENABLE_JIT && RB_JIT_X64
    size+=rb_jit_call_tail_size(count);
#endif
    return size;
}
int rb_prepare_sites(rb_state *s, rb_code *code, uint32_t ordinal);
void rb_pool_drain(rb_state *s);
rb_header *rb_object_new(rb_state *s, uint8_t type, size_t bytes, unsigned klass);
rb_header *rb_object_alloc(rb_state *s, uint8_t type, size_t bytes, size_t zero_bytes, unsigned klass);
void rb_object_free(rb_state *s, rb_header *h);
extern const uint8_t rb_gc_observed;
void rb_gc_poll(rb_state *s);
void rb_stack_trim(rb_state *s, rb_fiber *fiber);
rb_status rb_fail(rb_state *s, unsigned error, const char *message);
/* Zero-origin exits. The VM's instruction transfers retain their logical PC. */
rb_step rb_builtin_return(rb_state *s, rb_value value);
rb_step rb_builtin_fail(rb_state *s, rb_status status);
rb_step rb_builtin_error(rb_state *s, unsigned klass, const char *message);
rb_string *rb_string_alloc(rb_state *s, uint32_t capacity);
rb_value rb_string_new(rb_state *s, const char *bytes, size_t size);
rb_value rb_string_copy(rb_state *s, const rb_string *source);
rb_fstring *rb_fstring_alloc(rb_state *s, uint32_t capacity);
rb_value rb_string_key_step(rb_state *s, const rb_string *source, rb_cont *c, rb_value *slot);
rb_value rb_frozen_string(rb_state *s, const rb_string *source, uint64_t hash);
rb_value rb_intern(rb_state *s, const char *bytes, size_t size);
rb_table *rb_table_new(rb_state *s, unsigned storage);
static inline size_t rb_hash_buffer_bytes(uint32_t capacity) {
    return (size_t)capacity*(sizeof(rb_entry)+sizeof(uint32_t));
}
rb_status rb_pairs_reserve(rb_state *s, rb_table *table, uint32_t need);
rb_value rb_table_get(rb_table *t, rb_value key);
/* The bytecode verifier checks the ivar Symbol, and the executing code
 * roots it. Only the numeric position is speculative across receivers. */
static RB_ALWAYS_INLINE rb_value *rb_ivar_pair_hit(rb_state *s, rb_table *t, rb_value name) {
    assert(t && (t->h.flags & RB_TABLE_PAIRS));
    assert(rb_is_symbol(name) && rb_symbol_index(name)<s->symbol_count);
    uint32_t i=s->symbols[rb_symbol_index(name)].pair_slot;
    return i<t->used && t->pairs[i].key==name ? &t->pairs[i].value : NULL;
}
rb_value rb_ivar_pair_miss(rb_state *s, rb_table *t, rb_value name);
static RB_ALWAYS_INLINE rb_value rb_ivar_pair_get(rb_state *s, rb_table *t, rb_value name) {
    if (!t) return RB_UNDEF;
    rb_value *slot=rb_ivar_pair_hit(s,t,name);
    return RB_LIKELY(slot) ? *slot : rb_ivar_pair_miss(s,t,name);
}
static inline rb_value rb_hash_symbol_get(const rb_hash *h, rb_value key) {
    if (!h) return RB_UNDEF;
    if (h->table) return rb_table_get(h->table, key);
    if (h->small_len && h->small[0].key == key) return h->small[0].value;
    if (h->small_len == 2 && h->small[1].key == key) return h->small[1].value;
    return RB_UNDEF;
}
rb_status rb_table_set(rb_state *s, rb_table *t, rb_value key, rb_value value);
rb_status rb_array_reserve(rb_state *s, rb_array *array, uint32_t needed);
rb_status rb_array_append(rb_state *s, rb_array *array, rb_value value);
rb_value rb_ivar_get(rb_value receiver, rb_value name);
bool rb_ivar_name(const rb_state *s, rb_value value);
rb_status rb_ivar_set(rb_state *s, rb_value receiver, rb_value name, rb_value value);
rb_status rb_ivars_copy(rb_state *s, rb_header *destination, rb_table *source);
void rb_shape_release(rb_state *s, rb_shape *shape);
static inline rb_shape *rb_shape_by_id(const rb_state *s, uint16_t id) {
    if (!id) return NULL;
    uint32_t idx = (uint32_t)id - 1u;
    uint32_t chunk = idx / RB_SHAPE_CHUNK;
    if (chunk >= s->shape_chunk_count) return NULL;
    return &s->shape_chunks[chunk][idx % RB_SHAPE_CHUNK];
}
static inline uint32_t rb_shape_count(const rb_table *t) { return t->shape ? (uint32_t)t->shape->slot+1 : 0; }
static inline int rb_shape_fits(const rb_table *t, uint32_t slot) {
    assert(slot<=RB_INLINE_FIELDS);
    return t->h.bytes>=offsetof(rb_table,shaped_values)+(slot+1)*sizeof(rb_value);
}
_Static_assert(offsetof(rb_inline_object,extra)==offsetof(rb_table,shaped_values)+
               RB_SHAPE_FIELDS*sizeof(rb_value),"contiguous inline ivar slots");
static inline rb_value *rb_shape_slot(rb_table *t, uint32_t slot) {
    assert(rb_shape_fits(t,slot));
    if (RB_LIKELY(slot<RB_SHAPE_FIELDS)) return &t->shaped_values[slot];
    return &((rb_inline_object *)t)->extra[(size_t)slot-RB_SHAPE_FIELDS];
}
static inline rb_value rb_shape_key(const rb_shape *shape, uint32_t slot) {
    while (shape->slot!=slot) shape=shape->parent;
    return shape->name;
}
rb_class *rb_class_of(rb_state *s, rb_value value);
rb_class *rb_lookup_class(rb_state *s, rb_value receiver);
static RB_ALWAYS_INLINE rb_class *rb_fast_lookup_class(const rb_state *s, rb_value v) {
    if (RB_LIKELY(rb_is_heap(v))) {
        rb_header *h = (rb_header *)rb_heap_get(v);
        return RB_LIKELY(h->type != RB_T_CLASS) ? h->klass : rb_lookup_class((rb_state *)s, v);
    }
    if (rb_is_fixnum(v)) return (rb_class *)rb_heap_get(s->core[RB_CORE_INTEGER]);
    if (rb_is_flonum(v)) return (rb_class *)rb_heap_get(s->core[RB_CORE_FLOAT]);
    if (rb_is_symbol(v)) return (rb_class *)rb_heap_get(s->core[RB_CORE_SYMBOL]);
    return (rb_class *)rb_heap_get(s->core[v == RB_NIL ? RB_CORE_NIL_CLASS :
        (v == RB_TRUE ? RB_CORE_TRUE_CLASS : RB_CORE_FALSE_CLASS)]);
}
void rb_gc_remember_old(rb_state *s, rb_header *owner);
static RB_ALWAYS_INLINE void rb_gc_barrier_value_fast(rb_state *s, rb_header *owner, rb_value v) {
    if (RB_UNLIKELY(rb_is_heap(v) || rb_is_symbol(v))) {
        if (RB_UNLIKELY(rb_gc_marking(s) && owner->epoch == s->gc.epoch))
            rb_gc_shade_value(s, v);
        if (RB_UNLIKELY((owner->color & (RB_GEN_OLD | RB_GEN_REMEMBERED)) == RB_GEN_OLD)) {
            if (!rb_is_heap(v) || !(((rb_header *)rb_heap_get(v))->color & RB_GEN_OLD))
                rb_gc_remember_old(s, owner);
        }
    }
}
static RB_ALWAYS_INLINE void rb_gc_store_fast(rb_state *s, rb_header *owner, rb_value *slot, rb_value v) {
    *slot = v;
    rb_gc_barrier_value_fast(s, owner, v);
}
static RB_ALWAYS_INLINE void rb_gc_link_fast(rb_state *s, rb_header *owner, rb_header *child) {
    if (RB_UNLIKELY(child != NULL)) {
        if (RB_UNLIKELY(rb_gc_marking(s) && owner->epoch == s->gc.epoch && child->epoch != s->gc.epoch))
            rb_gc_shade(s, child);
        if (RB_UNLIKELY((owner->color & (RB_GEN_OLD | RB_GEN_REMEMBERED)) == RB_GEN_OLD &&
                        !(child->color & RB_GEN_OLD)))
            rb_gc_remember_old(s, owner);
    }
}
rb_method *rb_lookup(rb_class *klass, rb_value selector);
rb_ancestor *rb_ancestor_next(rb_ancestor *origin);
rb_ancestor *rb_own_origin(rb_class *klass);
rb_method *rb_lookup_chain(rb_ancestor **origin, rb_value selector);
rb_method *rb_method_body(rb_method *method, rb_ancestor **origin);
rb_method *rb_call_lookup(rb_state *s, rb_class *klass, const rb_request *request,
                         rb_method **entry, rb_ancestor **origin);
rb_method *rb_call_lookup_site(rb_state *s, rb_class *klass, const rb_request *request,
                              rb_method **entry, rb_ancestor **origin, const rb_frame *caller);
#if RB_CALL_CACHE_SIZE
static inline uint32_t rb_selector_index(rb_class *klass, rb_value selector, uint32_t flags) {
    uint32_t hash=rb_symbol_index(selector)*31u + klass->cache_id*17u + flags;
    return (hash^(hash>>16)) & (RB_CALL_CACHE_SIZE-1);
}
/* The second lookup of send/public_send runs from a builtin (no cref).
 * Probe the existing two-way selector cache without allocating a PIC per
 * site. The caller must have guarded the builtin itself and excluded sweep. */
static inline const rb_call_cache *rb_send_target(const rb_state *s, rb_class *klass,
        rb_value selector, uint32_t flags) {
    uint32_t index=rb_selector_index(klass,selector,flags);
    for (uint32_t way=0;way<=RB_CACHE_OTHER;++way) {
        const rb_call_cache *c=&s->call_cache[index^way];
        if (c->epoch==s->lookup_epoch && c->klass==klass && c->selector==selector &&
            c->call_flags==flags && !c->cref && !c->super_origin && c->body &&
            (flags!=RB_CALL_PUBLIC || !c->entry->visibility)) return c;
    }
    return NULL;
}
static inline uint32_t rb_site_index(const rb_code *code, uint32_t offset) {
    return (code->site_base+offset/sizeof(rb_site)) & (RB_CALL_CACHE_SIZE-1);
}
/* Keep the first receiver in the site's original pair. Only spread other
 * classes when the primary way already belongs to this send. Every hit
 * still checks the complete lookup key, even after an eviction or wrap. */
static inline uint32_t rb_receiver_index(const rb_state *s, const rb_code *code,
        uint32_t pc, uint32_t ordinal, const rb_class *klass) {
    uint32_t index=(code->site_base+ordinal) & (RB_CALL_CACHE_SIZE-1);
    const rb_call_cache *first=&s->call_cache[index];
    if (first->klass!=klass && first->epoch==s->lookup_epoch &&
        (first->call_flags & RB_CACHE_SITE) && first->code==code && first->pc==pc &&
        klass && klass!=(rb_class *)rb_heap_get(s->core[RB_CORE_INTEGER]))
        index=(index+klass->cache_id*17u) & (RB_CALL_CACHE_SIZE-1);
    return index;
}
/* The ordinary send guard probes both ways after excluding sweep. */
static inline const rb_call_cache *rb_call_site_probe(const rb_state *s, const rb_code *code,
        const rb_cref *cref, uint32_t pc, uint32_t ordinal, const rb_class *klass, uint32_t flags, rb_value selector) {
    uint32_t index=rb_receiver_index(s,code,pc,ordinal,klass), way;
    for (way=0;way<=RB_CACHE_OTHER;++way) {
        const rb_call_cache *c=&s->call_cache[index^way];
        if (c->epoch==s->lookup_epoch && c->call_flags==(flags|RB_CACHE_SITE) &&
            c->code==code && c->pc==pc && c->klass==klass &&
            c->selector==selector && c->cref==cref) return c;
    }
    return NULL;
}
static inline const rb_call_cache *rb_call_site_slot(const rb_state *s, const rb_frame *caller,
        uint32_t offset, const rb_class *klass, uint32_t flags, rb_value selector) {
    return rb_call_site_probe(s,caller->code,caller->cref,caller->pc-4,offset/sizeof(rb_site),
                              klass,flags,selector);
}
#endif
void rb_call_cache_clear(rb_state *s);
void rb_quick_epoch_bump(rb_state *s);
enum { RB_FAST_STR_KEY = 1u, RB_FAST_INT_KEY = 2u, RB_FAST_HASH_DEFAULT = 4u,
       RB_FAST_NIL_EQ = 8u, RB_FAST_INT_EQ = 16u, RB_FAST_BOOL_EQ = 32u, RB_FAST_INT_LT = 64u,
       RB_FAST_SYM_EQ = 128u, RB_FAST_NIL_PURE = 256u, RB_FAST_NIL_CMP = 512u,
       RB_FAST_INT_ADD = 1024u };
uint32_t rb_fast_flags_refresh(rb_state *s);
static RB_ALWAYS_INLINE uint32_t rb_fast_flags(rb_state *s) {
#if RB_FAST_FIXNUM
    if (RB_LIKELY(s->fast_epoch && s->fast_epoch == s->lookup_epoch)) return s->fast_flags;
    return rb_fast_flags_refresh(s);
#else
    (void)s;
    return 0;
#endif
}
enum { RB_CACHE_HIT, RB_CACHE_MISS, RB_CACHE_BYPASS, RB_CACHE_COLLISION,
       RB_CACHE_INVALIDATE, RB_CACHE_CLEAR, RB_CACHE_WRAP, RB_FAST_HIT, RB_FAST_MISS, RB_CACHE_EVENTS };
#ifdef RB_MEASURE_LOOKUP
void rb_measure_lookup(rb_state *s, unsigned event);
#define RB_CACHE_EVENT(s,event) rb_measure_lookup(s,event)
#else
#define RB_CACHE_EVENT(s,event) ((void)0)
#endif
rb_status rb_method_mutate(rb_state *s, rb_class *owner, rb_value name, rb_value old, unsigned id);
rb_step rb_private_request(rb_state *s, rb_value receiver, rb_value selector, uint32_t args, uint32_t argc, uint32_t destination);
rb_step rb_hash_callback(rb_state *s, rb_index frame, rb_value receiver, const char *name, rb_value argument, unsigned argc, unsigned stage);
rb_value rb_method_hook_name(rb_state *s, rb_class *owner, unsigned mutation);
rb_step rb_method_hook_call(rb_state *s, rb_class *owner, rb_value hook, uint32_t arg, uint32_t destination);
rb_step rb_dispatch_step(rb_state *s, rb_index frame, unsigned id);
rb_status rb_dispatch_init(rb_state *s);
rb_status rb_class_prepare(rb_state *s, rb_class *klass);
rb_status rb_singleton_class(rb_state *s, rb_value value, rb_class **out);
int rb_class_has(rb_class *klass, rb_class *module);
rb_status rb_objects_init(rb_state *s);
rb_step rb_object_step(rb_state *s, rb_index frame, unsigned id);
static inline void rb_sync_quick_epoch(rb_state *s) {
    s->active_quick_epoch = (!(s->flags & RB_STRESS) && s->gc.phase != RB_GC_SWEEP &&
        s->lookup_epoch != UINT64_MAX && s->next_identity <= UINT64_MAX - 512)
        ? s->lookup_epoch : UINT64_MAX;
}
void rb_lookup_changed(rb_state *s);
rb_cref *rb_new_cref(rb_state *,rb_class *,rb_cref *,unsigned);
rb_status rb_load_init(rb_state *);
rb_status rb_file_code(rb_state *,const char *,rb_code **);
rb_step rb_load_step(rb_state *,uint32_t,unsigned);
enum { RB_GEM_STARTUP = 1u, RB_GEM_REQUIRE = 2u };
typedef struct rb_gem_desc {
    const char *name;
    rb_extension_init init;
    const unsigned char *image;
    const size_t *image_size;
    uint32_t flags;
} rb_gem_desc;
extern const rb_gem_desc rb_builtin_gems[];
rb_status rb_gems_install(rb_state *s);
const rb_gem_desc *rb_gems_find(const rb_state *s, const char *name, size_t length);
rb_status rb_image_exec(rb_state *s, const unsigned char *bytes, size_t length);
rb_status rb_define_private(rb_state *, rb_class *, rb_value, unsigned);
rb_status rb_const_store(rb_state *, rb_class *, rb_value, rb_value);
/* Lexical lookup only. The VM handles absent names and autoload entries. */
rb_value rb_lookup_constant(rb_state *s, rb_cref *cref, rb_value name);
rb_status rb_namespace_new(rb_state *, rb_class *, rb_value, rb_class *, rb_class **);
rb_status rb_define(rb_state *s, rb_class *klass, rb_value name, rb_code *code, unsigned builtin);
enum rb_boot_group { RB_BOOT_EARLY, RB_BOOT_OBJECTS, RB_BOOT_DISPATCH, RB_BOOT_CORE, RB_BOOT_KEYS, RB_BOOT_HASH, RB_BOOT_ENUM };
rb_status rb_install_methods(rb_state *s, enum rb_boot_group group);
rb_status rb_constants_init(rb_state *s);
/* Bootstrap only: text must have static storage duration. */
rb_status rb_boot_constant(rb_state *s, unsigned id, const char *text, size_t length);
rb_status rb_push_code(rb_state *s, rb_code *code, rb_env *outer, rb_binding *binding,
                       rb_value self, rb_target home, uint32_t argc, uint32_t args,
                       uint32_t destination);
rb_status rb_start_call(rb_state *s);
rb_status rb_push_proc(rb_state *s, rb_proc *proc, uint32_t argc, uint32_t args, uint32_t destination);
rb_status rb_push_proc_blockarg(rb_state *s, rb_proc *proc, uint32_t args, uint32_t destination);
rb_status rb_push_code_keywords(rb_state *s, rb_code *code, rb_value self, uint32_t argc,
    uint32_t args, uint32_t destination, rb_value keywords);
rb_status rb_push_proc_keywords(rb_state *s, rb_proc *proc, uint32_t argc, uint32_t args,
    uint32_t destination, rb_value keywords);
uint32_t rb_keyword_count(rb_value keywords);
rb_status rb_keyword_bind(rb_state *s, uint32_t frame, const rb_parameters *params);
int rb_fast_push_proc(rb_state *s, rb_fiber *f, rb_proc *proc, uint32_t args,
                      uint32_t argc, uint32_t destination);
rb_frame *rb_fast_push_proc_call(rb_state *s, rb_frame *caller, rb_proc *proc,
                                 const rb_site *sp, uint32_t qa);
rb_frame *rb_quick_push_ruby_plain(rb_state *s, rb_frame *caller, const rb_site_ic *ic,
                                   const rb_site *sp, rb_value receiver, uint32_t qa);
rb_frame *rb_quick_push_ruby_blk(rb_state *s, rb_frame *caller, const rb_site_ic *ic,
                                 const rb_site *sp, rb_value receiver, uint32_t qa);
int rb_quick_push_new(rb_state *s, rb_fiber *f, const rb_site_ic *ic,
                      uint32_t args, uint32_t argc, uint32_t destination);
int rb_string_add_quick(rb_state *s, rb_value self, rb_value other, uint32_t flags, rb_value *out);
rb_frame *rb_fast_push_sblock(rb_state *s, rb_fiber *f, const rb_frame *caller,
                              uint32_t args, uint32_t argc, uint32_t destination);
rb_status rb_materialize_sblock(rb_state *s, rb_fiber *f, rb_value sblock,
                                rb_target break_home, rb_value *out);
rb_step rb_push_iter_block(rb_state *s, uint32_t frame, uint32_t args, uint32_t argc, uint32_t destination);
int rb_fast_push_method(rb_state *s, rb_method *method, rb_ancestor *origin,
                        rb_value receiver, rb_value block, uint32_t flags,
                        uint32_t args, uint32_t argc, uint32_t destination);
int rb_fast_push_kw(rb_state *s, rb_fiber *f, rb_code *code, rb_env *env, rb_cref *cref,
                    rb_method *method, rb_ancestor *origin, rb_value self, uint32_t flags,
                    uint32_t args, uint32_t argc, rb_value kw_val, uint32_t destination,
                    int extra_id, int is_lambda);
#if RB_CALL_CACHE_SIZE && RB_FAST_FIXNUM
int rb_fast_construct(rb_state *s, rb_fiber *f, rb_value receiver,
                      uint32_t args, uint32_t argc, rb_value kw_val, uint32_t destination);
static inline int rb_core_iter_id(unsigned id) {
    return id==B_EACH || id==B_ARRAY_MAP || id==B_TIMES || id==B_RANGE_EACH ||
           (id>=B_HASH_EACH && id<=B_HASH_EACH_VALUE);
}
int rb_fast_core_iter(rb_state *s, rb_fiber *f, const rb_frame *caller,
                      rb_method *body, rb_ancestor *origin, rb_value receiver,
                      uint32_t args, uint32_t argc, uint32_t flags, uint32_t destination);
#endif
int rb_fast_send_site(rb_state *s, const rb_frame *caller, uint32_t ordinal,
                      rb_value receiver, uint32_t args, uint32_t destination);
#if RB_THREADED_DISPATCH && RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE && !defined(RB_MEASURE_LOOKUP)
void rb_quicken_cold_send(rb_state *s, const rb_frame *caller, rb_class *klass,
                          rb_method *body, rb_ancestor *origin, rb_value receiver);
#endif
rb_status rb_parameters_read(rb_state *s, rb_code *code, rb_parameters *out);
uint32_t rb_decompose_header(const rb_code *code); /* checked body PC, or zero */
static inline uint32_t rb_local_index(const rb_code *c,rb_value name,uint32_t start) {
    while (start<c->local_count && c->local_names[start]!=name) ++start;
    return start;
}
rb_parameter rb_parameter_at(rb_code *code, uint32_t index);
void rb_block_parameter(rb_state *s, uint32_t frame, rb_value block);
/* push_code alone passes its validated summary for this frame's unchanged code.
 * Scalars survive reserve/allocation; preparation has no Ruby callbacks or poll. */
rb_status rb_assign_arguments(rb_state *s, uint32_t frame, uint32_t args, uint32_t argc,
                              const rb_parameters *params);
rb_status rb_argument_window(rb_state *s, uint32_t frame, rb_value array, uint32_t *base, uint32_t *argc);
rb_step rb_argument_step(rb_state *s, uint32_t frame, unsigned op, uint32_t a, uint32_t b, uint32_t c);
rb_status rb_proc_arity(rb_state *s, rb_proc *proc, int64_t *out);
rb_step rb_proc_step(rb_state *s, uint32_t frame, unsigned id);
rb_status rb_fibers_init(rb_state *s);
rb_step rb_fiber_builtin(rb_state *s, rb_index frame, unsigned builtin);
rb_value rb_fiber_new(rb_state *s, rb_value entry);
rb_step rb_fiber_yield_values(rb_state *s, uint32_t base, uint32_t argc, uint32_t slot, int array);
/* Called with the exhausted child current; resumes its resumer and returns
 * DISPATCH or TRANSFER. Value is rooted by the caller until the handoff. */
rb_step rb_fiber_complete(rb_state *s, rb_value value, rb_status status);
rb_status rb_run(rb_state *s, uint32_t boundary, rb_value *out);
rb_status rb_bind_value(rb_state *s, uint32_t frame, rb_value *out);
rb_status rb_capture_environment(rb_state *s, uint32_t frame);
rb_value rb_integer_add(rb_state *s, rb_value left, rb_value right, int subtract);
rb_value rb_integer_order(rb_value left, rb_value right);
rb_value rb_integer_literal(rb_state *s, uint64_t magnitude, int negative);
enum { N_ADD, N_SUB, N_MUL, N_QUO, N_DIV, N_MOD, N_MODULO, N_DIVMOD, N_REMAINDER };
/* Numeric scratch results at base+argc+2/+3; partial limbs stay rooted there. */
rb_status rb_integer_calculate(rb_state *s,rb_index frame,unsigned op,rb_value left,rb_value right,int *done);
rb_status rb_integer_bits(rb_state *s,uint32_t frame,unsigned id,rb_value *out);
rb_value rb_float_new(rb_state *s, uint64_t bits);
int rb_float_bits(rb_value value, uint64_t *bits);
int rb_number_double(rb_value value, double *out);
rb_value rb_float_integer(rb_state *s, uint64_t bits);
int rb_decimal_bits(const char *text, size_t length, uint64_t *bits);
uint64_t rb_float_floor_bits(uint64_t bits);
uint64_t rb_float_remainder_bits(uint64_t left, uint64_t right);
rb_status rb_compile_text(rb_state *s, rb_value source, rb_binding *binding, rb_code **out);
rb_status rb_compile_named(rb_state *s,rb_value source,rb_binding *binding,rb_value filename,int64_t first_line,rb_code **out);
rb_status rb_compile_diagnostic(rb_state *s,rb_value source,rb_binding *binding,rb_value filename,
                                int64_t first_line,rb_code **out,size_t *error_offset);

static inline rb_header *rb_header_of(rb_value v) { return (rb_header *)rb_heap_get(v); }
static inline int rb_type(rb_value v, unsigned type) {
    return rb_is_heap(v) && rb_header_of(v)->type == type;
}
static inline void rb_publish(rb_state *s, rb_header *h) {
    if (rb_gc_marking(s) && h) rb_gc_shade(s, h);
}
/* Only plain indexed registers of the current Fiber use deferred publication.
 * Remark shades eagerly so register writes cannot restart its pending scans. */
static inline void rb_register_store(rb_state *s, rb_fiber *f, rb_index slot, rb_value value) {
    assert(f == s->current && slot < f->value_count);
    f->values[slot] = value;
    if (!rb_gc_marking(s) || !(rb_is_heap(value) || rb_is_symbol(value))) return;
    if (s->gc.phase == RB_GC_REMARK) {
        rb_gc_shade_value(s, value);
    } else if (f->h.epoch == s->gc.epoch && !(f->h.flags & (RB_GC_QUEUED|(unsigned)RB_FIBER_REMEMBERED))) {
        if (rb_is_heap(value) && rb_header_of(value)->epoch == s->gc.epoch) return;
        f->h.flags |= RB_FIBER_REMEMBERED;
        f->remembered_next = s->gc.remembered;
        s->gc.remembered = f;
    }
}
static inline int rb_direct_local(const rb_frame *r) {
    return (r->flags & RB_F_LAZY_ENV) || !r->env || !r->env->cells;
}
static inline uint32_t rb_sblock_arity(const rb_fiber *f, rb_value sblock) {
    const rb_frame *owner = &f->frames[rb_sblock_frame(sblock)];
    const rb_code *bcode = (const rb_code *)rb_header_of(owner->code->constants[rb_sblock_const(sblock)]);
    return (bcode->flags & 0xffffu) - ((bcode->flags & C_ARGMAP) != 0);
}
/* A callee can close the caller's locals by capturing a Binding. Resolve
 * the destination against the surviving caller at publication time. */
static inline void rb_call_store(rb_state *s,rb_fiber *f,uint32_t dst,rb_value value) {
    rb_frame *r=f->frame_count ? &f->frames[f->frame_count-1] : NULL;
    if (RB_LIKELY(r && rb_direct_local(r)))
        rb_register_store(s,f,dst,value);
    else if (r && r->code && dst-r->base<r->code->local_count)
        rb_local_set(s,f->frame_count-1,dst-r->base,value);
    else rb_root_store(s,&f->values[dst],value);
}
static inline void rb_request_clear(rb_state *s) {
    rb_request *q=&s->current->request;
    q->receiver=q->selector=q->block=RB_NIL; q->keywords=RB_UNDEF;
    q->argc=0; q->lookup_origin=NULL;
}
#endif
