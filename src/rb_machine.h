#ifndef RB_MACHINE_H
#define RB_MACHINE_H

#include "rb_value.h"
#include "../include/ruby_core.h"

#ifndef RB_ENABLE_JIT
#define RB_ENABLE_JIT 0
#endif

typedef struct rb_state rb_state;
typedef struct rb_header rb_header;
typedef struct rb_class rb_class;
typedef struct rb_fiber rb_fiber;
typedef struct rb_code rb_code;
typedef struct rb_env rb_env;
typedef struct rb_upvalue rb_upvalue;
typedef struct rb_cref rb_cref;
typedef struct rb_method rb_method;
typedef struct rb_table rb_table;
typedef struct rb_shape rb_shape;
typedef struct rb_ancestor rb_ancestor;
typedef struct rb_thread rb_thread;
typedef struct rb_gvl rb_gvl;

typedef uint32_t rb_index;
#define RB_NO_INDEX UINT32_MAX
#define RB_NO_ID UINT64_C(0)

/* Ruby identities use serials, never reusable stack indices. */
typedef struct rb_target { uint64_t fiber, invocation; } rb_target;

typedef enum rb_step {
    RB_STEP_DISPATCH, RB_STEP_CALL, RB_STEP_TRANSFER, RB_STEP_SWITCH, RB_STEP_EXIT, RB_STEP_SEND
} rb_step;
typedef enum rb_transfer_kind {
    RB_X_NONE, RB_X_RETURN, RB_X_BREAK, RB_X_NEXT, RB_X_REDO,
    RB_X_RETRY, RB_X_RAISE, RB_X_THROW, RB_X_FATAL,
    RB_X_LOOP_BREAK, RB_X_LOOP_NEXT, RB_X_LOOP_REDO, RB_X_LOOP_RESCUE_NEXT, RB_X_METHOD_RETURN
} rb_transfer_kind;
typedef struct rb_transfer {
    rb_target target;
    rb_value value;
    uint32_t kind, origin_pc;
} rb_transfer;

enum rb_object_type {
    RB_T_OBJECT, RB_T_CLASS, RB_T_MODULE, RB_T_FLOAT, RB_T_BIGINT,
    RB_T_STRING, RB_T_ARRAY, RB_T_TABLE, RB_T_HASH, RB_T_NAME,
    RB_T_CODE, RB_T_CREF, RB_T_METHOD, RB_T_ENV, RB_T_UPVALUE,
    RB_T_PROC, RB_T_BINDING, RB_T_FIBER, RB_T_ENUMERATOR, RB_T_EXCEPTION, RB_T_ANCESTOR, RB_T_RANGE, RB_T_DATA, RB_T_AUTOLOAD, RB_T_THREAD, RB_T_COUNT
};
enum {
    RB_GRAY = 1, RB_BLACK = 2, RB_GC_COLOR_MASK = 3u,
    RB_GEN_OLD = 4u, RB_GEN_AGE1 = 8u, RB_GEN_REMEMBERED = 16u,
    RB_GC_QUEUED = 1u, RB_OBJ_FROZEN = 2u, RB_GC_FAST_FREE = 128u
};
struct rb_header {
    rb_header *alloc_next; /* Allocation/sweep chain; not a language edge. */
    rb_header *gc_next;    /* Intrusive gray queue; not a language edge. */
    rb_class *klass;       /* Strong; singleton class when present. */
    rb_table *ivars;       /* Strong, lazy; NULL on internal records. */
    uint32_t bytes;        /* Size of this allocation, excluding owned buffers. */
    uint8_t type, color, epoch, flags;
};

