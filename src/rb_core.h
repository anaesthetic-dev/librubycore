#ifndef RB_CORE_H
#define RB_CORE_H
enum { B_ADD = 1, B_SUB, B_CALL, B_BINDING, B_EVAL, B_EACH, B_RAISE, B_GC, B_NEW,
       B_NEG, B_INITIALIZE, B_PUBLIC, B_PRIVATE, B_PROTECTED,
       B_FIBER_NEW, B_FIBER_RESUME, B_FIBER_YIELD, B_FIBER_CURRENT, B_FIBER_ALIVE,
       B_METHOD_ADDED, B_MODULE_MATCH, B_EXCEPTION_INIT, B_EXCEPTION_MESSAGE,
       B_EXCEPTION_COPY, B_EXCEPTION_CAUSE, B_EXCEPTION_TRACE, B_EXCEPTION_TEXT, B_EXCEPTION_BUILD,
       B_INCLUDE, B_PREPEND, B_APPEND_FEATURES, B_PREPEND_FEATURES, B_INCLUDED, B_PREPENDED,
       B_ANCESTORS, B_MODULE_INCLUDE_P, B_CLASS_OF, B_SINGLETON_CLASS, B_SUPERCLASS, B_MODULE_NAME,
       B_LAMBDA, B_PROC_FROM_BLOCK, B_PROC_LAMBDA_P, B_PROC_ARITY, B_PROC_PARAMETERS, B_PROC_TO_PROC,
       B_ALIAS_METHOD, B_REMOVE_METHOD, B_UNDEF_METHOD, B_SEND, B_PUBLIC_SEND,
       B_RESPOND_TO, B_RESPOND_MISSING, B_METHOD_MISSING, B_MISSING_DRIVER,
       B_REQUIRE, B_REQUIRE_RELATIVE, B_LOAD, B_AUTOLOAD, B_AUTOLOAD_P, B_AUTOLOAD_DRIVER,
       B_MODULE_FUNCTION = 253, B_BOUND_CALL, B_LOGICAL_NOT, B_NATIVE = 256 };
enum { B_CORE_FIRST = 64, B_IDENTITY = B_CORE_FIRST, B_NOT_EQUAL,
       B_INTEGER_EQUAL, B_LESS, B_LESS_EQUAL, B_GREATER, B_GREATER_EQUAL,
       B_STRING_ADD, B_STRING_EQUAL, B_BYTESIZE, B_STRING_EMPTY,
       B_ARRAY_PUSH, B_ARRAY_APPEND, B_ARRAY_POP, B_ARRAY_AT, B_ARRAY_SIZE, B_ARRAY_EMPTY, B_ARRAY_EQUAL,
       B_CASE_EQUAL, B_FROZEN,
       B_KEY_FIRST, B_HASH_IDENTITY = B_KEY_FIRST, B_HASH_INTEGER, B_HASH_STRING, B_HASH_FLOAT, B_HASH_ARRAY, B_HASH_CONTENT,
       B_EQL_INTEGER, B_EQL_STRING, B_EQL_FLOAT, B_EQL_ARRAY, B_EQL_HASH, B_EQUAL_HASH, B_KEY_LAST,
       B_HASH_FIRST = B_KEY_LAST, B_HASH_INIT = B_HASH_FIRST, B_HASH_GET, B_HASH_SET, B_HASH_DELETE,
       B_HASH_KEY, B_HASH_SIZE, B_HASH_EMPTY, B_HASH_KEYS, B_HASH_VALUES, B_HASH_CLEAR,
          B_HASH_DEFAULT, B_HASH_DEFAULT_PROC, B_HASH_EACH, B_HASH_EACH_KEY, B_HASH_EACH_VALUE,
          B_HASH_REHASH, B_HASH_IDENTITY_MODE, B_HASH_IDENTITY_P, B_HASH_PROBE,
            B_HASH_DEFAULT_SET, B_HASH_DEFAULT_PROC_SET, B_HASH_FETCH, B_KEY_ERROR_RECEIVER, B_KEY_ERROR_KEY, B_HASH_MERGE, B_HASH_TO_A, B_HASH_ANY, B_HASH_LAST,
        B_NUMBER_FIRST = B_HASH_LAST, B_FLOAT_ADD = B_NUMBER_FIRST, B_FLOAT_SUB, B_FLOAT_MUL, B_FLOAT_DIV,
        B_COERCE, B_TO_FLOAT, B_TO_INTEGER, B_FLOAT_NEG, B_UNARY_PLUS, B_FLOAT_ABS,
        B_FLOAT_ZERO, B_FLOAT_NAN, B_FLOAT_FINITE, B_FLOAT_INFINITE, B_FLOAT_POSITIVE, B_FLOAT_NEGATIVE,
          B_INTEGER_MUL, B_INTEGER_DIVIDE, B_DIV, B_MOD, B_MODULO, B_DIVMOD, B_REMAINDER,
          B_NUMBER_LAST,
         B_ENUM_FIRST = B_NUMBER_LAST, B_TO_ENUM = B_ENUM_FIRST, B_ENUM_EACH, B_ENUM_NEXT, B_ENUM_NEXT_VALUES,
         B_ENUM_PEEK, B_ENUM_PEEK_VALUES, B_ENUM_FEED, B_ENUM_REWIND, B_ENUM_SIZE, B_STOP_RESULT,
            B_ENUM_LAST, B_ARRAY_STORE = B_ENUM_LAST, B_NIL_TO_A, B_CHECK_SPLAT, B_TO_TEXT,
            B_RANGE_INIT,B_RANGE_BEGIN,B_RANGE_END,B_RANGE_EXCLUSIVE,
            B_BIT_AND,B_BIT_OR,B_BIT_XOR,B_LSHIFT,B_RSHIFT,B_INT_POWER,B_CMP,
            B_INTEGER_SUCC,B_TIMES,B_RANGE_EACH,B_ARRAY_MAP,B_ARRAY_CLEAR,
            B_RANGE_COVER,B_RANGE_EQUAL,B_RANGE_TO_A,B_RANGE_SIZE,
            B_COMP_EQ,B_COMP_LT,B_COMP_LE,B_COMP_GT,B_COMP_GE,B_COMP_BETWEEN,B_COMP_CLAMP,
            B_ENUM_FIND,B_ENUM_GREP,B_ENUM_GREP_V,B_ENUM_EACH_WITH_OBJECT,B_ENUM_MAP,
            B_CORE_LAST };
