#include "rb_internal.h"
#include <stdio.h>
#include <inttypes.h>

/* All callbacks return to the indexed trampoline. Slots following the argument
 * window retain callback results, arguments, converted values and partial data. */
static rb_step core_fail(rb_state *s, rb_status status) {
    if (status==RB_LIMIT) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"core operation resource limit exceeded");
    return rb_builtin_fail(s,status);
}
static rb_value boolean(int yes) { return yes ? RB_TRUE : RB_FALSE; }
static rb_step core_send_sel(rb_state *s, rb_index frame, rb_value receiver, rb_value selector,
                             rb_value argument, unsigned argc, unsigned stage) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    uint32_t slot = r->base + r->argc;
    rb_root_store(s, &f->values[slot+1], argument);
    f->continuations[r->continuation].stage = (uint16_t)stage;
    return rb_private_request(s, receiver, selector, slot+1, argc, slot);
}
static rb_step core_send(rb_state *s, rb_index frame, rb_value receiver, const char *method,
                         rb_value argument, unsigned argc, unsigned stage, unsigned missing) {
    rb_value selector = rb_intern(s, method, strlen(method));
    if (selector == RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
    if (missing && !rb_lookup(rb_lookup_class(s,receiver),selector))
        return rb_builtin_error(s, missing, "required conversion method is missing");
    return core_send_sel(s, frame, receiver, selector, argument, argc, stage);
}

typedef struct core_magnitude {
    const uint32_t *limbs;
    uint32_t small[33], length;
    int sign, fraction, special; /* special: 1 infinity, 2 NaN. */
} core_magnitude;
static int integer_magnitude(rb_value value, core_magnitude *m) {
    memset(m, 0, sizeof(*m));
    if (rb_is_fixnum(value)) {
        int64_t n = rb_fixnum_get(value);
        uint64_t u = n < 0 ? (uint64_t)(-(n+1))+1 : (uint64_t)n;
        m->small[0] = (uint32_t)u; m->small[1] = (uint32_t)(u >> 32);
        m->limbs = m->small; m->length = m->small[1] ? 2 : (u != 0);
        m->sign = n < 0 ? -1 : (n != 0); return 1;
    }
    if (rb_type(value, RB_T_BIGINT)) {
        rb_bigint *b = (rb_bigint *)rb_header_of(value);
        m->limbs = b->limbs; m->length = b->length; m->sign = b->sign; return 1;
    }
    return 0;
}
/* Decode a binary64 operand into its exact integer part and fractional bit.
 * No Integer is converted to double, including around 2^53 and infinities. */
static int number_magnitude(rb_value value, core_magnitude *m) {
    uint64_t bits, significand;
    unsigned exponent, i;
    int shift;
    if (integer_magnitude(value, m)) return 1;
    if (!rb_float_bits(value,&bits)) return 0;
    m->limbs = m->small; exponent = (unsigned)((bits >> 52) & 0x7ff);
    significand = bits & RB_FRACTION;
    m->sign = (bits & ~RB_SIGN) == 0 ? 0 : ((bits & RB_SIGN) ? -1 : 1);
    if (exponent == 0x7ff) { m->special = significand ? 2 : 1; return 1; }
    if (!exponent) { m->fraction = significand != 0; return 1; }
    significand |= UINT64_C(1) << 52; shift = (int)exponent - 1023 - 52;
    if (shift < 0) {
        unsigned right = (unsigned)-shift;
        uint64_t integral = right >= 64 ? 0 : significand >> right;
        m->fraction = right >= 64 || (significand & ((UINT64_C(1) << right)-1)) != 0;
        m->small[0] = (uint32_t)integral; m->small[1] = (uint32_t)(integral >> 32);
        m->length = m->small[1] ? 2 : (integral != 0);
    } else {
        for (i = 0; i <= 52; ++i) if (significand & (UINT64_C(1) << i)) {
            unsigned bit = i + (unsigned)shift;
            m->small[bit/32] |= UINT32_C(1) << (bit%32);
        }
        m->length = ((unsigned)shift + 52)/32 + 1;
    }
    return 1;
}
static rb_value float_compare(unsigned id, double x, double y) {
    if (id==B_CMP) return x==y ? rb_fixnum(0) : x<y ? rb_fixnum(-1) : x>y ? rb_fixnum(1) : RB_NIL;
    return boolean(id==B_INTEGER_EQUAL ? x==y : id==B_LESS ? x<y :
                   id==B_LESS_EQUAL ? x<=y : id==B_GREATER ? x>y : x>=y);
}

static rb_step number_compare(rb_state *s, rb_index frame, unsigned id) {
    static const char *const operators[] = {"==", "<", "<=", ">", ">="};
    rb_fiber *f = s->current; rb_frame *r = &f->frames[frame];
    rb_cont *c = &f->continuations[r->continuation];
    uint32_t base = r->base, slot = base+r->argc, work = 128;
    rb_value other = f->values[base];
    core_magnitude a, b;
    int cmp = 0, reverse=0; uint64_t abits,bbits;
    if (c->stage == 1) return rb_builtin_return(s, boolean(rb_truthy(f->values[slot])));
    if (c->stage == 3) return rb_builtin_return(s, f->values[slot]);
    if (c->stage == 2) {
        rb_array *pair;
        if (!rb_type(f->values[slot], RB_T_ARRAY) ||
            (pair = (rb_array *)rb_header_of(f->values[slot]))->length != 2)
            return rb_builtin_error(s, RB_CORE_TYPE_ERROR, "coerce must return a two-element Array");
        return core_send(s, frame, pair->items[0], operators[id-B_INTEGER_EQUAL], pair->items[1], 1, 3, 0);
    }
    if (rb_float_bits(r->self,&abits)) {
        if (rb_float_bits(other,&bbits)) {
            double x,y; memcpy(&x,&abits,8); memcpy(&y,&bbits,8);
            return rb_builtin_return(s,float_compare(id,x,y));
        }
        if (integer_magnitude(other,&a)) { other=r->self; reverse=1; }
    } else if (!integer_magnitude(r->self,&a))
        return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"numeric receiver required");
    if (!number_magnitude(other, &b)) {
        if (id==B_CMP) return rb_builtin_return(s,RB_NIL);
        if (id == B_INTEGER_EQUAL) return core_send_sel(s, frame, other, s->core[RB_CORE_EQ_SELECTOR], r->self, 1, 1);
        return core_send(s, frame, other, "coerce", r->self, 1, 2, RB_CORE_ARGUMENT_ERROR);
    }
    if (b.special == 2) return rb_builtin_return(s,id==B_CMP ? RB_NIL : RB_FALSE);
    if (b.special == 1) cmp = -b.sign;
    else if (a.sign != b.sign) cmp = a.sign > b.sign ? 1 : -1;
    else if (a.length != b.length) cmp = (a.length > b.length ? 1 : -1) * a.sign;
    else {
        if (!c->stage) { c->stage = 10; c->cursor = a.length; }
        while (c->cursor && work--) {
            uint32_t i = (uint32_t)--c->cursor;
            if (a.limbs[i] != b.limbs[i]) { cmp = (a.limbs[i] > b.limbs[i] ? 1 : -1) * a.sign; break; }
        }
        if (!cmp && c->cursor) return RB_STEP_DISPATCH;
        if (!cmp && b.fraction) cmp = -b.sign;
    }
    if (reverse) cmp=-cmp;
    if (id==B_CMP) return rb_builtin_return(s,rb_fixnum(cmp));
    return rb_builtin_return(s, boolean(id == B_INTEGER_EQUAL ? cmp == 0 : id == B_LESS ? cmp < 0 :
        id == B_LESS_EQUAL ? cmp <= 0 : id == B_GREATER ? cmp > 0 : cmp >= 0));
}