typedef struct rb_autoload {
    rb_header h;
    rb_value owner, name, path;
} rb_autoload;
typedef struct rb_data {
    rb_header h;
    const rb_data_type *type;
    void *payload;
    rb_value reference;
} rb_data;
typedef struct rb_float { rb_header h; uint64_t bits; } rb_float;
typedef struct rb_range { rb_header h; rb_value first,last; uint32_t exclusive,initialized; } rb_range;
typedef struct rb_bigint {
    rb_header h;
    uint32_t *limbs; /* Little-endian base 2^32 magnitude. */
    uint32_t length, capacity;
    int32_t sign;
    uint32_t reserved;
} rb_bigint;
typedef struct rb_string {
    rb_header h;
    unsigned char *bytes;
    uint32_t length, capacity;
    uint16_t encoding, flags;
    uint32_t cached_hash;
} rb_string;
_Static_assert(sizeof(rb_string) == 64, "string object layout");
enum rb_encoding_id { RB_ENC_BINARY, RB_ENC_US_ASCII, RB_ENC_UTF8 };
enum rb_string_flags {
    RB_STR_VALID_UNKNOWN = 0u, RB_STR_VALID = 1u, RB_STR_INVALID = 2u,
    RB_STR_STATIC_BYTES = 4u, RB_STR_EMBEDDED = 8u, RB_STR_INTERNED = 16u,
    RB_STR_TEMPORARY = 32u, RB_STR_HASHED = 64u
};
typedef struct rb_fstring {
    rb_string text;
    uint64_t hash;
    struct rb_fstring *next, **prev; /* Weak bucket links, never traced. */
} rb_fstring;
typedef struct rb_array {
    rb_header h;
    rb_value *items;
    uint32_t length, capacity;
    uint64_t mutation;
} rb_array;
typedef struct rb_entry {
    rb_value key, value;
    uint64_t hash;
    uint32_t next, state;
} rb_entry;
typedef struct rb_name_pair { rb_value key, value; } rb_name_pair;
/* Set at creation. Name pairs, shaped objects and Hash tables have
 * distinct storage and destruction rules. */
enum { RB_TABLE_HASH=0, RB_TABLE_PAIRS=4u, RB_TABLE_SHAPED=8u }; /* private table header flags */
enum { RB_HASH_INLINE=2 }; /* First ordered entries and bucket tails live after rb_table. */
enum {
    RB_SHAPE_FIELDS = 4, RB_INLINE_FIELDS = 14,
    RB_SHAPE_CHUNK = 64, RB_SHAPE_CHUNKS = 64,
    RB_SHAPE_LIMIT = RB_SHAPE_CHUNK * RB_SHAPE_CHUNKS
};
enum { RB_SHAPE_JIT_USED = 1u, RB_SHAPE_OLD_NAMES = 2u };
struct rb_shape {
    rb_shape *parent;
    rb_value name;
    uint64_t references; /* Owners and child shapes; zero means reusable. */
    uint16_t id;         /* 1-based stable index across s->shape_chunks[]. */
    uint16_t child_hint; /* 1-based id for last child transition. */
    uint8_t slot;
    uint8_t mark_epoch;  /* Reset on cycle start; skips redundant Symbol shading. */
    uint8_t flags;       /* RB_SHAPE_JIT_USED etc. */
    uint8_t reserved;
};
_Static_assert(sizeof(rb_shape) == 32, "shape descriptor layout");
struct rb_table {
    rb_header h;
    union {
        struct {
            union {
                rb_entry *entries;    /* Hash: append-order entries with cached hashes. */
                rb_name_pair *pairs;  /* Names: RB_UNDEF key and value mark a vacancy. */
            };
            uint32_t *buckets; /* Last entry of each ordered ring, or RB_NO_INDEX. */
            uint32_t used, capacity, bucket_count, live;
            uint64_t mutation;
        };
        struct {
            rb_shape *shape;
            rb_value shaped_values[RB_SHAPE_FIELDS];
        };
    };
};
/* Only a constructor with more than four distinct writes reserves a tail.
 * Standalone tables and small instances retain the original layout. */
typedef struct rb_inline_object {
    rb_table table;
    rb_value extra[];
} rb_inline_object;
enum { RB_HASH_SMALL = 2 };
typedef struct rb_hash {
    rb_header h;
    rb_table *table;
    rb_value default_value, default_proc;
    uint32_t iterators;
    uint16_t flags, small_len;
    rb_name_pair small[RB_HASH_SMALL];
} rb_hash;
enum { RB_HASH_IDENTITY = 1u };
typedef struct rb_exception {
    rb_header h;
    rb_value message, backtrace, cause, result; /* StopIteration result or private KeyError [receiver,key]. */
} rb_exception;
enum { RB_EXC_THREAD_KILL = 16u }; /* Private Exception header flag: uncatchable kill unwind. */
/* Learned by the ordinary allocator. The superclass chain is immutable. */
enum { RB_PLAIN_INSTANCES = 1u, RB_CLASS_SINGLETON_LEAF = 2u, RB_CLASS_CACHED = 4u };
struct rb_class {
    rb_header h;
    rb_class *superclass;
    rb_table *methods, *constants;
    rb_ancestor *lookup_head;
    rb_value attached;  /* Singleton attachment, otherwise nil. */
    rb_value name;      /* Full constant-path String when named, otherwise nil. */
    uint32_t flags, cache_id;
};
struct rb_ancestor {
    rb_header h;
    rb_class *module;
    rb_ancestor *next; /* Stable lookup occurrence, retained by running frames. */
    rb_class *host; /* Owner of this local chain; superclass tail is read live. */
    rb_ancestor *source; /* Imported occurrence provenance, not a lookup edge. */
    uint32_t flags, reserved;
};

