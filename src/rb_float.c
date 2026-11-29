#include "rb_internal.h"

rb_value rb_float_new(rb_state *s, uint64_t bits) {
    rb_value v; rb_float *f;
    /* These two encodable bit patterns have heap identity in Ruby 3.4.1. */
    if (bits!=RB_SIGN && bits!=UINT64_C(0x3000000000000000) && rb_try_flonum_bits(bits,&v)) return v;
    f=(rb_float *)rb_object_new(s,RB_T_FLOAT,sizeof(*f),RB_CORE_FLOAT);
    if (!f) return RB_UNDEF;
    f->bits=bits; return rb_heap_value(f);
}
int rb_float_bits(rb_value value, uint64_t *bits) {
    if (rb_is_flonum(value)) *bits=rb_flonum_bits(value);
    else if (rb_type(value,RB_T_FLOAT)) *bits=((rb_float *)rb_header_of(value))->bits;
    else return 0;
    return 1;
}
/* Round Integer magnitudes once, to nearest/even. At most 32 limbs need
 * inspection: larger canonical Integers overflow binary64 immediately. */
int rb_number_double(rb_value value, double *out) {
    uint64_t bits, significand=0; uint32_t small[2], n, top, i, bit, shift;
    const uint32_t *p; int negative, sticky=0;
    if (rb_float_bits(value,&bits)) { memcpy(out,&bits,8); return 1; }
    if (rb_is_fixnum(value)) {
        int64_t x=rb_fixnum_get(value); uint64_t u=x<0 ? (uint64_t)(-(x+1))+1 : (uint64_t)x;
        small[0]=(uint32_t)u; small[1]=(uint32_t)(u>>32); p=small;
        n=small[1] ? 2u : u!=0; negative=x<0;
    } else if (rb_type(value,RB_T_BIGINT)) {
        rb_bigint *b=(rb_bigint *)rb_header_of(value); p=b->limbs; n=b->length; negative=b->sign<0;
    } else return 0;
    bits=negative ? RB_SIGN : 0;
    if (n>32) bits|=UINT64_C(0x7ff0000000000000);
    else if (n) {
        top=p[n-1]; bit=(n-1)*32; while (top) { ++bit; top>>=1; }
        shift=bit>53 ? bit-53 : 0;
        for (i=bit;i-- > shift;) significand=(significand<<1)|((p[i/32]>>(i%32))&1u);
        if (shift) {
            for (i=0;i+1<shift;++i) sticky|=(int)((p[i/32]>>(i%32))&1u);
            if (((p[(shift-1)/32]>>((shift-1)%32))&1u) && (sticky || (significand&1u))) ++significand;
            if (significand==(UINT64_C(1)<<53)) { significand>>=1; ++bit; }
        } else significand<<=53-bit;
        bits|=(uint64_t)(bit-1+1023)<<52;
        if (bit<=1024) bits|=significand & RB_FRACTION;
    }
    memcpy(out,&bits,8); return 1;
}
rb_value rb_float_integer(rb_state *s, uint64_t bits) {
    int exponent=(int)((bits>>52)&0x7ff)-1023, negative=(bits & RB_SIGN)!=0;
    uint64_t significand=(bits & RB_FRACTION)|(UINT64_C(1)<<52);
    rb_bigint *b; uint32_t i;
    if (exponent==1024) { rb_fail(s,RB_CORE_FLOAT_DOMAIN_ERROR,"non-finite Float cannot convert to Integer"); return RB_UNDEF; }
    if (exponent<0) return rb_fixnum(0);
    if (exponent<64) return rb_integer_literal(s,exponent<52 ? significand>>(52-exponent) : significand<<(exponent-52),negative);
    b=(rb_bigint *)rb_object_new(s,RB_T_BIGINT,sizeof(*b),RB_CORE_INTEGER);
    if (!b) return RB_UNDEF;
    b->limbs=rb_mem(s,NULL,0,(size_t)(exponent/32+1)*4);
    if (!b->limbs) return RB_UNDEF;
    b->capacity=b->length=(uint32_t)(exponent/32+1); b->sign=negative ? -1 : 1;
    memset(b->limbs,0,(size_t)b->length*4);
    for (i=0;i<=52;++i) if (significand & (UINT64_C(1)<<i)) {
        uint32_t bit=i+(uint32_t)exponent-52; b->limbs[bit/32]|=UINT32_C(1)<<(bit%32);
    }
    return rb_heap_value(b);
}