static rb_step numeric_pair(rb_state *s, uint32_t slot) {
    rb_fiber *f=s->current; rb_array *pair=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*pair),RB_CORE_ARRAY);
    if (!pair) return rb_builtin_fail(s,RB_OOM);
    rb_root_store(s,&f->values[slot+4],rb_heap_value(pair));
    pair->items=rb_mem(s,NULL,0,2*sizeof(*pair->items));
    if (!pair->items) return rb_builtin_fail(s,RB_OOM);
    pair->capacity=2;
    rb_gc_store(s,&pair->h,&pair->items[0],f->values[slot+2]);
    rb_gc_store(s,&pair->h,&pair->items[1],f->values[slot+3]); pair->length=2;
    return rb_builtin_return(s,rb_heap_value(pair));
}
static unsigned arithmetic_op(unsigned id) {
    return id==B_ADD ? N_ADD : id==B_SUB ? N_SUB : id>=B_INTEGER_MUL ? id-B_INTEGER_MUL+N_MUL : id-B_FLOAT_ADD;
}
static uint64_t float_arithmetic(unsigned op,double x,double y) {
    double z=op==N_ADD ? x+y : op==N_SUB ? x-y : op==N_MUL ? x*y : x/y;
    uint64_t bits; memcpy(&bits,&z,8); return bits;
}
static rb_value float_unary(rb_state *s,unsigned id,uint64_t bits) {
    uint64_t magnitude=bits & ~RB_SIGN;
    const uint64_t infinity=UINT64_C(0x7ff0000000000000);
    double x; memcpy(&x,&bits,8);
    if (id==B_TO_INTEGER) return rb_float_integer(s,bits);
    if (id==B_FLOAT_ZERO) return boolean(!magnitude);
    if (id==B_FLOAT_NAN) return boolean(magnitude>infinity);
    if (id==B_FLOAT_FINITE) return boolean(magnitude<infinity);
    if (id==B_FLOAT_INFINITE) return magnitude==infinity ? rb_fixnum(bits & RB_SIGN ? -1 : 1) : RB_NIL;
    if (id==B_FLOAT_POSITIVE) return boolean(x>0);
    if (id==B_FLOAT_NEGATIVE) return boolean(x<0);
    assert(id==B_FLOAT_NEG || id==B_FLOAT_ABS);
    return rb_float_new(s,id==B_FLOAT_NEG ? bits^RB_SIGN : magnitude);
}
static rb_step numeric_operation(rb_state *s, rb_index frame, unsigned id) {
    static const char *const operators[]={"+","-","*","/","div","%","modulo","divmod","remainder"};
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    uint32_t slot=r->base+r->argc; rb_value other=f->values[r->base], value; uint64_t bits;
    double x,y,z; int arithmetic=id==B_ADD || id==B_SUB || (id>=B_FLOAT_ADD && id<=B_FLOAT_DIV) ||
        (id>=B_INTEGER_MUL && id<=B_REMAINDER);
    unsigned op=arithmetic_op(id);
    if (r->argc!=(arithmetic || id==B_COERCE ? 1u : 0u))
        return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"wrong number of arguments");
    if (arithmetic) {
        if (c->stage==2) return rb_builtin_return(s,f->values[slot]);
        if (c->stage==1) {
            rb_array *a;
            if (!rb_type(f->values[slot],RB_T_ARRAY) || (a=(rb_array *)rb_header_of(f->values[slot]))->length!=2)
                return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"coerce must return a two-element Array");
            return core_send(s,frame,a->items[0],operators[op],a->items[1],1,2,0);
        }
        if ((id==B_ADD || id==B_SUB) && (rb_is_fixnum(other) || rb_type(other,RB_T_BIGINT))) {
            value=rb_integer_add(s,r->self,other,id==B_SUB);
            return value==RB_UNDEF ? rb_builtin_fail(s,RB_EXCEPTION) : rb_builtin_return(s,value);
        }
        if (op>=N_MUL && (rb_is_fixnum(r->self) || rb_type(r->self,RB_T_BIGINT)) &&
            (rb_is_fixnum(other) || rb_type(other,RB_T_BIGINT))) {
            int done; rb_status status=rb_integer_calculate(s,frame,op,r->self,other,&done);
            if (status!=RB_OK) return core_fail(s,status);
            if (!done) return RB_STEP_DISPATCH;
            if (op==N_DIVMOD) return numeric_pair(s,slot);
            return rb_builtin_return(s,f->values[slot+(op==N_MOD || op==N_MODULO || op==N_REMAINDER ? 3 : 2)]);
        }
        if (!rb_number_double(other,&y)) return core_send(s,frame,other,"coerce",r->self,1,1,RB_CORE_TYPE_ERROR);
        if (!rb_number_double(r->self,&x)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"numeric receiver required");
        if (op<=N_QUO) bits=float_arithmetic(op,x,y);
        else {
            uint64_t xb,yb; double quotient;
            if (y==0) return rb_builtin_error(s,RB_CORE_ZERO_DIVISION_ERROR,"divided by 0");
            if (op==N_DIV) {
                z=x/y; memcpy(&bits,&z,8); value=rb_float_integer(s,rb_float_floor_bits(bits));
                return value==RB_UNDEF ? rb_builtin_fail(s,RB_EXCEPTION) : rb_builtin_return(s,value);
            }
            memcpy(&xb,&x,8); memcpy(&yb,&y,8); bits=rb_float_remainder_bits(xb,yb); memcpy(&z,&bits,8);
            quotient=(x-z)/y;
            if (op!=N_REMAINDER && z!=0 && ((xb^yb)&RB_SIGN)) { z+=y; quotient-=1; memcpy(&bits,&z,8); }
            if (op==N_DIVMOD) {
                uint64_t qb; memcpy(&qb,&quotient,8); value=rb_float_integer(s,rb_float_floor_bits(qb));
                if (value==RB_UNDEF) return rb_builtin_fail(s,RB_EXCEPTION);
                rb_root_store(s,&f->values[slot+2],value); value=rb_float_new(s,bits);
                if (value==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
                rb_root_store(s,&f->values[slot+3],value); return numeric_pair(s,slot);
            }
        }
    } else if (id==B_COERCE) {
        rb_array *pair;
        if ((rb_is_fixnum(r->self) || rb_type(r->self,RB_T_BIGINT)) &&
            (rb_is_fixnum(other) || rb_type(other,RB_T_BIGINT))) {
            rb_root_store(s,&f->values[slot+1],other); rb_root_store(s,&f->values[slot+2],r->self);
        } else {
            if (c->stage==3) {
                other=f->values[slot];
                if (!rb_float_bits(other,&bits)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"to_f must return Float");
                memcpy(&y,&bits,8);
            } else if (rb_type(other,RB_T_STRING)) {
                rb_string *text=(rb_string *)rb_header_of(other);
                if (text->length>RB_SOURCE_LIMIT) return core_fail(s,RB_LIMIT);
                if (!rb_decimal_bits((const char *)text->bytes,text->length,&bits))
                    return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"invalid decimal Float");
                memcpy(&y,&bits,8);
            } else if (!rb_number_double(other,&y))
                return core_send(s,frame,other,"to_f",RB_NIL,0,3,RB_CORE_TYPE_ERROR);
            if (rb_float_bits(other,&bits)) value=other;
            else { memcpy(&bits,&y,8); value=rb_float_new(s,bits); }
            if (value==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[slot+1],value);
            if (!rb_number_double(r->self,&x)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"numeric receiver required");
            if (rb_float_bits(r->self,&bits)) value=r->self;
            else { memcpy(&bits,&x,8); value=rb_float_new(s,bits); }
            if (value==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[slot+2],value);
        }
        pair=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*pair),RB_CORE_ARRAY);
        if (!pair) return rb_builtin_fail(s,RB_OOM);
        rb_root_store(s,&f->values[slot+3],rb_heap_value(pair));
        pair->items=rb_mem(s,NULL,0,2*sizeof(*pair->items));
        if (!pair->items) return rb_builtin_fail(s,RB_OOM);
        pair->capacity=2;
        rb_gc_store(s,&pair->h,&pair->items[0],f->values[slot+1]);
        rb_gc_store(s,&pair->h,&pair->items[1],f->values[slot+2]); pair->length=2;
        return rb_builtin_return(s,rb_heap_value(pair));
    } else if (id==B_UNARY_PLUS) return rb_builtin_return(s,r->self);
    else if (id==B_TO_FLOAT) {
        if (rb_float_bits(r->self,&bits)) return rb_builtin_return(s,r->self);
        if (!rb_number_double(r->self,&x)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"numeric receiver required");
        memcpy(&bits,&x,8);
    } else {
        if (!rb_float_bits(r->self,&bits)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Float required");
        value=float_unary(s,id,bits);
        return value==RB_UNDEF ? rb_builtin_fail(s,RB_EXCEPTION) : rb_builtin_return(s,value);
    }
    value=rb_float_new(s,bits);
    return value==RB_UNDEF ? rb_builtin_fail(s,RB_OOM) : rb_builtin_return(s,value);
}