/* Weak intern index. The NAME object is marked by live immediate Symbols. */
typedef struct rb_symbol_entry {
    rb_header *name;
    uint32_t generation;
    union {
        uint32_t next_free; /* Vacant entry only. */
        uint32_t pair_slot; /* Live entry, always check the key in the target table. */
    };
} rb_symbol_entry;
typedef struct rb_name { rb_header h; uint32_t length, hash; unsigned char bytes[]; } rb_name;

struct rb_cref {
    rb_header h;
    rb_cref *outer;
    rb_class *scope;
    rb_value refinements; /* nil until activated; part of lookup context now. */
    uint32_t default_visibility, flags;
};
typedef struct rb_handler {
    /* Exception: restart/ensure/rescue. Loop: condition/body/normal leave. */
    uint32_t start_pc, end_pc, entry_pc, next;
    /* Exception-save slot, or loop result slot (never an exception scope). */
    uint32_t kind, transfer_mask, value_slot, resume_pc;
} rb_handler;
/* C_ARGMAP records, indexed by code.argmap_offset; four target-sized words. */
typedef struct rb_parameter { uint32_t local, kind, default_pc, flags; } rb_parameter; /* PC only for decomposing defaults */
/* SEND: {op,destination,receiver,site_offset}. YIELD uses operand B for
 * site_offset; its rb_site carries RB_META_YIELD and an ignored selector. */
typedef struct rb_site { uint32_t selector, args, argc, flags; } rb_site;
typedef struct rb_site_ic {
    union {
        struct {
            rb_class *klass;
            rb_method *body;
            rb_ancestor *origin;
            rb_code *target;
        };
        struct {
            uint64_t mod_magic;
            rb_value mod_rhs;
            uint32_t mod_div;
            uint32_t mod_arg;
            uint64_t mod_pad;
        };
    };
} rb_site_ic;
_Static_assert(sizeof(rb_parameter)==16 && offsetof(rb_parameter,flags)==12,"parameter metadata layout");
_Static_assert(sizeof(rb_site_ic)==32,"per-site IC layout");
struct rb_code {
    rb_header h;
    uint32_t *words; /* Builder quads or sealed 32-bit instruction slots and WIDE tail. */
    rb_value *constants, *local_names;
    rb_handler *handlers;
    unsigned char *metadata; /* Source/line/argument maps, indexed by offsets. */
    rb_cref *cref;
    uint32_t word_count, constant_count, local_count, register_count; /* word_count/PCs stay logical. */
    uint32_t handler_count, metadata_bytes, argmap_offset, linemap_offset;
    uint32_t unwind_reserve, flags;
    uint32_t site_base; /* Placement only. Never serialized or used as identity. */
    /* Derived from compact bytecode, never serialized. Up to 32 loads,
     * an optional SELF in slot 0..255 and a leaf of at most six words. */
    uint32_t seed_count:6, seed_start:2, seed_self:9, leaf_insns:3, instance_bytes:12;
    uint64_t quick_epoch; /* Lookup epoch authorizing zero-weak-pointer quickened tags. */
    uint64_t ic_epoch; /* Sweep+lookup epoch authorizing weak ics[] entries. */
    rb_site_ic *ics; /* Lazy weak per-site IC table, valid only under ic_epoch. */
    /* Compact sites have an 8-bit ordinal. Keep the JIT hints in the
     * remaining bits, without growing a code object or a site's IC. */
    uint32_t ic_count:9, jit_slot:11, jit_rejected:12;
    uint16_t simple_arity;
    uint8_t seed_pc, jit_hits; /* Simple entry PC and saturating body warmup. */
    uint32_t *orig_words; /* Snapshot of compact directory words prior to quickening. */
    rb_value *init_regs; /* Pre-seeded register template for simple entry. */
};
_Static_assert(sizeof(rb_inline_object) + (RB_INLINE_FIELDS - RB_SHAPE_FIELDS) * sizeof(rb_value)
               < (1u << 12), "inline instance size fits code hint");
