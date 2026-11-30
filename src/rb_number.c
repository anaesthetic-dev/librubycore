#include "rb_internal.h"

typedef struct magnitude { const uint32_t *p; uint32_t n, small[2]; int sign; } magnitude;
static int unpack(rb_value v, magnitude *m) {
    if (rb_is_fixnum(v)) {
        int64_t n = rb_fixnum_get(v);
        uint64_t u = n < 0 ? (uint64_t)(-(n + 1)) + 1 : (uint64_t)n;
        m->small[0] = (uint32_t)u; m->small[1] = (uint32_t)(u >> 32);
        m->p = m->small; m->n = m->small[1] ? 2 : (m->small[0] ? 1 : 0);
        m->sign = n < 0 ? -1 : (n != 0); return 1;
    }
    if (rb_type(v, RB_T_BIGINT)) {
        rb_bigint *b = (rb_bigint *)rb_header_of(v);
        m->p = b->limbs; m->n = b->length; m->sign = b->sign; return 1;
    }
    return 0;
}
static int compare_magnitude(const magnitude *a, const magnitude *b) {
    uint32_t i;
    if (a->n!=b->n) return a->n>b->n ? 1 : -1;
    for (i=a->n;i-- >0;) if (a->p[i]!=b->p[i]) return a->p[i]>b->p[i] ? 1 : -1;
    return 0;
}
rb_value rb_integer_order(rb_value left, rb_value right) {
    magnitude a,b;
    if (rb_is_fixnum(left) && rb_is_fixnum(right)) {
        int64_t x=rb_fixnum_get(left),y=rb_fixnum_get(right);
        return rb_fixnum((x>y)-(x<y));
    }
    if (!unpack(left,&a) || !unpack(right,&b)) return RB_NIL;
    return rb_fixnum(a.sign!=b.sign ? (a.sign>b.sign ? 1 : -1) : a.sign*compare_magnitude(&a,&b));
}
rb_value rb_integer_literal(rb_state *s, uint64_t n, int negative) {
    rb_bigint *b;
    if (n <= (uint64_t)RB_FIX_MAX + (negative != 0))
        return rb_fixnum(negative ? -(int64_t)n : (int64_t)n);
    b = (rb_bigint *)rb_object_new(s, RB_T_BIGINT, sizeof(*b), RB_CORE_INTEGER);
    if (!b) return RB_UNDEF;
    b->limbs = rb_mem(s, NULL, 0, 8);
    if (!b->limbs) return RB_UNDEF;
    b->limbs[0] = (uint32_t)n; b->limbs[1] = (uint32_t)(n >> 32);
    b->capacity = b->length = 2; b->sign = negative ? -1 : 1;
    return rb_heap_value(b);
}
rb_value rb_integer_add(rb_state *s, rb_value left, rb_value right, int subtract) {
    magnitude a, b;
    rb_bigint *r;
    uint32_t i, n;
    uint64_t carry = 0;
    int cmp = 0, sign;
    if (rb_is_fixnum(left) && rb_is_fixnum(right)) {
        int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right);
        /* Two signed 63-bit operands fit an int64_t sum or difference. */
        int64_t z = subtract ? x-y : x+y;
        if (rb_fix_fits(z)) return rb_fixnum(z);
    }
    if (!unpack(left, &a) || !unpack(right, &b)) {
        rb_fail(s, RB_CORE_TYPE_ERROR, "Integer operand required"); return RB_UNDEF;
    }
    if (subtract) b.sign = -b.sign;
    n = a.n > b.n ? a.n : b.n;
    r = (rb_bigint *)rb_object_new(s, RB_T_BIGINT, sizeof(*r), RB_CORE_INTEGER);
    if (!r) return RB_UNDEF;
    r->limbs = rb_mem(s, NULL, 0, (size_t)(n + 1) * 4);
    if (!r->limbs) return RB_UNDEF;
    r->capacity = n + 1;
    if (a.sign == b.sign) {
        for (i = 0; i < n; ++i) {
            uint64_t sum = carry + (i < a.n ? a.p[i] : 0) + (uint64_t)(i < b.n ? b.p[i] : 0);
            r->limbs[i] = (uint32_t)sum; carry = sum >> 32;
        }
        r->limbs[n] = (uint32_t)carry; r->length = n + (carry != 0); sign = a.sign;
    } else {
        cmp=compare_magnitude(&a,&b);
        sign = cmp >= 0 ? a.sign : b.sign;
        for (i = 0; i < n; ++i) {
            uint64_t x = i < a.n ? a.p[i] : 0, y = i < b.n ? b.p[i] : 0, d;
            if (cmp < 0) { uint64_t t = x; x = y; y = t; }
            d = x - y - carry; carry = x < y + carry; r->limbs[i] = (uint32_t)d;
        }
        r->length = n;
        while (r->length && !r->limbs[r->length - 1]) --r->length;
    }
    r->sign = r->length ? sign : 0;
    if (r->length <= 2) {
        uint64_t u = r->length ? r->limbs[0] : 0;
        if (r->length == 2) u |= (uint64_t)r->limbs[1] << 32;
        if (u <= (uint64_t)RB_FIX_MAX + (sign < 0))
            return rb_fixnum(sign < 0 ? -(int64_t)u : (int64_t)u);
    }
    return rb_heap_value(r);
}