static rb_step string_operation(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f = s->current; rb_frame *r = &f->frames[frame];
    rb_cont *c = &f->continuations[r->continuation];
    uint32_t slot = r->base+r->argc, i, end;
    rb_string *left = (rb_string *)rb_header_of(r->self), *right, *result;
    rb_value value = f->values[r->base];
    if (id == B_BYTESIZE) return rb_builtin_return(s, rb_fixnum(left->length));
    if (id == B_STRING_EMPTY) return rb_builtin_return(s, boolean(!left->length));
    if (c->stage == 2) return rb_builtin_return(s, boolean(rb_truthy(f->values[slot])));
    if (c->stage == 1) {
        value = f->values[slot];
        if (!rb_type(value, RB_T_STRING)) return rb_builtin_error(s, RB_CORE_TYPE_ERROR, "to_str must return String");
    } else if (c->stage >= 10) value = f->values[slot+2];
    if (!rb_type(value, RB_T_STRING)) {
        if (id == B_STRING_EQUAL) {
            rb_value selector = rb_intern(s, "to_str", 6);
            if (selector == RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            if (!rb_lookup(rb_lookup_class(s,value),selector)) return rb_builtin_return(s, RB_FALSE);
            return core_send(s, frame, value, "==", r->self, 1, 2, 0);
        }
        return core_send(s, frame, value, "to_str", RB_NIL, 0, 1, RB_CORE_TYPE_ERROR);
    }
    right = (rb_string *)rb_header_of(value);
    if (c->stage < 10) {
        rb_root_store(s, &f->values[slot+2], value); c->stage = 10;
        if (id == B_STRING_EQUAL && left->length != right->length) return rb_builtin_return(s, RB_FALSE);
        if (id == B_STRING_ADD && right->length > UINT32_MAX-left->length) return core_fail(s, RB_LIMIT);
    }
    if (c->stage == 10) {
        /* Scan at most 256 byte pairs per step, retaining encoding compatibility. */
        uint32_t limit = left->length > right->length ? left->length : right->length;
        end = limit - (uint32_t)c->cursor > 256 ? (uint32_t)c->cursor+256 : limit;
        for (i = (uint32_t)c->cursor; i < end; ++i) {
            if (i < left->length && left->bytes[i] >= 128) c->flags |= 1;
            if (i < right->length && right->bytes[i] >= 128) c->flags |= 2;
            if (id == B_STRING_EQUAL && left->bytes[i] != right->bytes[i]) return rb_builtin_return(s, RB_FALSE);
        }
        c->cursor = end;
        if (end < limit) return RB_STEP_DISPATCH;
        if (left->encoding != right->encoding && c->flags == 3)
            return id == B_STRING_EQUAL ? rb_builtin_return(s, RB_FALSE) :
                rb_builtin_error(s, RB_CORE_ENCODING_ERROR, "incompatible string encodings");
        if (id == B_STRING_EQUAL) return rb_builtin_return(s, RB_TRUE);
        result = rb_string_alloc(s,left->length+right->length);
        if (!result) return rb_builtin_fail(s,RB_OOM);
        rb_root_store(s, &f->values[slot+3], rb_heap_value(result));
        result->encoding = !left->length || (left->encoding != right->encoding && (c->flags & 2)) ?
            right->encoding : left->encoding;
        c->cursor = 0; c->stage = 11;
    }
    result = (rb_string *)rb_header_of(f->values[slot+3]);
    end = result->capacity - (uint32_t)c->cursor > 256 ? (uint32_t)c->cursor+256 : result->capacity;
    for (i = (uint32_t)c->cursor; i < end; ++i)
        result->bytes[i] = i < left->length ? left->bytes[i] : right->bytes[i-left->length];
    c->cursor = end; result->length = end;
    return end < result->capacity ? RB_STEP_DISPATCH : rb_builtin_return(s, f->values[slot+3]);
}

static rb_step array_equal(rb_state *s, rb_index frame) {
    rb_fiber *f = s->current; rb_frame *r = &f->frames[frame];
    rb_cont *c = &f->continuations[r->continuation];
    rb_array *a = (rb_array *)rb_header_of(r->self), *b;
    rb_value other = f->values[r->base];
    uint32_t i;
    if (c->stage == 2) return rb_builtin_return(s, boolean(rb_truthy(f->values[r->base+1])));
    if (c->stage == 1) {
        if (!rb_truthy(f->values[r->base+1])) return rb_builtin_return(s, RB_FALSE);
        ++c->cursor;
    } else if (!c->stage) {
        if (r->self == other) return rb_builtin_return(s, RB_TRUE);
        if (!rb_type(other, RB_T_ARRAY)) {
            rb_value selector = rb_intern(s, "to_ary", 6);
            if (selector == RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            if (!rb_lookup(rb_lookup_class(s,other),selector)) return rb_builtin_return(s, RB_FALSE);
            return core_send(s, frame, other, "==", r->self, 1, 2, 0);
        }
        c->stage = 4;
    }
    if (c->stage == 4) {
        /* A repeated active pair closes a recursive structural comparison.
         * Bound ancestry scanning too; deep nested arrays still poll the GC. */
        uint32_t end = frame-(uint32_t)c->limit > 64 ? (uint32_t)c->limit+64 : frame;
        for (i = (uint32_t)c->limit; i < end; ++i) {
            rb_frame *prior = &f->frames[i];
            if ((prior->flags & RB_F_BUILTIN) && prior->method->builtin_id == B_ARRAY_EQUAL &&
                prior->self == r->self && f->values[prior->base] == other)
                return rb_builtin_return(s, RB_TRUE);
        }
        c->limit = end;
        if (end < frame) return RB_STEP_DISPATCH;
        c->stage = 5;
    }
    b = (rb_array *)rb_header_of(other);
    if (a->length != b->length) return rb_builtin_return(s, RB_FALSE);
    if (c->cursor >= a->length) return rb_builtin_return(s, RB_TRUE);
    if (a->items[c->cursor] == b->items[c->cursor]) {
        ++c->cursor; c->stage = 5; return RB_STEP_DISPATCH;
    }
    return core_send(s, frame, a->items[c->cursor], "==", b->items[c->cursor], 1, 1, 0);
}

rb_status rb_array_reserve(rb_state *s, rb_array *a, uint32_t needed) {
    uint32_t cap=a->capacity ? a->capacity : 4; rb_value *items;
    if (needed<=a->capacity) return RB_OK;
    while (cap<needed) { if (cap>UINT32_MAX/2) { cap=needed; break; } cap*=2; }
    items=rb_mem(s,a->items,(size_t)a->capacity*sizeof(*items),(size_t)cap*sizeof(*items));
    if (!items) return RB_OOM;
    a->items=items; a->capacity=cap; return RB_OK;
}

rb_status rb_array_append(rb_state *s, rb_array *a, rb_value value) {
    rb_status status;
    if (a->length==UINT32_MAX) return RB_LIMIT;
    status=rb_array_reserve(s,a,a->length+1);
    if (status!=RB_OK) return status;
    rb_gc_store(s,&a->h,&a->items[a->length],value);
    ++a->length;
    ++a->mutation;
    return RB_OK;
}

/* Each probe starts with the live lookup chain. Only non-default reflection
 * and missing hooks are Ruby callbacks. Reload all slot/owner indices on return. */
static rb_method *probe_body(rb_class *klass, rb_value selector) {
    rb_ancestor *origin=klass->lookup_head; rb_method *m=rb_lookup_chain(&origin,selector);
    return rb_method_body(m,&origin);
}
/* Shared checked zero-argument call. The owning builtin retains the receiver,
 * callback result and saved exception across suspension and vector relocation.
 * RB_UNDEF means absent; nil from an actual method is a result. */
rb_step rb_checked_send(rb_state *s, rb_index frame, rb_value receiver, const char *name) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    uint32_t slot=r->base+r->argc; unsigned argc=2; rb_value sel,key; rb_method *m;
    rb_class *klass=rb_lookup_class(s,receiver); rb_status status=rb_class_prepare(s,klass);
    if (status!=RB_OK) return core_fail(s,status);
    sel=rb_intern(s,name,strlen(name)); if (sel==RB_UNDEF) goto oom;
    if (c->stage==RB_INDEX_PROBE) {
        key=rb_intern(s,"respond_to?",11); if (key==RB_UNDEF) goto oom;
        m=probe_body(klass,key);
        if (m && m->builtin_id!=B_RESPOND_TO) {
            if (m->code) {
                rb_parameters p; status=rb_parameters_read(s,m->code,&p); if (status!=RB_OK) return core_fail(s,status);
                if (p.rest==RB_NO_INDEX && !p.optional && p.pre+p.post==1 && !rb_accepts_keywords(&p)) argc=1;
            }
            f->values[slot+2]=RB_TRUE;
            return core_send(s,frame,receiver,"respond_to?",sel,argc,RB_INDEX_RESPONDED,0);
        }
    } else {
        if (!rb_truthy(f->values[slot])) goto absent;
        c->flags=1; /* A user hook positively claimed this selector. */
    }
    if (c->stage!=RB_INDEX_CLAIMED) {
        if (probe_body(klass,sel)) return core_send(s,frame,receiver,name,RB_NIL,0,RB_INDEX_RESULT,0);
        key=rb_intern(s,"respond_to_missing?",19); if (key==RB_UNDEF) goto oom;
        m=probe_body(klass,key);
        if (m && m->builtin_id!=B_RESPOND_MISSING) {
            f->values[slot+2]=RB_TRUE;
            return core_send(s,frame,receiver,"respond_to_missing?",sel,2,RB_INDEX_CLAIMED,0);
        }
    }
    key=rb_intern(s,"method_missing",14); if (key==RB_UNDEF) goto oom;
    m=probe_body(klass,key);
    if (m && m->builtin_id!=B_METHOD_MISSING) {
        rb_root_store(s,&f->values[slot+3],s->pending_error);
        return core_send(s,frame,receiver,"method_missing",sel,1,c->flags ? RB_INDEX_RESULT : RB_INDEX_SPECULATIVE,0);
    }
absent: f->values[slot]=RB_UNDEF; c->stage=RB_INDEX_RESULT; return RB_STEP_DISPATCH;
oom: return rb_builtin_fail(s,RB_OOM);
}
/* Start/length access, including replacement by the receiver itself. */
static rb_step array_span(rb_state *s,rb_frame *r,int writing) {
    rb_array *a=(rb_array *)rb_header_of(r->self);
    rb_value *args=s->current->values+r->base;
    if (!rb_is_fixnum(args[0]) || !rb_is_fixnum(args[1]))
        return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"integer span required");
    int64_t start=rb_fixnum_get(args[0]),count=rb_fixnum_get(args[1]);
    if (start<0) start+=a->length;
    if (start<0 || count<0 || (!writing && start>a->length))
        return writing ? rb_builtin_error(s,RB_CORE_INDEX_ERROR,"invalid array span") : rb_builtin_return(s,RB_NIL);
    if (start>UINT32_MAX) return core_fail(s,RB_LIMIT);
    uint32_t pos=(uint32_t)start,left=pos<a->length ? a->length-pos : 0;
    uint32_t cut=count<left ? (uint32_t)count : left;
    if (!writing) {
        rb_array *result=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*result),RB_CORE_ARRAY);
        if (!result) return core_fail(s,RB_OOM);
        rb_status status=rb_array_reserve(s,result,cut);
        if (status!=RB_OK) return core_fail(s,status);
        for (uint32_t i=0;i<cut;++i) rb_gc_store(s,&result->h,&result->items[i],a->items[pos+i]);
        result->length=cut;
        return rb_builtin_return(s,rb_heap_value(result));
    }
    if (a->h.flags&RB_OBJ_FROZEN) return rb_builtin_error(s,RB_CORE_FROZEN_ERROR,"can't modify frozen Array");
    rb_value value=args[2];
    rb_array *src=rb_type(value,RB_T_ARRAY) ? (rb_array *)rb_header_of(value) : NULL;
    uint32_t n=src ? src->length : 1,tail=left-cut;
    if (n>UINT32_MAX-pos-tail) return core_fail(s,RB_LIMIT);
    rb_status status=rb_array_reserve(s,a,pos+n+tail);
    if (status!=RB_OK) return core_fail(s,status);
    if (tail) memmove(a->items+pos+n,a->items+pos+cut,tail*sizeof(rb_value));
    while (a->length<pos) a->items[a->length++]=RB_NIL;
    if (src==a) {
        if (n) memmove(a->items+pos,a->items,n*sizeof(rb_value));
    } else for (uint32_t i=0;i<n;++i)
        rb_gc_store(s,&a->h,&a->items[pos+i],src ? src->items[i] : value);
    a->length=pos+n+tail;
    if (rb_gc_marking(s)) for (uint32_t i=pos;i<a->length;++i)
        rb_gc_barrier_value_fast(s,&a->h,a->items[i]);
    ++a->mutation;
    return rb_builtin_return(s,value);
}