struct rb_method {
    rb_header h;
    rb_code *code;         /* NULL for builtin; old descriptors stay immutable. */
    rb_class *owner;
    rb_value selector;
    rb_ancestor *alias_origin; /* Stable source occurrence for an aliased body. */
    uint32_t builtin_id, visibility, flags, reserved;
};

enum { RB_UV_OPEN, RB_UV_CLOSED };
struct rb_upvalue {
    rb_header h;
    rb_fiber *owner;       /* Strong only while OPEN. */
    rb_upvalue *open_next;
    rb_value closed;
    uint64_t invocation;
    uint32_t slot, state;
};
struct rb_env {
    rb_header h;
    rb_env *outer;
    rb_code *code;
    rb_upvalue **cells;    /* nlocal entries; NULL cell means direct stack local. */
    rb_method *method;     /* Lexical super context, retained by escaped closures. */
    rb_ancestor *lookup_origin;
    uint32_t nlocal, flags; /* RB_F_LAMBDA also marks captured eval context. */
};
typedef struct rb_proc {
    rb_header h;
    rb_code *code;
    rb_env *env;
    rb_cref *cref;
    rb_value self, block; /* Captured lexical self and implicit block for yield. */
    rb_target return_home, break_home;
    uint32_t flags, arity; /* RB_PROC_LAMBDA; arity word reserved (metadata is authoritative). */
} rb_proc;
typedef struct rb_binding {
    rb_header h;
    rb_env *env;
    rb_cref *cref;
    rb_table *dynamic_locals; /* Symbol -> closed UPVALUE object. */
    rb_value self, block;
    rb_target return_home, break_home;
    uint64_t names_version;
} rb_binding;

enum rb_frame_flags {
    RB_F_BYTECODE = 1u, RB_F_BUILTIN = 2u, RB_F_ENSURE = 4u,
    RB_F_LAMBDA = 8u, RB_F_API_BOUNDARY = 16u, RB_F_RESCUE = 32u, RB_F_HASH_ITERATION = 64u,
    RB_F_LAZY_ENV = 128u, /* Frame borrows the lexical outer until own materialization. */
    RB_F_CONSTRUCT = 256u, /* On successful initialize, return the allocated self. */
    RB_F_CONVERT_PROC = 512u, /* Last OP_ARG_CONVERT called to_proc; nil result is invalid. */
    RB_F_LIVE_OUTER = 1024u, /* Depth-1 outer locals live directly on f->frames[outer_frame]. */
    RB_F_FAST_EXIT = 2048u, /* Simple sealed frame: no handlers, lazy env, dst < base. */
    RB_F_FAST_RETURN = 4096u /* Sealed packed bytecode, lazy env, aligned PC, cref == code->cref. */
};
typedef struct rb_frame {
    uint64_t invocation;
    rb_code *code;
    rb_env *env;
    rb_cref *cref;
    rb_method *method;
    rb_ancestor *lookup_origin;
    rb_value self, block, keywords; /* RB_UNDEF distinguishes absent keywords. */
    uint32_t base, nslot, pc, previous;
    uint32_t destination, arg_base, argc, flags;
    rb_target return_home, break_home;
    uint32_t handler, continuation;
    union { uint32_t call_flags, outer_frame; };
    uint32_t unwind_base;
} rb_frame;

enum rb_cont_kind { RB_C_ITERATE, RB_C_HASH, RB_C_ENSURE, RB_C_EVAL, RB_C_HOST };
typedef struct rb_cont {
    uint16_t kind, stage;
    uint32_t flags;
    uint32_t owner_frame, root_base, root_count, child_destination;
    uint64_t cursor, limit;
    rb_transfer pending; /* Saved transfer while ensure/rescue helper executes. */
} rb_cont;
enum rb_native_effect {
    RB_E_ALLOCATE = 1u, RB_E_CALL_RUBY = 2u, RB_E_RAISE = 4u,
    RB_E_SUSPEND = 8u, RB_E_CALLER_CONTEXT = 16u
};
typedef struct rb_leaf_args { uint32_t argc, flags; } rb_leaf_args;
/* A leaf borrows argv only until return. No poll, reentry or stack growth.
 * 1 commits *out, 0 declines before mutation, -1 reports a published OOM.
 * The resolved ID lets aliases and related operations share a handler. */