rb_step rb_comparable_step(rb_state *s, rb_index frame, unsigned id);
rb_step rb_range_step(rb_state *s, rb_index frame, unsigned id);
rb_step rb_range_each_general(rb_state *s, rb_index frame);
rb_step rb_enumerable_step(rb_state *s, rb_index frame, unsigned id);
rb_step rb_enum_yield_step(rb_state *s, rb_index frame, int *done);
int rb_enum_map_advance(rb_state *s, rb_fiber *f, rb_frame *block, rb_value value);
rb_value rb_object_text(rb_state *s,rb_value object);
enum { RB_INDEX_PROBE, RB_INDEX_RESPONDED, RB_INDEX_CLAIMED, RB_INDEX_RESULT,
       RB_INDEX_SPECULATIVE, RB_STORE_FILL };
enum {
    RB_LEAF_EFF_READ_ONLY  = 0u,
    RB_LEAF_EFF_MAY_ALLOC  = 1u << 0,
    RB_LEAF_EFF_MUTATES    = 1u << 1,
    RB_LEAF_EFF_INVALIDATE = 1u << 2,
    RB_LEAF_HAS_QUICKEN    = 1u << 3
};
enum {
    RB_LEAF_RET_ANY    = 0u,
    RB_LEAF_RET_FIXNUM = 1u,
    RB_LEAF_RET_BOOL   = 2u,
    RB_LEAF_RET_STRING = 3u,
    RB_LEAF_RET_FLOAT  = 4u
};
int rb_leaf_meta(const rb_state *s, unsigned id, uint32_t argc, uint32_t flags, uint8_t *effects, uint8_t *ret_kind);
int rb_leaf_call(rb_state *s, unsigned id, rb_value self, uint32_t args,
                 rb_leaf_args call, rb_value *out, uint32_t *effects);
rb_step rb_core_step(rb_state *s, rb_index frame, unsigned id);
rb_step rb_key_step(rb_state *s, rb_index frame, unsigned id);
uint64_t rb_hash_integer_code(rb_value value);
uint64_t rb_hash_string_code(const rb_string *value);
int rb_eql_string(const rb_string *left, const rb_string *right);
rb_status rb_hash_init(rb_state *s);
rb_value rb_hash_new(rb_state *s);
rb_value rb_hash_copy(rb_state *s, rb_value value);
rb_status rb_hash_symbol_set(rb_state *s, rb_hash *hash, rb_value key, rb_value value);
void rb_hash_symbol_delete(rb_hash *hash, rb_value key);
static inline uint32_t rb_hash_live(const rb_hash *h) {
    return h->table ? h->table->live : (uint32_t)h->small_len;
}
rb_status rb_hash_promote(rb_state *s, rb_hash *h);
int rb_hash_leaf(rb_state *s, unsigned id, rb_value self, const rb_value *argv,
                 rb_leaf_args call, rb_value *out, uint32_t *effects);
#if RB_FAST_FIXNUM
int rb_hash_get_quick(rb_state *s, rb_hash *h, rb_value key, rb_value *out);
int rb_hash_set_quick(rb_state *s, rb_hash *h, rb_value key, rb_value value);
int rb_hash_probe_quick(rb_state *s, rb_hash *h, rb_value key, rb_value *out);
int rb_hash_key_quick(rb_state *s, rb_hash *h, rb_value key);
#endif
rb_step rb_hash_step(rb_state *s, rb_index frame, unsigned id);
rb_status rb_enumerators_init(rb_state *s);
rb_step rb_enumerator_step(rb_state *s, rb_index frame, unsigned id);
rb_value rb_enumerator_new(rb_state *s, rb_value receiver, rb_value method, rb_value arguments, rb_value size_proc, unsigned flags);
rb_step rb_enumerator_drive(rb_state *s, rb_index frame);
void rb_enumerator_complete(rb_state *s, rb_fiber *producer, rb_value result, rb_status status);
void rb_enumerator_resumed(rb_fiber *producer);
enum { RB_ENUM_ARRAY_SIZE = 1u, RB_ENUM_HAVE = 2u, RB_ENUM_FEED = 4u, RB_ENUM_DONE = 8u,
       RB_ENUM_HASH_SIZE = 16u, RB_ENUM_KEYWORDS = 32u, RB_ENUM_RECEIVER_SIZE = 64u,
       RB_ENUM_FIXED_SIZE = 128u, RB_ENUM_RANGE_SIZE = 256u,
       RB_ENUM_SIZE_MASK = RB_ENUM_ARRAY_SIZE | RB_ENUM_HASH_SIZE | RB_ENUM_KEYWORDS |
                           RB_ENUM_RECEIVER_SIZE | RB_ENUM_FIXED_SIZE | RB_ENUM_RANGE_SIZE };
rb_step rb_checked_send(rb_state *s, rb_index frame, rb_value receiver, const char *name);
#endif