uint64_t rb_float_floor_bits(uint64_t bits) {
    int exponent=(int)((bits>>52)&0x7ff)-1023; uint64_t mask;
    if (exponent>=52 || !(bits & ~RB_SIGN)) return bits;
    if (exponent<0) return bits & RB_SIGN ? UINT64_C(0xbff0000000000000) : 0;
    mask=(UINT64_C(1)<<(52-exponent))-1;
    if (!(bits & mask)) return bits;
    bits&=~mask;
    return bits & RB_SIGN ? bits+mask+1 : bits;
}
/* Exact truncated binary remainder: divide normalized 53-bit significands
 * with modular doubling, then encode the remainder at the divisor's scale.
 * At most 2098 doubling/subtraction steps; no quotient overflow or libm. */
uint64_t rb_float_remainder_bits(uint64_t left, uint64_t right) {
    uint64_t x=left & ~RB_SIGN, y=right & ~RB_SIGN, sign=left & RB_SIGN;
    const uint64_t infinity=UINT64_C(0x7ff0000000000000), hidden=UINT64_C(1)<<52;
    int xe,ye,difference;
    if (!y || x>=infinity || y>infinity) return infinity|(UINT64_C(1)<<51);
    if (x<y) return left;
    if (x==y) return sign;
    xe=(int)(x>>52); ye=(int)(y>>52); x&=RB_FRACTION; y&=RB_FRACTION;
    if (xe) x|=hidden; else { xe=1; while (x<hidden) { x<<=1; --xe; } }
    if (ye) y|=hidden; else { ye=1; while (y<hidden) { y<<=1; --ye; } }
    for (difference=xe-ye;difference>=0;--difference) {
        if (x>=y) x-=y;
        if (difference) x<<=1;
    }
    if (!x) return sign;
    while (x<hidden) { x<<=1; --ye; }
    return sign|(ye>0 ? ((uint64_t)ye<<52)|(x & RB_FRACTION) : x>>(1-ye));
}

/* Exact decimal -> binary64, independent of the C locale and FP rounding mode.
 * Every binary64 midpoint has at most 768 significant decimal digits (the
 * smallest is 2^-1075). Keeping that prefix plus a sticky suffix is sufficient
 * to distinguish a midpoint from values on either side. After range filtering,
 * numerator, denominator and normalization shifts fit in 4096 bits. */