typedef int (*rb_leaf_fn)(rb_state *s, unsigned id, rb_value self, const rb_value *argv,
                          rb_leaf_args call, rb_value *out, uint32_t *effects);
typedef struct rb_builtin_desc {
    rb_step (*step)(rb_state *, rb_index);
    uint32_t effects, minimum_args, maximum_args, flags;
} rb_builtin_desc;
typedef struct rb_request {
    rb_value receiver, selector, block, keywords;
    uint32_t args_base, argc, destination, call_flags;
    rb_target caller;
    rb_ancestor *lookup_origin; /* Starting occurrence for a super request. */
} rb_request;

/* Weak, state-local dispatch observations. No entry is read or populated during
 * sweep; all entries are cleared before the first object can be freed. */
#ifndef RB_FAST_FIXNUM
#define RB_FAST_FIXNUM 1
#endif
_Static_assert(RB_FAST_FIXNUM==0 || RB_FAST_FIXNUM==1,"Fixnum invocation candidate switch");
#ifndef RB_CALL_CACHE_SIZE
#define RB_CALL_CACHE_SIZE 256
#endif
_Static_assert(RB_CALL_CACHE_SIZE==0 || (RB_CALL_CACHE_SIZE & (RB_CALL_CACHE_SIZE-1))==0,
               "call cache capacity must be zero or a power of two");
enum { RB_LOOKUP_FOUND=1, RB_LOOKUP_ABSENT, RB_LOOKUP_UNDEF, RB_LOOKUP_UNRESOLVED };
enum { RB_SITE_FLAG_BIT=31, RB_CACHE_OTHER=RB_CALL_CACHE_SIZE>1 };
#define RB_CACHE_SITE (UINT32_C(1)<<RB_SITE_FLAG_BIT)
typedef struct rb_call_cache {
    uint64_t epoch;
    rb_class *klass;
    union { rb_ancestor *super_origin; const rb_code *code; };
    rb_cref *cref;
    uint32_t call_flags;
    union { uint32_t kind, pc; };
    rb_method *body, *entry;
    rb_ancestor *origin;
    rb_value selector;
} rb_call_cache;

enum { RB_CONST_CACHE_SIZE = 64, RB_INIT_CACHE_SIZE = 16, RB_IVAR_CACHE_SIZE = 128 };
typedef struct rb_const_cache {
    uint64_t epoch;
    rb_cref *cref;
    rb_value name, value;
} rb_const_cache;
typedef struct rb_init_cache {
    uint64_t epoch;
    rb_class *klass;
    rb_method *method;
    rb_ancestor *origin;
} rb_init_cache;
typedef struct rb_ivar_cache {
    const rb_shape *shape;
    rb_value name;
    uint64_t epoch;
    uint32_t slot, reserved;
} rb_ivar_cache;
typedef struct rb_ivar_set_cache {
    rb_shape *old_shape, *new_shape;
    rb_value name;
    uint64_t epoch;
    uint32_t slot, reserved;
} rb_ivar_set_cache;

enum rb_fiber_status { RB_FIBER_NEW, RB_FIBER_RUNNING, RB_FIBER_SUSPENDED, RB_FIBER_DEAD };
enum { RB_FIBER_REMEMBERED = 4u }; /* Private Fiber header flag. */
struct rb_fiber {
    rb_header h;
    rb_value *values;
    rb_frame *frames;
    rb_cont *continuations;
    rb_upvalue *open_upvalues;
    rb_fiber *resumer;
    rb_value exception, entry_proc, storage, handled_exception;
    rb_transfer transfer;
    rb_request request;
    uint64_t identity;
    uint32_t value_count, value_capacity, frame_count, frame_capacity;
    uint32_t cont_count, cont_capacity, resumer_destination, status;
    uint32_t owner_thread, flags;
    rb_fiber *remembered_next; /* Collector worklist link. */
};
typedef struct rb_enumerator {
    rb_header h;
    rb_fiber *producer;
    rb_value receiver, method, arguments, feed, peek, result, size_proc;
    uint32_t flags, reserved;
} rb_enumerator;