static rb_step array_index(rb_state *s, rb_index frame, int writing) {
    static const char *const probes[]={"begin","end","exclude_end?","to_int"};
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    uint32_t base=r->base,slot=base+r->argc; rb_array *a=(rb_array *)rb_header_of(r->self);
    rb_value index=f->values[base],value=f->values[slot]; int64_t n; rb_status status;
    if (c->stage==RB_STORE_FILL) goto fill;
    if (!c->stage && !c->cursor) {
        if (writing && (a->h.flags & RB_OBJ_FROZEN)) goto frozen;
        if (rb_is_fixnum(index)) {
            n=rb_fixnum_get(index);
            if (n>=LONG_MIN/2 && n<=LONG_MAX/2) goto normalized;
        }
    }
    for (;;) {
        rb_step step;
        if (c->stage==RB_INDEX_RESULT || c->stage==RB_INDEX_SPECULATIVE) {
            if (c->cursor==3) {
                if (!rb_is_fixnum(value) && !rb_type(value,RB_T_BIGINT)) goto type;
                index=value; goto numeric;
            }
            if (value==RB_UNDEF) c->cursor=3;
            else if (++c->cursor==3) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"range indexing is not supported");
            c->stage=RB_INDEX_PROBE; c->flags=0;
        }
        if (c->cursor==3 && index==RB_NIL) goto type;
        if (c->cursor==3 && (rb_is_fixnum(index) || rb_type(index,RB_T_BIGINT) ||
            rb_is_flonum(index) || rb_type(index,RB_T_FLOAT))) goto numeric;
        step=rb_checked_send(s,frame,index,probes[c->cursor]);
        if (step!=RB_STEP_DISPATCH) return step;
        value=RB_UNDEF;
    }
