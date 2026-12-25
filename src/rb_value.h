#ifndef RB_VALUE_H
#define RB_VALUE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <limits.h>
#include <float.h>

/* Private representation. Public API values are handles. */
typedef uint64_t rb_value;

_Static_assert(CHAR_BIT == 8, "8-bit bytes required");
_Static_assert(sizeof(void *) == 8 && sizeof(uintptr_t) == 8, "64-bit ABI required");
_Static_assert(sizeof(double) == 8 && FLT_RADIX == 2 && DBL_MANT_DIG == 53 &&
               DBL_MAX_EXP == 1024 && DBL_MIN_EXP == -1021, "binary64 required");

#define RB_NIL       UINT64_C(0x04)
#define RB_FALSE     UINT64_C(0x0c)
#define RB_TRUE      UINT64_C(0x14)
#define RB_UNDEF     UINT64_C(0x1c) /* Internal missing/uninitialized semantic value. */
#define RB_FZERO     UINT64_C(0x24)
#define RB_FN_ZERO   UINT64_C(0x2c)
#define RB_SYMBOL_TAG UINT64_C(0x34)
#define RB_SBLOCK_TAG UINT64_C(0x3c) /* Ephemeral frame-scoped block descriptor. */
#define RB_FIX_MIN   (-INT64_C(4611686018427387904))
#define RB_FIX_MAX   INT64_C(4611686018427387903)
#define RB_FRACTION  UINT64_C(0x000fffffffffffff)
#define RB_SIGN      UINT64_C(0x8000000000000000)

static inline bool rb_is_fixnum(rb_value v) { return (v & 1u) != 0; }
static inline bool rb_is_heap(rb_value v) { return v != 0 && (v & 7u) == 0; }
static inline bool rb_is_symbol(rb_value v) { return (v & 255u) == RB_SYMBOL_TAG; }
static inline bool rb_is_sblock(rb_value v) { return (v & 255u) == RB_SBLOCK_TAG; }
static inline rb_value rb_sblock(uint32_t owner_frame, uint32_t const_index) {
    return (((uint64_t)const_index << 24 | owner_frame) << 8) | RB_SBLOCK_TAG;
}
static inline uint32_t rb_sblock_frame(rb_value v) { return (uint32_t)((v >> 8) & 0xffffffu); }
static inline uint32_t rb_sblock_const(rb_value v) { return (uint32_t)(v >> 32); }
static inline bool rb_is_flonum(rb_value v) {
    return (v & 3u) == 2u || v == RB_FZERO || v == RB_FN_ZERO;
}
static inline bool rb_truthy(rb_value v) { return v != RB_NIL && v != RB_FALSE; }
static inline bool rb_fix_fits(int64_t n) { return n >= RB_FIX_MIN && n <= RB_FIX_MAX; }
static inline rb_value rb_fixnum(int64_t n) {
    /* Precondition: rb_fix_fits(n). All shifting is unsigned. */
    return ((uint64_t)n << 1) | UINT64_C(1);
}
static inline int64_t rb_fixnum_get(rb_value v) {
    /* Clearing the tag gives the two's-complement bits of 2*n. The
     * division is exact even for INT64_MIN, with no signed shift. */
    const union { uint64_t bits; int64_t twice; } n = {v & ~UINT64_C(1)};
    return n.twice / 2;
}
static inline rb_value rb_heap_value(void *p) {
    /* Precondition: non-null, allocator-owned, >=8-byte-aligned object base. */
    return (rb_value)(uintptr_t)p;
}
static inline void *rb_heap_get(rb_value v) { return (void *)(uintptr_t)v; }

/* 32-bit table index + nonzero 24-bit generation. Retire a slot on wrap. */
static inline rb_value rb_symbol(uint32_t index, uint32_t generation) {
    return (((uint64_t)generation << 32 | index) << 8) | RB_SYMBOL_TAG;
}
static inline uint32_t rb_symbol_index(rb_value v) { return (uint32_t)(v >> 8); }
static inline uint32_t rb_symbol_generation(rb_value v) { return (uint32_t)(v >> 40); }

/* Lossless immediate subset: sign + 9-bit exponent delta + 52-bit fraction. */
static inline bool rb_try_flonum_bits(uint64_t bits, rb_value *out) {
    uint32_t exponent = (uint32_t)((bits >> 52) & 0x7ffu);
    uint64_t payload;
    if ((bits & ~RB_SIGN) == 0) {
        *out = (bits & RB_SIGN) ? RB_FN_ZERO : RB_FZERO;
        return true;
    }
    if (exponent < 0x300u || exponent > 0x4ffu) return false;
    payload = ((bits >> 63) << 61) |
              ((uint64_t)(exponent - 0x300u) << 52) | (bits & RB_FRACTION);
    *out = (payload << 2) | UINT64_C(2);
    return true;
}
static inline uint64_t rb_flonum_bits(rb_value v) {
    uint64_t payload;
    if (v == RB_FZERO) return 0;
    if (v == RB_FN_ZERO) return RB_SIGN;
    payload = v >> 2;
    return (v & RB_SIGN) | ((((payload >> 52) & 0x1ffu) + 0x300u) << 52) |
           (payload & RB_FRACTION);
}

#endif