/* Scope records may live in host C frames; the GC sees only state-owned roots. */
typedef struct rb_root_slot { rb_value value; uint64_t serial; } rb_root_slot;

enum rb_gc_phase { RB_GC_IDLE, RB_GC_SWEEP, RB_GC_ROOTS, RB_GC_MARK, RB_GC_REMARK };
/* Work counters describe scanner steps, not elapsed pause bounds. Allocator
 * latency and work performed by the mutator/barriers are outside these units. */
typedef struct rb_gc_metrics {
    uint64_t steps, units, roots, edges, sweep, recovery, transitions;
    uint32_t last_step, max_step;
} rb_gc_metrics;
typedef struct rb_gc {
    rb_header *objects, *old, *unswept, *unswept_old, *gray, *active, *recovery_cursor;
    rb_fiber *remembered;
    rb_header **rem_old;
    uint32_t rem_count, rem_cap;
    uint64_t scan_cursor, root_cursor, debt, allocated_bytes, threshold;
    uint64_t old_bytes, major_threshold, minor_collections, major_collections;
    uint32_t phase, young_meta;
    uint8_t epoch, overflow, recovery, force_major, rem_overflow, shape_mark_epoch;
    rb_gc_metrics metrics;
} rb_gc;
typedef void *(*rb_alloc_fn)(void *context, void *old, size_t old_bytes, size_t new_bytes);
enum rb_core_id {
    RB_CORE_BASIC_OBJECT, RB_CORE_OBJECT, RB_CORE_MODULE, RB_CORE_CLASS,
    RB_CORE_NIL_CLASS, RB_CORE_TRUE_CLASS, RB_CORE_FALSE_CLASS, RB_CORE_INTEGER,
    RB_CORE_FLOAT, RB_CORE_SYMBOL, RB_CORE_STRING, RB_CORE_ARRAY, RB_CORE_HASH,
    RB_CORE_FIBER, RB_CORE_ENUMERATOR, RB_CORE_ENUMERABLE, RB_CORE_COMPARABLE, RB_CORE_PROC, RB_CORE_BINDING,
    RB_CORE_EXCEPTION, RB_CORE_STANDARD_ERROR, RB_CORE_NO_MEMORY_ERROR,
    RB_CORE_LOCAL_JUMP_ERROR, RB_CORE_FIBER_ERROR, RB_CORE_TYPE_ERROR,
    RB_CORE_ARGUMENT_ERROR, RB_CORE_NAME_ERROR, RB_CORE_NO_METHOD_ERROR,
    RB_CORE_RANGE_ERROR, RB_CORE_SYNTAX_ERROR, RB_CORE_STOP_ITERATION,
    RB_CORE_RUNTIME_ERROR, RB_CORE_ENCODING_ERROR, RB_CORE_INDEX_ERROR, RB_CORE_FLOAT_DOMAIN_ERROR,
    RB_CORE_ZERO_DIVISION_ERROR, RB_CORE_KEY_ERROR, RB_CORE_FROZEN_ERROR, RB_CORE_LOAD_ERROR, RB_CORE_SCRIPT_ERROR,
    RB_CORE_RANGE, RB_CORE_TOP_SELF, RB_CORE_OOM, RB_CORE_HASH_STORE,
     RB_CORE_ENUM_DRIVER, RB_CORE_ENUM_SINK, RB_CORE_ENUM_RESUME, RB_CORE_HASH_PROBE, RB_CORE_HASH_MERGE, RB_CORE_RANGE_SIZE, RB_CORE_MISSING_DRIVER,
      RB_CORE_CHECK_SPLAT, RB_CORE_HASH_SELECTOR, RB_CORE_EQL_SELECTOR,
      RB_CORE_DEFAULT_SELECTOR, RB_CORE_EQ_SELECTOR, RB_CORE_CASE_EQ_SELECTOR,
      RB_CORE_LT_SELECTOR, RB_CORE_PLUS_SELECTOR, RB_CORE_INITIALIZE_SELECTOR, RB_CORE_RESPOND_MISSING_SELECTOR,
      RB_CORE_TO_STR_SELECTOR, RB_CORE_TO_HASH_SELECTOR, RB_CORE_TO_ARY_SELECTOR,
      RB_CORE_LOAD_PATH, RB_CORE_FEATURES, RB_CORE_GLOBALS, RB_CORE_AUTOLOAD_DRIVER, RB_CORE_COUNT
};
struct rb_state {
    rb_alloc_fn allocator;
    void *allocator_context;
    rb_gc gc;
    rb_fiber *current, *main_fiber;
    rb_value core[RB_CORE_COUNT]; /* Classes, top-level objects, emergency OOM. */
    rb_value pending_error, handoff;
    rb_root_slot *roots;
    rb_symbol_entry *symbols;
    uint64_t next_identity, next_handle_serial, scope_token, next_scope_token;
    uint64_t lookup_epoch, root_version;
    uint32_t root_count, root_capacity, scope_depth, api_depth;
    uint32_t symbol_count, symbol_capacity, free_symbol, flags;
    size_t heap_limit, peak_bytes;
    uint64_t collections, instructions, stack_growths;
    struct rb_native_entry *natives;
    rb_shape *shape_chunks[RB_SHAPE_CHUNKS]; /* Lazy fixed chunks; pointers stay stable. */
    uint32_t native_count, native_capacity;
#if RB_CALL_CACHE_SIZE
    rb_call_cache call_cache[RB_CALL_CACHE_SIZE];
    rb_const_cache const_cache[RB_CONST_CACHE_SIZE];
    rb_init_cache init_cache[RB_INIT_CACHE_SIZE];
    uint8_t cache_victim[(RB_CALL_CACHE_SIZE+15)/16]; /* One bit per pair. */
#endif
    uint64_t fast_epoch;
    uint32_t fast_flags, next_site, next_class_id; /* Wrapping placement counters. */
#if RB_CALL_CACHE_SIZE && RB_FAST_FIXNUM
    uint8_t fixnum_op[RB_CALL_CACHE_SIZE]; /* Valid only with the matching weak entry. */
#endif
    rb_fstring **fstrings;
    uint32_t fstring_count, fstring_capacity;
    uint64_t shape_epoch, quick_epoch, active_quick_epoch;
    rb_ivar_cache ivar_cache[RB_IVAR_CACHE_SIZE];
    rb_ivar_set_cache ivar_set_cache[RB_IVAR_CACHE_SIZE];
    void *pools[8];
    struct rb_slab *slabs;
    uint16_t shape_chunk_count, root_shape_hint;
    uint8_t fast_alloc;
#if RB_ENABLE_JIT
    uint8_t jit_enabled, jit_mode;
    uint32_t jit_limit;
    struct rb_jit_profile *jit;
    struct rb_jit_site *jit_trace; /* Weak site in the current native cache. */
#endif
    uint16_t shape_trans_cache[256]; /* Weak (parent, name) -> shape id transition cache. */
    const struct rb_gem_desc *gem_table; /* Optional per-state override for built-in gems. */
    rb_gvl *gvl;
    rb_thread *main_thread, *active_thread, *threads_head;
    rb_class *thread_class, *thread_error_class;
    uint32_t thread_count, next_thread_id;
    uint32_t vm_interrupt; /* Atomic poll/interrupt bitmask (0 on single-threaded runs). */
    uint8_t thread_abort_on_exception, thread_report_on_exception;
    uint16_t intern_hint[128]; /* Weak indices, never pointers to NAME objects. */
};