numeric: {
        core_magnitude x; uint64_t mag;
        if (!number_magnitude(index,&x)) goto type;
        if (x.special || x.length>2) goto range;
        mag=x.length ? x.limbs[0] : 0; if (x.length==2) mag|=(uint64_t)x.limbs[1]<<32;
        if (mag>(uint64_t)LONG_MAX+(x.sign<0)) goto range;
        n=x.sign<0 && mag ? -(int64_t)(mag-1)-1 : (int64_t)mag;
    }
normalized:
    if (n<0) n+=a->length;
    if (!writing) return rb_builtin_return(s,(uint64_t)n<a->length ? a->items[n] : RB_NIL);
    if (n<0) return rb_builtin_error(s,RB_CORE_INDEX_ERROR,"index too small for array");
    if ((uint64_t)n>=(uint64_t)LONG_MAX/sizeof(rb_value) || (uint64_t)n>=UINT32_MAX)
        return rb_builtin_error(s,RB_CORE_INDEX_ERROR,"index too large for array");
    if (a->h.flags & RB_OBJ_FROZEN) goto frozen;
    if (a->mutation==UINT64_MAX) return core_fail(s,RB_LIMIT);
    status=rb_array_reserve(s,a,(uint32_t)n+1); if (status!=RB_OK) return core_fail(s,status);
    c->limit=(uint32_t)n; c->cursor=a->length; c->stage=RB_STORE_FILL;
fill: {
        uint64_t end=c->cursor+128; if (end>c->limit) end=c->limit;
        while (c->cursor<end) a->items[c->cursor++]=RB_NIL;
        if (c->cursor<c->limit) return RB_STEP_DISPATCH;
        value=f->values[base+1]; rb_gc_store(s,&a->h,&a->items[c->limit],value);
        if (a->length<=c->limit) a->length=(uint32_t)c->limit+1;
        ++a->mutation; return rb_builtin_return(s,value);
    }
type: return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"array index must convert to Integer");
range: return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"index exceeds native range");
frozen: return rb_builtin_error(s,RB_CORE_FROZEN_ERROR,"can't modify frozen Array");
}