static rb_value integer_finish(rb_bigint *b, int sign) {
    b->sign=b->length ? sign : 0;
    if (b->length<=2) {
        uint64_t u=b->length ? b->limbs[0] : 0;
        if (b->length==2) u|=(uint64_t)b->limbs[1]<<32;
        if (u<=(uint64_t)RB_FIX_MAX+(sign<0)) return rb_fixnum(sign<0 ? -(int64_t)u : (int64_t)u);
    }
    return rb_heap_value(b);
}
static rb_status integer_buffer(rb_state *s, uint64_t capacity, uint32_t slot) {
    rb_bigint *b;
    if (capacity>UINT32_MAX || capacity>SIZE_MAX/sizeof(uint32_t)) return RB_LIMIT;
    b=(rb_bigint *)rb_object_new(s,RB_T_BIGINT,sizeof(*b),RB_CORE_INTEGER);
    if (!b) return RB_OOM;
    rb_root_store(s,&s->current->values[slot],rb_heap_value(b));
    b->limbs=rb_mem(s,NULL,0,(size_t)capacity*sizeof(*b->limbs));
    if (!b->limbs) return RB_OOM;
    b->capacity=(uint32_t)capacity; return RB_OK;
}
/* Base-2^32 schoolbook product and binary restoring division. Each dispatch
 * performs at most 128 limb/state operations, including zeroing, normalization
 * and floor correction. Only the two private, rooted results are mutated. */