/* Must never allocate, collect, execute Ruby, or invoke an allocator callback. */
void rb_gc_shade(rb_state *s, rb_header *object);
void rb_gc_shade_value(rb_state *s, rb_value value); /* Includes Symbol -> NAME. */
void rb_gc_rescan(rb_state *s, rb_header *owner);
static inline bool rb_gc_marking(const rb_state *s) {
    return s->gc.phase >= RB_GC_ROOTS;
}
/* Insertion barriers: a known nil, boolean, undef or Fixnum adds no edge.
 * A Symbol does: its table entry weakly references the NAME. */
void rb_gc_store(rb_state *s, rb_header *owner, rb_value *slot, rb_value v);
void rb_gc_link(rb_state *s, rb_header *owner, rb_header *child);
void rb_root_store(rb_state *s, rb_value *slot, rb_value v);

/* Implementations follow docs/ARCHITECTURE.md. */
rb_value rb_local_get(rb_state *s, rb_index frame, rb_index local);
void rb_local_set(rb_state *s, rb_index frame, rb_index local, rb_value value);
rb_status rb_capture_local(rb_state *s, rb_index frame, rb_index local, rb_handle *out);
rb_status rb_materialize_binding(rb_state *s, rb_index frame, rb_handle *out);
void rb_close_upvalues(rb_state *s, rb_index frame);
rb_status rb_stack_reserve(rb_state *s, uint32_t values, uint32_t frames, uint32_t conts);
rb_step rb_vm_step(rb_state *s);
rb_step rb_builtin_step(rb_state *s, rb_index frame);
rb_status rb_api_drive(rb_state *s, rb_handle *result);
void rb_gc_step(rb_state *s, uint32_t work_budget);
rb_status rb_scope_open(rb_state *s, rb_handle_scope *scope);
rb_status rb_scope_close(rb_handle_scope *scope);
rb_status rb_handle_push(rb_handle_scope *scope, rb_value value, rb_handle *out);
rb_status rb_handle_get(rb_handle_scope *scope, rb_handle handle, rb_value *out);
rb_status rb_compile_source(rb_handle_scope *scope, rb_handle source, rb_handle binding,
                            rb_handle filename, int64_t first_line, rb_handle *code);