rb_value rb_object_text(rb_state *s,rb_value object) {
    rb_class *klass=rb_class_of(s,object); rb_string *name=NULL; char tail[32]; int n;
    rb_string *str; size_t len;
    while (klass && !rb_type(klass->name,RB_T_STRING)) klass=klass->superclass;
    if (klass) name=(rb_string *)rb_header_of(klass->name);
    n=snprintf(tail,sizeof(tail),":0x%" PRIx64 ">",object); if (n<0 || (size_t)n>=sizeof(tail)) return RB_UNDEF;
    len=2+(name ? name->length : 6u)+(size_t)n;
    if (len>UINT32_MAX) return RB_UNDEF;
    str=rb_string_alloc(s,(uint32_t)len); if (!str) return RB_UNDEF;
    str->length=(uint32_t)len; memcpy(str->bytes,"#<",2);
    if (name) memcpy(str->bytes+2,name->bytes,name->length); else memcpy(str->bytes+2,"Object",6);
    memcpy(str->bytes+len-(size_t)n,tail,(size_t)n); return rb_heap_value(str);
}
static rb_value fixnum_to_text(rb_state *s, int64_t val) {
    char buf[24];
    char *p = buf + sizeof(buf);
    uint64_t u = val < 0 ? (uint64_t)(-(val + 1)) + 1u : (uint64_t)val;
    do {
        *--p = (char)('0' + (u % 10u));
        u /= 10u;
    } while (u);
    if (val < 0) *--p = '-';
    return rb_string_new(s, p, (size_t)((buf + sizeof(buf)) - p));
}
static rb_value basic_text(rb_state *s,rb_value v) {
    char buf[64]; int n; uint64_t bits;
    if (rb_type(v,RB_T_STRING)) return v;
    if (v==RB_NIL) return rb_string_new(s,"",0);
    if (v==RB_TRUE) return rb_string_new(s,"true",4);
    if (v==RB_FALSE) return rb_string_new(s,"false",5);
    if (rb_is_symbol(v)) { rb_name *sym=(rb_name *)s->symbols[rb_symbol_index(v)].name; return rb_string_new(s,(const char *)sym->bytes,sym->length); }
    if (rb_is_fixnum(v)) return fixnum_to_text(s,rb_fixnum_get(v));
    else if (rb_type(v,RB_T_BIGINT)) {
        rb_bigint *b=(rb_bigint *)rb_header_of(v); uint32_t k=b->length,i,*limbs; size_t size=(size_t)k*14+2;
        unsigned char *scratch=rb_mem(s,NULL,0,size); size_t at=size; rb_value text;
        if (!scratch) return RB_UNDEF;
        limbs=(uint32_t *)(void *)scratch; memcpy(limbs,b->limbs,(size_t)k*4);
        do { uint64_t rem=0; for (i=k;i;--i) {rem=(rem<<32)|limbs[i-1]; limbs[i-1]=(uint32_t)(rem/10); rem%=10;}
            scratch[--at]=(unsigned char)('0'+rem); while (k && !limbs[k-1]) --k;
        } while (k);
        if (b->sign<0) scratch[--at]='-';
        text=rb_string_new(s,(const char *)scratch+at,size-at); rb_mem(s,scratch,size,0); return text;
    } else if (rb_float_bits(v,&bits)) {
        double x; memcpy(&x,&bits,8);
        if (((bits>>52)&2047u)==2047u) {
            const char *special=bits&RB_FRACTION ? "NaN" : bits&RB_SIGN ? "-Infinity" : "Infinity";
            return rb_string_new(s,special,strlen(special));
        }
        /* Normalize the CRT's separator and exponent width. Pick the shortest
         * precision that round-trips and apply Ruby's fixed/scientific cutoffs. */
        char digits[18],raw[64]; int k=0,exponent=0;
        if (bits&RB_SIGN) x=-x;
        for (int precision=1;precision<=17;++precision) {
            uint64_t round; char *exp; n=snprintf(raw,sizeof(raw),"%.*e",precision-1,x);
            if (n<0 || (size_t)n>=sizeof(raw) || !(exp=strchr(raw,'e'))) return RB_UNDEF;
            exponent=atoi(exp+1); k=0;
            for (const char *ch=raw;ch<exp;++ch) if (*ch>='0' && *ch<='9') digits[k++]=*ch;
            if (k!=precision) return RB_UNDEF;
            memcpy(buf,digits,(size_t)k);n=snprintf(buf+k,sizeof(buf)-(size_t)k,"e%d",exponent-k+1);
            if (n>0 && rb_decimal_bits(buf,(size_t)(k+n),&round) && round==(bits&~RB_SIGN)) break;
        }
        n=0;if (bits&RB_SIGN) buf[n++]='-';
        if (exponent>=15 || exponent< -4) {
            buf[n++]=digits[0];buf[n++]='.';if(k==1) buf[n++]='0';else {memcpy(buf+n,digits+1,(size_t)k-1);n+=k-1;}
            n+=snprintf(buf+n,sizeof(buf)-(size_t)n,"e%+03d",exponent);
        } else {
            int i=0;
            if (exponent<0) buf[n++]='0'; else for (;i<=exponent;++i) buf[n++]=i<k ? digits[i] : '0';
            buf[n++]='.'; for (int j=exponent+1;j<0;++j) buf[n++]='0';
            if (i>=k) buf[n++]='0'; else while(i<k) buf[n++]=digits[i++];
        }
    } else return rb_object_text(s,v);
    return n<0 ? RB_UNDEF : rb_string_new(s,buf,(size_t)n);
}
static rb_value frozen(rb_value self) {
    return boolean(!rb_is_heap(self) || rb_type(self,RB_T_BIGINT) || rb_type(self,RB_T_FLOAT) ||
                   (rb_header_of(self)->flags & RB_OBJ_FROZEN));
}
static rb_value range_part(const rb_range *range, unsigned id) {
    return id==B_RANGE_BEGIN ? range->first : id==B_RANGE_END ? range->last : boolean((int)range->exclusive);
}
static rb_value array_pop(rb_array *a) {
    rb_value value;
    if (!a->length) return RB_NIL;
    value=a->items[--a->length]; ++a->mutation;
    a->items[a->length]=RB_NIL;
    return value;
}
#if RB_FAST_FIXNUM
#include "rb_leaf.inc"
#endif