rb_status rb_integer_calculate(rb_state *s,rb_index frame,unsigned op,rb_value left,rb_value right,int *done) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    uint32_t slot=r->base+r->argc+2, work=128; magnitude a,b; rb_bigint *q,*rem;
    rb_status status; int product=op==N_MUL, floor=op!=N_REMAINDER;
    *done=0;
    if (!unpack(left,&a) || !unpack(right,&b))
        return rb_fail(s,RB_CORE_TYPE_ERROR,"Integer operands required");
    if (!product && !b.n) return rb_fail(s,RB_CORE_ZERO_DIVISION_ERROR,"divided by 0");
    if (!c->stage) {
        if (product && (!a.n || !b.n)) { f->values[slot] = rb_fixnum(0); *done=1; return RB_OK; }
        if (rb_is_fixnum(left) && rb_is_fixnum(right)) {
            int64_t x=rb_fixnum_get(left), y=rb_fixnum_get(right);
            if (!product) {
                int64_t quotient=x/y, rest=x%y; rb_value value;
                if (floor && rest && ((x<0)!=(y<0))) { --quotient; rest+=y; }
                value=rb_integer_literal(s,quotient<0 ? (uint64_t)-quotient : (uint64_t)quotient,quotient<0);
                if (value==RB_UNDEF) return RB_OOM;
                rb_root_store(s,&f->values[slot],value); f->values[slot+1] = rb_fixnum(rest);
                *done=1; return RB_OK;
            } else {
                uint64_t u=x<0 ? (uint64_t)-x : (uint64_t)x, v=y<0 ? (uint64_t)-y : (uint64_t)y;
                if (u<=UINT64_MAX/v) {
                    rb_value value=rb_integer_literal(s,u*v,(x<0)!=(y<0));
                    if (value==RB_UNDEF) return RB_OOM;
                    rb_root_store(s,&f->values[slot],value); *done=1; return RB_OK;
                }
            }
        }
        status=integer_buffer(s,product ? (uint64_t)a.n+b.n : (uint64_t)a.n+1,slot);
        if (status==RB_OK && !product) status=integer_buffer(s,(uint64_t)b.n+1,slot+1);
        if (status!=RB_OK) return status;
        c->stage=10; c->cursor=c->limit=0; c->child_destination=0;
    }
    q=(rb_bigint *)rb_header_of(f->values[slot]);
    rem=product ? NULL : (rb_bigint *)rb_header_of(f->values[slot+1]);
    while (work--) {
        uint32_t i=c->child_destination; uint64_t x,y;
        switch (c->stage) {
        case 10:
            if (c->cursor<q->capacity) q->limbs[c->cursor++]=0;
            else if (rem && c->cursor<(uint64_t)q->capacity+rem->capacity) rem->limbs[c->cursor++-q->capacity]=0;
            else {
                q->length=q->capacity; c->stage=product ? 11 : 12;
                c->cursor=product ? 0 : (uint64_t)a.n*32;
                if (rem) {
                    rem->length=rem->capacity;
                    if (!c->cursor) c->stage=16;
                    else c->limit=(a.p[(c->cursor-1)/32]>>((c->cursor-1)%32))&1u;
                }
            }
            break;
        case 11: {
            uint32_t row=(uint32_t)c->cursor, col=c->child_destination;
            x=(uint64_t)a.p[row]*b.p[col]+q->limbs[row+col]+c->limit;
            q->limbs[row+col]=(uint32_t)x; c->limit=x>>32;
            if (++c->child_destination==b.n) {
                q->limbs[row+b.n]=(uint32_t)c->limit; c->limit=0;
                c->child_destination=0; ++c->cursor;
            }
            if (c->cursor==a.n) c->stage=20;
            break;
        }
        case 12:
            x=((uint64_t)rem->limbs[i]<<1)|c->limit; rem->limbs[i]=(uint32_t)x; c->limit=x>>32;
            if (++c->child_destination==rem->capacity) c->stage=13;
            break;
        case 13:
            --i; x=rem->limbs[i]; y=i<b.n ? b.p[i] : 0;
            c->child_destination=i;
            if (x>y || (x==y && !i)) {
                c->stage=14; c->child_destination=0; c->limit=0;
                q->limbs[(c->cursor-1)/32]|=UINT32_C(1)<<((c->cursor-1)%32);
            } else if (x<y) c->stage=15;
            break;
        case 14:
            x=rem->limbs[i]; y=(i<b.n ? (uint64_t)b.p[i] : 0)+c->limit;
            rem->limbs[i]=(uint32_t)(x-y); c->limit=x<y;
            if (++c->child_destination==rem->capacity) c->stage=15;
            break;
        case 15:
            if (!--c->cursor) c->stage=16;
            else { c->stage=12; c->child_destination=0; c->limit=(a.p[(c->cursor-1)/32]>>((c->cursor-1)%32))&1u; }
            break;
        case 16:
            if (rem->length && !rem->limbs[rem->length-1]) --rem->length;
            else if (floor && rem->length && a.sign!=b.sign) {
                c->stage=17; c->child_destination=0; c->limit=0; rem->length=rem->capacity;
            } else c->stage=20;
            break;
        case 17:
            x=i<b.n ? b.p[i] : 0; y=(uint64_t)rem->limbs[i]+c->limit;
            rem->limbs[i]=(uint32_t)(x-y); c->limit=x<y;
            if (++c->child_destination==rem->capacity) { c->stage=18; c->child_destination=0; c->limit=1; }
            break;
        case 18:
            x=(uint64_t)q->limbs[i]+c->limit; q->limbs[i]=(uint32_t)x; c->limit=x>>32;
            if (!c->limit || ++c->child_destination==q->capacity) c->stage=19;
            break;
        case 19:
            if (rem->length && !rem->limbs[rem->length-1]) --rem->length; else c->stage=20;
            break;
        case 20:
            if (q->length && !q->limbs[q->length-1]) --q->length;
            else {
                rb_root_store(s,&f->values[slot],integer_finish(q,a.sign*b.sign));
                if (rem) rb_root_store(s,&f->values[slot+1],integer_finish(rem,floor ? b.sign : a.sign));
                *done=1; return RB_OK;
            }
            break;
        default: return RB_LIMIT;
        }
    }
    return RB_OK;
}
static uint32_t twos_word(const magnitude *m,uint32_t i,uint32_t *carry) {
    uint32_t x=i<m->n ? m->p[i] : 0;
    if (m->sign<0) {uint64_t v=(uint64_t)~x+*carry; *carry=(uint32_t)(v>>32); return (uint32_t)v;} return x;
}
rb_status rb_integer_bits(rb_state *s,uint32_t frame,unsigned id,rb_value *out) {
    rb_frame *r=s->current->frames+frame; rb_value other=s->current->values[r->base]; magnitude x,y;
    uint32_t slot=r->base+r->argc+2,n,i,cx=1,cy=1,cr=1; rb_bigint *z; rb_status st; int neg=0;
    if (!unpack(r->self,&x) || !unpack(other,&y)) return rb_fail(s,RB_CORE_TYPE_ERROR,"Integer operand required");
    if (id==B_LSHIFT || id==B_RSHIFT) {
        int left=(id==B_LSHIFT)!=(y.sign<0); uint64_t k=y.n>2 ? UINT64_MAX : (y.n ? y.p[0] : 0) | (y.n==2 ? (uint64_t)y.p[1]<<32 : 0);
        uint64_t words=k/32; unsigned bits=(unsigned)(k%32); int lost=0;
        if (!x.n || !k) {*out=r->self;return RB_OK;}
        if (!left && words>=x.n) {*out=rb_fixnum(x.sign<0 ? -1 : 0);return RB_OK;}
        st=integer_buffer(s,left ? (uint64_t)x.n+words+1 : x.n-words+1,slot); if(st!=RB_OK) return st;
        z=(rb_bigint *)rb_header_of(s->current->values[slot]); n=z->capacity; memset(z->limbs,0,(size_t)n*4); neg=x.sign<0;
        if (left) for (i=0;i<x.n;++i) {uint64_t v=(uint64_t)x.p[i]<<bits;z->limbs[(uint32_t)words+i]|=(uint32_t)v;z->limbs[(uint32_t)words+i+1]=(uint32_t)(v>>32);}
        else {
            for (i=0;i<(uint32_t)words;++i) lost|=x.p[i]!=0;
            if (bits && (x.p[i]&((UINT32_C(1)<<bits)-1))) lost=1;
            for (;i<x.n;++i) z->limbs[i-(uint32_t)words]=(x.p[i]>>bits)|(bits && i+1<x.n ? x.p[i+1]<<(32-bits) : 0);
            if (neg && lost) for (i=0;i<n && !++z->limbs[i];++i) {}
        }
    } else {
        n=x.n>y.n ? x.n : y.n; st=integer_buffer(s,(uint64_t)n+1,slot);if (st!=RB_OK) return st;
        z=(rb_bigint *)rb_header_of(s->current->values[slot]); ++n;
        neg=id==B_BIT_AND ? x.sign<0 && y.sign<0 : id==B_BIT_OR ? x.sign<0 || y.sign<0 : (x.sign<0)!=(y.sign<0);
        for (i=0;i<n;++i) {
            uint32_t a=twos_word(&x,i,&cx),b=twos_word(&y,i,&cy),v=id==B_BIT_AND ? a&b : id==B_BIT_OR ? a|b : a^b;
            if (neg) {uint64_t u=(uint64_t)~v+cr;cr=(uint32_t)(u>>32);v=(uint32_t)u;} z->limbs[i]=v;
        }
    }
    while (n && !z->limbs[n-1]) --n;
    z->length=n; *out=integer_finish(z,neg ? -1 : 1);return RB_OK;
}
