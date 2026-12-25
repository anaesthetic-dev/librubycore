/* C-only representation checks and target-compilable layout assertions. */
#include "rb_machine.h"

_Static_assert(sizeof(rb_code)==160 && offsetof(rb_code,word_count)==88 && offsetof(rb_code,site_base)==128,
               "G3 baseline code header and count layout");
_Static_assert(sizeof(rb_call_cache)==72 && offsetof(rb_call_cache,call_flags)==32 &&
               offsetof(rb_call_cache,selector)==64,
               "G3 weak call cache layout");

static int check_values(void) {
    static const int64_t integers[] = {
        RB_FIX_MIN, RB_FIX_MIN + 1, -123456789, -1, 0, 1, 123456789,
        RB_FIX_MAX - 1, RB_FIX_MAX
    };
    static const uint64_t fractions[] = {
        0, 1, UINT64_C(0x8000000000000), RB_FRACTION
    };
    static const uint64_t boxed[] = {
        UINT64_C(1), UINT64_C(0x000fffffffffffff),
        UINT64_C(0x2fffffffffffffff), UINT64_C(0x5000000000000000),
        UINT64_C(0x7fefffffffffffff), UINT64_C(0x7ff0000000000000),
        UINT64_C(0x7ff8000000000042), UINT64_C(0xfff0000000000001)
    };
    rb_value v;
    uint64_t bits;
    uint32_t sign, exponent;
    size_t i, j;
    for (i = 0; i < sizeof(integers) / sizeof(integers[0]); ++i) {
        v = rb_fixnum(integers[i]);
        if (!rb_is_fixnum(v) || rb_fixnum_get(v) != integers[i] ||
            rb_is_heap(v) || rb_is_symbol(v) || rb_is_flonum(v)) return 1;
    }
    if (rb_fix_fits(INT64_MIN) || rb_fix_fits(INT64_MAX)) return 2;
    if (rb_fixnum(RB_FIX_MIN) != UINT64_C(0x8000000000000001) ||
        rb_fixnum(RB_FIX_MAX) != UINT64_C(0x7fffffffffffffff) ||
        rb_fixnum(-1) != UINT64_MAX || rb_fixnum(0) != 1) return 9;
    /* Exercise each magnitude bit and its negative complement. */
    for (i = 0; i < 62; ++i) {
        int64_t n = (int64_t)(UINT64_C(1) << i);
        if (rb_fixnum_get(rb_fixnum(n)) != n ||
            rb_fixnum_get(rb_fixnum(-n - 1)) != -n - 1) return 11;
    }
    if (!rb_try_flonum_bits(UINT64_C(0x3ff0000000000000), &v) ||
        v != UINT64_C(0x3fc0000000000002)) return 10;
    for (sign = 0; sign < 2; ++sign) {
        bits = (uint64_t)sign << 63;
        if (!rb_try_flonum_bits(bits, &v) || rb_flonum_bits(v) != bits) return 3;
        for (exponent = 0x300; exponent <= 0x4ff; ++exponent) {
            for (j = 0; j < sizeof(fractions) / sizeof(fractions[0]); ++j) {
                bits = ((uint64_t)sign << 63) | ((uint64_t)exponent << 52) | fractions[j];
                if (!rb_try_flonum_bits(bits, &v) || !rb_is_flonum(v) ||
                    rb_flonum_bits(v) != bits || rb_is_heap(v) ||
                    rb_is_fixnum(v) || rb_is_symbol(v)) return 4;
            }
        }
    }
    for (i = 0; i < sizeof(boxed) / sizeof(boxed[0]); ++i) {
        v = RB_UNDEF;
        if (rb_try_flonum_bits(boxed[i], &v) || v != RB_UNDEF) return 5;
    }
    v = rb_symbol(UINT32_MAX, 0xffffffu);
    if (!rb_is_symbol(v) || rb_symbol_index(v) != UINT32_MAX ||
        rb_symbol_generation(v) != 0xffffffu || rb_is_heap(v) ||
        rb_is_fixnum(v) || rb_is_flonum(v)) return 6;
    if (rb_truthy(RB_NIL) || rb_truthy(RB_FALSE) || !rb_truthy(RB_TRUE) ||
        !rb_truthy(rb_fixnum(0)) || !rb_truthy(RB_FZERO)) return 7;
    {
        rb_header object = {0};
        v = rb_heap_value(&object);
        if (!rb_is_heap(v) || rb_heap_get(v) != &object ||
            rb_is_fixnum(v) || rb_is_symbol(v) || rb_is_flonum(v)) return 8;
    }
    return 0;
}

int main(void) { return check_values(); }