typedef struct decimal_int { uint32_t limb[128]; unsigned n; } decimal_int;
static void decimal_mul(decimal_int *a, unsigned factor, unsigned digit) {
    uint64_t carry=digit; unsigned i;
    for (i=0;i<a->n;++i) { carry+=(uint64_t)a->limb[i]*factor; a->limb[i]=(uint32_t)carry; carry>>=32; }
    if (carry) { assert(a->n<128); a->limb[a->n++]=(uint32_t)carry; }
}
static uint32_t shifted_limb(const decimal_int *a, unsigned i, unsigned shift) {
    unsigned words=shift/32, bits=shift%32; uint32_t value=0;
    if (i>=words && i-words<a->n) value=a->limb[i-words]<<bits;
    if (bits && i>words && i-words-1<a->n) value|=a->limb[i-words-1]>>(32-bits);
    return value;
}
static unsigned decimal_bits(const decimal_int *a) {
    unsigned n; uint32_t top;
    if (!a->n) return 0;
    n=(a->n-1)*32; top=a->limb[a->n-1]; while (top) { ++n; top>>=1; } return n;
}
static int decimal_compare(const decimal_int *a, const decimal_int *b, unsigned shift) {
    unsigned ab=decimal_bits(a), bb=decimal_bits(b)+shift, i;
    if (ab!=bb) return ab>bb ? 1 : -1;
    for (i=(ab+31)/32;i-- > 0;) {
        uint32_t x=a->limb[i], y=shifted_limb(b,i,shift);
        if (x!=y) return x>y ? 1 : -1;
    }
    return 0;
}
static void decimal_shift(decimal_int *a, unsigned shift) {
    unsigned n=(decimal_bits(a)+shift+31)/32, i;
    assert(n<=128);
    for (i=n;i-- > 0;) a->limb[i]=shifted_limb(a,i,shift);
    a->n=n;
}
static void decimal_subtract(decimal_int *a, const decimal_int *b, unsigned shift) {
    uint64_t borrow=0; unsigned i;
    for (i=0;i<a->n;++i) {
        uint64_t x=a->limb[i], y=(uint64_t)shifted_limb(b,i,shift)+borrow;
        a->limb[i]=(uint32_t)(x-y); borrow=x<y;
    }
    while (a->n && !a->limb[a->n-1]) --a->n;
}
static int decimal_digit(char ch) { return ch>='0' && ch<='9'; }
static int decimal_space(char ch) { return ch==' ' || (ch>='\t' && ch<='\r'); }
int rb_decimal_bits(const char *text, size_t length, uint64_t *bits) {
    decimal_int a={{0},0}, b={{1},1}; size_t i=0;
    int sign=0, dot=0, any=0, previous=0, sticky=0, negative_exp=0, exp=0, fraction=0, digits=0, kept=0;
    int order, binary_exp, scale, cmp, j; uint64_t q=0;
    if (length>RB_SOURCE_LIMIT) return 0;
    while (i<length && decimal_space(text[i])) ++i;
    if (i<length && (text[i]=='+' || text[i]=='-')) sign=text[i++]=='-';
    for (;i<length;++i) {
        char ch=text[i];
        if (ch=='_' && previous && i+1<length && decimal_digit(text[i+1])) { previous=0; continue; }
        if (ch=='.' && !dot) { dot=1; previous=0; continue; }
        if (!decimal_digit(ch)) break;
        any=previous=1; fraction+=dot;
        if (digits || ch!='0') {
            ++digits;
            if (kept<768) { decimal_mul(&a,10,(unsigned)(ch-'0')); ++kept; }
            else sticky|=ch!='0';
        }
    }
    if (!any) return 0;
    if (i<length && (text[i]=='e' || text[i]=='E')) {
        ++i;
        if (i<length && (text[i]=='+' || text[i]=='-')) negative_exp=text[i++]=='-';
        if (i==length || !decimal_digit(text[i])) return 0;
        previous=0;
        for (;i<length;++i) {
            char ch=text[i];
            if (ch=='_' && previous && i+1<length && decimal_digit(text[i+1])) { previous=0; continue; }
            if (!decimal_digit(ch)) break;
            previous=1;
            if (exp<(int)RB_SOURCE_LIMIT+1000) exp=exp*10+(ch-'0');
        }
    }
    while (i<length && decimal_space(text[i])) ++i;
    if (i!=length) return 0;
    *bits=sign ? RB_SIGN : 0;
    if (!digits) return 1;
    if (negative_exp) exp=-exp;
    exp+=digits-kept-fraction; order=kept+exp-1;
    if (order>308) { *bits|=UINT64_C(0x7ff0000000000000); return 1; }
    if (order<-324) return 1;
    for (j=0;j<exp;++j) decimal_mul(&a,10,0);
    for (j=0;j>exp;--j) decimal_mul(&b,10,0);
    binary_exp=(int)decimal_bits(&a)-(int)decimal_bits(&b);
    if (binary_exp>=0) { if (decimal_compare(&a,&b,(unsigned)binary_exp)<0) --binary_exp; }
    else if (decimal_compare(&b,&a,(unsigned)-binary_exp)>0) --binary_exp;
    scale=binary_exp<-1022 ? 1074 : 52-binary_exp;
    if (scale>=0) decimal_shift(&a,(unsigned)scale); else decimal_shift(&b,(unsigned)-scale);
    for (j=53;j>=0;--j) if (decimal_compare(&a,&b,(unsigned)j)>=0) {
        decimal_subtract(&a,&b,(unsigned)j); q|=UINT64_C(1)<<j;
    }
    cmp=decimal_compare(&b,&a,1);
    if (cmp<0 || (!cmp && (sticky || (q&1u)))) ++q;
    if (binary_exp<-1022) *bits|=q;
    else {
        if (q==(UINT64_C(1)<<53)) { q>>=1; ++binary_exp; }
        if (binary_exp>1023) *bits|=UINT64_C(0x7ff0000000000000);
        else *bits|=((uint64_t)(binary_exp+1023)<<52)|(q & RB_FRACTION);
    }
    return 1;
}