_Static_assert(sizeof(rb_value) == 8, "VALUE layout");
_Static_assert(sizeof(rb_header) == 40 && offsetof(rb_header, klass) == 16, "header layout");
_Static_assert(_Alignof(rb_header) >= 8, "object tag alignment");
_Static_assert(sizeof(rb_target) == 16 && sizeof(rb_transfer) == 32, "transfer layout");
_Static_assert(sizeof(rb_frame) == 152 && offsetof(rb_frame, base) == 72, "frame layout");
_Static_assert(sizeof(rb_cont) == 72 && sizeof(rb_request) == 72, "continuation layout");
_Static_assert(sizeof(rb_upvalue) == 80 && sizeof(rb_env) == 88, "environment layout");
_Static_assert(sizeof(rb_ancestor) == 80 && offsetof(rb_ancestor, source) == 64, "ancestor layout");
_Static_assert(sizeof(rb_method) == 88 && offsetof(rb_method, alias_origin) == 64, "method alias layout");
_Static_assert(sizeof(rb_proc) == 120 && offsetof(rb_proc, block) == 72, "Proc lexical block layout");
_Static_assert(sizeof(rb_handle) == 24 && sizeof(rb_handle_scope) == 32, "handle layout");
_Static_assert(sizeof(rb_string) == 64 && offsetof(rb_string, encoding) == 56, "string layout");
_Static_assert(sizeof(rb_exception) == 72 && offsetof(rb_exception, result) == 64, "exception layout");
_Static_assert(sizeof(rb_enumerator) == 112 && offsetof(rb_enumerator, size_proc) == 96, "Enumerator layout");
_Static_assert(sizeof(rb_class) == 96 && offsetof(rb_class, name) == 80, "named class layout");
_Static_assert(sizeof(rb_handler) == 32 && offsetof(rb_handler, value_slot) == 24, "handler layout");
_Static_assert(sizeof(rb_hash) == 104 && offsetof(rb_hash, iterators) == 64 &&
               sizeof(rb_table) == 80 && sizeof(rb_entry) == 32, "Hash table layout");
_Static_assert(sizeof(rb_name_pair)==16 && !((unsigned)RB_TABLE_PAIRS & (RB_GC_QUEUED|RB_OBJ_FROZEN)), "name pair storage");
_Static_assert(!((unsigned)RB_TABLE_SHAPED & ((RB_GC_QUEUED|RB_OBJ_FROZEN)|(unsigned)RB_TABLE_PAIRS)), "ivar shape flag");
_Static_assert(!((unsigned)RB_FIBER_REMEMBERED & (RB_GC_QUEUED|RB_OBJ_FROZEN)), "fiber remembered flag");
_Static_assert(!((unsigned)RB_EXC_THREAD_KILL & (RB_GC_QUEUED|RB_OBJ_FROZEN|RB_GC_FAST_FREE)), "thread kill flag");
_Static_assert(sizeof(rb_fiber) == 272 && offsetof(rb_fiber, handled_exception) == 104, "fiber exception layout");

#endif