rb_step rb_core_step(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f = s->current; rb_frame *r = &f->frames[frame];
    rb_cont *c = &f->continuations[r->continuation];
    uint32_t base = r->base, argc = r->argc;
    rb_value self = r->self, other = f->values[base];
    if (id==B_CMP) {
        if (argc!=1) goto arity;
        if (rb_is_fixnum(self) || rb_type(self,RB_T_BIGINT) || rb_is_flonum(self) || rb_type(self,RB_T_FLOAT)) return number_compare(s,frame,id);
        if (rb_type(self,RB_T_STRING) && rb_type(other,RB_T_STRING)) {
            rb_string *a=(rb_string *)rb_header_of(self),*b=(rb_string *)rb_header_of(other); uint32_t n=a->length<b->length ? a->length : b->length;
            int cmp=n ? memcmp(a->bytes,b->bytes,n) : 0; return rb_builtin_return(s,rb_fixnum(cmp ? (cmp>0)-(cmp<0) : (a->length>b->length)-(a->length<b->length)));
        }
        if (self==other) return rb_builtin_return(s,rb_fixnum(0));
        if (c->stage) return rb_builtin_return(s,rb_truthy(f->values[base+argc]) ? rb_fixnum(0) : RB_NIL);
        return core_send(s,frame,self,"==",other,1,1,0);
    }
    if (id>=B_BIT_AND && id<=B_INT_POWER) {
        rb_value v; rb_status status; uint32_t slot=base+argc;
        if (argc!=1) goto arity;
        if (id!=B_INT_POWER) status=rb_integer_bits(s,frame,id,&v);
        else {
            int done,odd; int64_t k;
            if (!rb_is_fixnum(other) || rb_fixnum_get(other)<0) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"nonnegative machine exponent required");
            if (f->values[slot]==RB_NIL) {rb_root_store(s,&f->values[slot],other);f->values[slot+1]=rb_fixnum(1);rb_root_store(s,&f->values[slot+4],self);}
            k=rb_fixnum_get(f->values[slot]); if (!k) return rb_builtin_return(s,f->values[slot+1]);
            odd=(int)(k&1); status=rb_integer_calculate(s,frame,N_MUL,f->values[slot+(odd ? 1 : 4)],f->values[slot+4],&done);
            if (status==RB_OK && done) {rb_root_store(s,&f->values[slot+(odd ? 1 : 4)],f->values[slot+2]); f->values[slot]=rb_fixnum(odd ? k-1 : k/2); c->stage=0;}
            return status==RB_OK ? RB_STEP_DISPATCH : core_fail(s,status);
        }
        return status==RB_OK ? rb_builtin_return(s,v) : core_fail(s,status);
    }
    if (id==B_INTEGER_SUCC) {
        rb_value v;
        if (argc) goto arity;
        v=rb_integer_add(s,self,rb_fixnum(1),0);
        return v==RB_UNDEF ? rb_builtin_fail(s,RB_OOM) : rb_builtin_return(s,v);
    }
    if (id==B_TIMES) {
        if (argc) goto arity;
        if (!rb_type(r->block,RB_T_PROC) && !rb_is_sblock(r->block)) {
            rb_value limit=rb_integer_order(self,rb_fixnum(0))==rb_fixnum(-1) ? rb_fixnum(0) : self;
            rb_value e=rb_enumerator_new(s,self,r->method->selector,RB_NIL,limit,RB_ENUM_FIXED_SIZE);
            return e==RB_UNDEF ? rb_builtin_fail(s,RB_OOM) : rb_builtin_return(s,e);
        }
        if (c->stage==3) {
            if (!rb_truthy(f->values[base])) return rb_builtin_return(s,self);
            goto times_yield;
        }
        if (!c->stage) {
            f->values[base+2]=rb_fixnum(0);
            if (rb_is_fixnum(self) && (rb_fast_flags(s) & RB_FAST_INT_LT)) {
                int64_t n=rb_fixnum_get(self);
                if (n<=0) return rb_builtin_return(s,self);
                c->flags=1; c->cursor=0; c->limit=(uint64_t)n;
            }
        } else if (c->stage==1) {
            if (c->flags==1) {
                ++c->cursor;
                f->values[base+2]=rb_fixnum((int64_t)c->cursor);
            } else {
                rb_value nxt=rb_integer_add(s,f->values[base+2],rb_fixnum(1),0);
                if (nxt==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
                rb_root_store(s,&f->values[base+2],nxt);
            }
        }
        if (rb_fast_flags(s) & RB_FAST_INT_LT) {
            if (c->flags==1) {
                if (c->cursor>=c->limit) return rb_builtin_return(s,self);
            } else if (rb_integer_order(f->values[base+2],self)!=rb_fixnum(-1)) {
                return rb_builtin_return(s,self);
            }
        } else {
            c->flags=0;
            return core_send(s,frame,f->values[base+2],"<",self,1,3,0);
        }
    times_yield:
        rb_root_store(s,&f->values[base],f->values[base+2]);
        c->stage=1;
        return rb_push_iter_block(s,frame,base,1,base+1);
    }
    if (id==B_RANGE_EACH) {
        rb_range *range;
        if (argc) goto arity;
        if (!rb_type(self,RB_T_RANGE)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Range required");
        if (!rb_type(r->block,RB_T_PROC) && !rb_is_sblock(r->block)) {
            rb_value e=rb_enumerator_new(s,self,r->method->selector,RB_NIL,RB_NIL,RB_ENUM_RANGE_SIZE);
            return e==RB_UNDEF ? rb_builtin_fail(s,RB_OOM) : rb_builtin_return(s,e);
        }
        if (c->stage>=10) return rb_range_each_general(s,frame);
        range=(rb_range *)rb_header_of(self);
        if (!c->stage) {
            rb_value first=range->first, last=range->last;
            int int_first=rb_is_fixnum(first) || rb_type(first,RB_T_BIGINT);
            int int_last=last==RB_NIL || rb_is_fixnum(last) || rb_type(last,RB_T_BIGINT);
            if (!int_first || !int_last) return rb_range_each_general(s,frame);
            rb_root_store(s,&f->values[base],first);
            if (rb_is_fixnum(first) && (last==RB_NIL || rb_is_fixnum(last))) {
                int64_t cur=rb_fixnum_get(first);
                if (last!=RB_NIL) {
                    int64_t end_v=rb_fixnum_get(last);
                    if (range->exclusive ? cur>=end_v : cur>end_v) return rb_builtin_return(s,self);
                    c->flags=range->exclusive ? 1u : 0u;
                    c->limit=(uint64_t)end_v;
                } else {
                    c->flags=2u;
                }
                c->cursor=(uint64_t)cur;
            } else {
                c->flags=4u;
                if (last!=RB_NIL) {
                    rb_value ord=rb_integer_order(first,last);
                    if (ord==rb_fixnum(1) || (range->exclusive && ord==rb_fixnum(0)))
                        return rb_builtin_return(s,self);
                }
            }
            c->stage=1;
            return rb_push_iter_block(s,frame,base,1,base+1);
        }
        if (!(c->flags & 4u)) {
            int64_t cur=(int64_t)c->cursor;
            if (c->flags & 2u) {
                if (cur<RB_FIX_MAX) {
                    ++cur; c->cursor=(uint64_t)cur;
                    f->values[base]=rb_fixnum(cur);
                    return rb_push_iter_block(s,frame,base,1,base+1);
                }
                c->flags=4u;
            } else {
                int64_t end_v=(int64_t)c->limit;
                if ((c->flags & 1u) ? (cur+1>=end_v) : (cur>=end_v))
                    return rb_builtin_return(s,self);
                ++cur; c->cursor=(uint64_t)cur;
                f->values[base]=rb_fixnum(cur);
                return rb_push_iter_block(s,frame,base,1,base+1);
            }
        }
        {
            rb_value nxt=rb_integer_add(s,f->values[base],rb_fixnum(1),0);
            if (nxt==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[base],nxt);
            if (range->last!=RB_NIL) {
                rb_value ord=rb_integer_order(nxt,range->last);
                if (ord==rb_fixnum(1) || (range->exclusive && ord==rb_fixnum(0)))
                    return rb_builtin_return(s,self);
            }
            return rb_push_iter_block(s,frame,base,1,base+1);
        }
    }
    if (id==B_ARRAY_MAP) {
        rb_array *a, *res;
        if (argc) goto arity;
        if (!rb_type(self,RB_T_ARRAY)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Array required");
        if (!rb_type(r->block,RB_T_PROC) && !rb_is_sblock(r->block)) {
            rb_value e=rb_enumerator_new(s,self,r->method->selector,RB_NIL,RB_NIL,RB_ENUM_ARRAY_SIZE);
            return e==RB_UNDEF ? rb_builtin_fail(s,RB_OOM) : rb_builtin_return(s,e);
        }
        a=(rb_array *)rb_header_of(self);
        if (!c->stage) {
            res=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*res),RB_CORE_ARRAY);
            if (!res) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[base+2],rb_heap_value(res));
            if (a->length) {
                rb_status st=rb_array_reserve(s,res,a->length);
                if (st!=RB_OK) return core_fail(s,st);
            }
            if (!a->length) return rb_builtin_return(s,f->values[base+2]);
            c->cursor=0; c->stage=1;
            rb_root_store(s,&f->values[base],a->items[0]);
            return rb_push_iter_block(s,frame,base,1,base+1);
        }
        res=(rb_array *)rb_header_of(f->values[base+2]);
        {
            rb_status st=rb_array_append(s,res,f->values[base+1]);
            if (st!=RB_OK) return core_fail(s,st);
        }
        ++c->cursor;
        if (c->cursor>=a->length) return rb_builtin_return(s,f->values[base+2]);
        rb_root_store(s,&f->values[base],a->items[c->cursor]);
        return rb_push_iter_block(s,frame,base,1,base+1);
    }
    if (id>=B_RANGE_INIT && id<=B_RANGE_EXCLUSIVE) {
        rb_range *range;
        if (!rb_type(self,RB_T_RANGE)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Range required");
        range=(rb_range *)rb_header_of(self);
        if (id==B_RANGE_INIT) {
            if (argc<2 || argc>3) goto arity;
            if (range->initialized) return rb_builtin_error(s,RB_CORE_FROZEN_ERROR,"already initialized range");
            if (other!=RB_NIL && f->values[base+1]!=RB_NIL && !(rb_is_fixnum(other) && rb_is_fixnum(f->values[base+1]))) {
                if (!c->stage) return core_send(s,frame,other,"<=>",f->values[base+1],1,1,0);
                if (f->values[base+argc]==RB_NIL) return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"bad value for range");
            }
            rb_gc_store(s,&range->h,&range->first,other); rb_gc_store(s,&range->h,&range->last,f->values[base+1]);
            range->exclusive=argc==3 && rb_truthy(f->values[base+2]); range->initialized=1; range->h.flags|=RB_OBJ_FROZEN;
            return rb_builtin_return(s,self);
        }
        if (argc) goto arity;
        return rb_builtin_return(s,range_part(range,id));
    }
    if (id>=B_RANGE_COVER && id<=B_RANGE_SIZE) return rb_range_step(s,frame,id);
    if (id>=B_COMP_EQ && id<=B_COMP_CLAMP) return rb_comparable_step(s,frame,id);
    if (id>=B_ENUM_FIND && id<=B_ENUM_MAP) return rb_enumerable_step(s,frame,id);
    if (id>=B_ENUM_FIRST && id<B_ENUM_LAST) return rb_enumerator_step(s,frame,id);
    if (id==B_ADD || id==B_SUB || (id>=B_NUMBER_FIRST && id<B_NUMBER_LAST)) return numeric_operation(s,frame,id);
    if (id >= B_KEY_FIRST && id < B_KEY_LAST) return rb_key_step(s, frame, id);
    if (id >= B_HASH_FIRST && id < B_HASH_LAST) return rb_hash_step(s, frame, id);
    if (id==B_ARRAY_AT || id==B_ARRAY_STORE) {
        int writing=id==B_ARRAY_STORE;
        if (argc==2u+writing) return array_span(s,r,writing);
        if (argc!=1u+writing) goto arity;
        return array_index(s,frame,writing);
    }
    if (id <= B_GREATER_EQUAL || id == B_STRING_ADD || id == B_STRING_EQUAL ||
        id == B_ARRAY_APPEND || id == B_ARRAY_EQUAL || id == B_CASE_EQUAL) { if (argc != 1) goto arity; }
    else if (id != B_ARRAY_PUSH && argc) goto arity;
    if (id==B_TO_TEXT) { rb_value v=basic_text(s,self); return v==RB_UNDEF ? rb_builtin_fail(s,RB_OOM) : rb_builtin_return(s,v); }
    if (id==B_CHECK_SPLAT) {
        if (c->stage==RB_INDEX_RESULT || c->stage==RB_INDEX_SPECULATIVE)
            return rb_builtin_return(s,other==RB_UNDEF ? RB_NIL : other);
        return rb_checked_send(s,frame,self,r->call_flags & RB_CALL_TO_HASH ? "to_hash" :
            r->call_flags & RB_CALL_TO_ARY ? "to_ary" : "to_a");
    }
    if (id==B_NIL_TO_A) {
        rb_array *a=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*a),RB_CORE_ARRAY);
        return a ? rb_builtin_return(s,rb_heap_value(a)) : rb_builtin_fail(s,RB_OOM);
    }
    if (id == B_IDENTITY) return rb_builtin_return(s, boolean(self == other));
    if (id == B_FROZEN) return rb_builtin_return(s,frozen(self));
    if (id == B_NOT_EQUAL) {
        if (c->stage) return rb_builtin_return(s, boolean(!rb_truthy(f->values[base+argc])));
        return core_send_sel(s, frame, self, s->core[RB_CORE_EQ_SELECTOR], other, 1, 1);
    }
    if (id == B_CASE_EQUAL) {
        if (self == other) return rb_builtin_return(s, RB_TRUE);
        if (c->stage) return rb_builtin_return(s, boolean(rb_truthy(f->values[base+argc])));
        return core_send_sel(s, frame, self, s->core[RB_CORE_EQ_SELECTOR], other, 1, 1);
    }
    if (id >= B_INTEGER_EQUAL && id <= B_GREATER_EQUAL) return number_compare(s, frame, id);
    if (id >= B_STRING_ADD && id <= B_STRING_EMPTY) return string_operation(s, frame, id);
    if (id == B_ARRAY_EQUAL) return array_equal(s, frame);
    if ((id >= B_ARRAY_PUSH && id <= B_ARRAY_EMPTY) || id == B_ARRAY_CLEAR) {
        rb_array *a = (rb_array *)rb_header_of(self);
        if (id == B_ARRAY_SIZE) return rb_builtin_return(s, rb_fixnum(a->length));
        if (id == B_ARRAY_EMPTY) return rb_builtin_return(s, boolean(!a->length));
        if (a->h.flags & RB_OBJ_FROZEN)
            return rb_builtin_error(s,RB_CORE_FROZEN_ERROR,"can't modify frozen Array");
        if (a->mutation==UINT64_MAX) return core_fail(s,RB_LIMIT);
        if (id == B_ARRAY_CLEAR) {
            /* The collector scans only the live prefix. Sparse stores fill gaps with nil. */
            if (a->length) { a->length=0; ++a->mutation; }
            return rb_builtin_return(s,self);
        }
        if (id == B_ARRAY_APPEND) {
            rb_status status=rb_array_append(s,a,other);
            return status==RB_OK ? rb_builtin_return(s,self) : core_fail(s,status);
        }
        if (id == B_ARRAY_POP) return rb_builtin_return(s,array_pop(a));
        if (argc) {
            uint32_t needed, i; rb_status status;
            if (argc > UINT32_MAX-a->length) return core_fail(s, RB_LIMIT);
            needed=a->length+argc; status=rb_array_reserve(s,a,needed); if (status!=RB_OK) return core_fail(s,status);
            uint32_t end = argc-(uint32_t)c->cursor > 128 ? (uint32_t)c->cursor+128 : argc;
            for (i = (uint32_t)c->cursor; i < end; ++i)
                rb_gc_store(s, &a->h, &a->items[a->length+i], f->values[base+i]);
            c->cursor = end;
            if (end < argc) return RB_STEP_DISPATCH;
            a->length = needed; ++a->mutation;
        }
        return rb_builtin_return(s, self);
    }
    return rb_builtin_error(s, RB_CORE_RUNTIME_ERROR, "unknown core builtin");
arity:
    return rb_builtin_error(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
}
