/* Included by rb_core.c so the resumable and synchronous paths can use the
 * same conversion, comparison and storage helpers. No Ruby callbacks here.
 * Decline all guards before allocating, consuming arguments or mutating. */
#define LEAF(family) static int rb_##family##_leaf(rb_state *s, unsigned id, rb_value self, \
    const rb_value *argv, rb_leaf_args call, rb_value *out, uint32_t *effects)

LEAF(object) {
    (void)call; (void)effects;
    if (id==B_FROZEN) *out=frozen(self);
    else if (id==B_MODULE_MATCH) {
        rb_class *mod,*klass;
        if ((!rb_type(self,RB_T_CLASS) && !rb_type(self,RB_T_MODULE)) || rb_type(argv[0],RB_T_CLASS))
            return 0;
        mod=(rb_class *)rb_header_of(self);
        klass=rb_fast_lookup_class(s,argv[0]);
        *out=boolean(klass==mod || rb_class_has(klass,mod));
    } else if (id==B_RESPOND_TO) {
        rb_class *klass; rb_ancestor *origin; rb_method *entry,*body;
        if (!rb_is_symbol(argv[0]) || rb_type(self,RB_T_CLASS)) return 0;
        klass=rb_fast_lookup_class(s,self);
        if (!klass->lookup_head) return 0;
        origin=klass->lookup_head;
        entry=rb_lookup_chain(&origin,argv[0]);
        if (rb_method_body(entry,&origin) && !entry->visibility) { *out=RB_TRUE; return 1; }
        origin=klass->lookup_head;
        entry=rb_lookup_chain(&origin,s->core[RB_CORE_RESPOND_MISSING_SELECTOR]);
        body=rb_method_body(entry,&origin);
        if (body && !body->code && body->builtin_id==B_RESPOND_MISSING) { *out=RB_FALSE; return 1; }
        return 0;
    } else if (id>=B_RANGE_BEGIN && id<=B_RANGE_EXCLUSIVE) {
        if (!rb_type(self,RB_T_RANGE)) return 0;
        *out=range_part((rb_range *)rb_header_of(self),id);
    } else if (id==B_CLASS_OF) {
        rb_class *klass=rb_class_of(s,self);
        while (klass->attached!=RB_NIL) klass=klass->superclass;
        *out=rb_heap_value(klass);
    } else if (id==B_ENUM_NEXT) {
        rb_enumerator *e; rb_array *a;
        if (!rb_type(self,RB_T_ENUMERATOR)) return 0;
        e=(rb_enumerator *)rb_header_of(self);
        if ((e->flags & RB_ENUM_DONE) || !(e->flags & RB_ENUM_HAVE)) return 0;
        a=(rb_array *)rb_header_of(e->peek);
        *out=a->length>1 ? e->peek : a->length ? a->items[0] : RB_NIL;
        e->flags&=~RB_ENUM_HAVE; e->peek=RB_UNDEF;
    } else if (id==B_ENUM_FEED) {
        rb_enumerator *e;
        if (!rb_type(self,RB_T_ENUMERATOR)) return 0;
        e=(rb_enumerator *)rb_header_of(self);
        if (e->flags & RB_ENUM_FEED) return 0;
        rb_gc_store(s,&e->h,&e->feed,argv[0]);
        e->flags|=RB_ENUM_FEED; *out=RB_NIL;
    } else if (id==B_STOP_RESULT) {
        if (!rb_type(self,RB_T_EXCEPTION)) return 0;
        *out=((rb_exception *)rb_header_of(self))->result;
    } else {
        if (!rb_type(self,RB_T_PROC)) return 0;
        *out=id==B_PROC_TO_PROC ? self : boolean(((rb_proc *)rb_header_of(self))->flags & RB_PROC_LAMBDA);
    }
    return 1;
}

static int direct_not_equal(rb_state *s, rb_value self, rb_value other, rb_value *out) {
    /* Integer#== may delegate back to the right operand. */
    if (self==RB_NIL) {
        if (!(rb_fast_flags(s)&RB_FAST_NIL_EQ)) return 0;
    } else if (rb_is_symbol(self)) {
        if (!(rb_fast_flags(s)&RB_FAST_SYM_EQ)) return 0;
    } else if (rb_is_fixnum(self) && (rb_is_fixnum(other) || other==RB_NIL)) {
        unsigned required=RB_FAST_INT_EQ | (other==RB_NIL ? RB_FAST_NIL_EQ : 0);
        if ((rb_fast_flags(s)&required)!=required) return 0;
    } else if (other==RB_NIL && rb_is_heap(self) && !rb_type(self,RB_T_CLASS)) {
        rb_class *klass=rb_header_of(self)->klass;
        rb_ancestor *origin=klass->lookup_head;
        rb_method *entry,*body;
        if (!origin) return 0;
        entry=rb_lookup_chain(&origin,s->core[RB_CORE_EQ_SELECTOR]);
        body=rb_method_body(entry,&origin);
        if (!body || body->code) return 0;
        if (body->builtin_id!=B_IDENTITY &&
            !((rb_fast_flags(s)&RB_FAST_NIL_PURE) &&
              (body->builtin_id==B_STRING_EQUAL || body->builtin_id==B_EQUAL_HASH ||
               body->builtin_id==B_ARRAY_EQUAL)))
            return 0;
        *out=RB_TRUE; return 1;
    } else return 0;
    *out=boolean(self!=other); return 1;
}

LEAF(array) {
    rb_array *a; uint32_t i,cap,argc=call.argc;
    if (!rb_type(self,RB_T_ARRAY)) return 0;
    a=(rb_array *)rb_header_of(self);
    if (id==B_ARRAY_SIZE || id==B_ARRAY_EMPTY) {
        *out=id==B_ARRAY_SIZE ? rb_fixnum(a->length) : boolean(!a->length);
        return 1;
    }
    if (id==B_ARRAY_AT || id==B_ARRAY_STORE) {
        int64_t n;
        if (!rb_is_fixnum(argv[0])) return 0;
        n=rb_fixnum_get(argv[0]);
        if (n<LONG_MIN/2 || n>LONG_MAX/2) return 0;
        if (n<0) n+=a->length;
        if (id==B_ARRAY_AT) {
            *out=(uint64_t)n<a->length ? a->items[n] : RB_NIL;
            return 1;
        }
        /* Leave sparse fills, conversion and storage growth to array_index. */
        if ((uint64_t)n>=a->length || (a->h.flags&RB_OBJ_FROZEN) || a->mutation==UINT64_MAX) return 0;
        *out=argv[1]; rb_gc_store_fast(s,&a->h,&a->items[n],*out); ++a->mutation;
        return 1;
    }
    if ((a->h.flags&RB_OBJ_FROZEN) || a->mutation==UINT64_MAX) return 0;
    if (id==B_ARRAY_POP) { *out=array_pop(a); return 1; }
    assert(id==B_ARRAY_APPEND || id==B_ARRAY_PUSH);
    if (argc>UINT32_MAX-a->length) return 0;
    cap=a->capacity;
    if (rb_array_reserve(s,a,a->length+argc)!=RB_OK) return -1;
    if (cap!=a->capacity) *effects=RB_E_ALLOCATE;
    for (i=0;i<argc;++i) rb_gc_store_fast(s,&a->h,&a->items[a->length+i],argv[i]);
    a->length+=argc; if (argc) ++a->mutation;
    *out=self; return 1;
}

LEAF(string) {
    rb_string *left,*right;
    if (id==B_TO_TEXT) {
        if (rb_type(self,RB_T_STRING)) { *out=self; return 1; }
        if (rb_is_fixnum(self)) {
            *effects=RB_E_ALLOCATE; *out=fixnum_to_text(s,rb_fixnum_get(self));
            return *out==RB_UNDEF ? -1 : 1;
        }
        if (!rb_is_symbol(self) || ((rb_name *)s->symbols[rb_symbol_index(self)].name)->length>256) return 0;
        *effects=RB_E_ALLOCATE; *out=basic_text(s,self);
        return *out==RB_UNDEF ? -1 : 1;
    }
    if (!rb_type(self,RB_T_STRING)) return 0;
    left=(rb_string *)rb_header_of(self);
    if (id==B_BYTESIZE || id==B_STRING_EMPTY) {
        *out=id==B_BYTESIZE ? rb_fixnum(left->length) : boolean(!left->length);
        return 1;
    }
    if (id==B_STRING_EQUAL) {
        if (argv[0]==RB_NIL && (rb_fast_flags(s)&RB_FAST_NIL_PURE)) { *out=RB_FALSE; return 1; }
        if (!rb_type(argv[0],RB_T_STRING)) return 0;
        right=(rb_string *)rb_header_of(argv[0]);
        if (left->length>256 || right->length>256) return 0;
        *out=boolean(rb_eql_string_fast(left,right));
        return 1;
    }
    {
        int ok=rb_string_add_quick(s,self,argv[0],call.flags,out);
        if (ok==2) { *effects=RB_E_ALLOCATE; return 1; }
        return ok;
    }
}

LEAF(bits) {
    int64_t x,y; uint64_t shift;
    (void)s; (void)call; (void)effects;
    if (!rb_is_fixnum(self) || !rb_is_fixnum(argv[0])) return 0;
    if (id==B_BIT_AND || id==B_BIT_OR || id==B_BIT_XOR) {
        /* AND/OR preserve the Fixnum tag, XOR needs it restored. */
        *out=id==B_BIT_AND ? self&argv[0] : id==B_BIT_OR ? self|argv[0] : (self^argv[0])|1u;
        return 1;
    }
    x=rb_fixnum_get(self); y=rb_fixnum_get(argv[0]);
    if (!x || !y) { *out=self; return 1; }
    shift=(uint64_t)(y<0 ? -y : y);
    if ((id==B_LSHIFT)!=(y<0)) {
        uint64_t limit=(uint64_t)RB_FIX_MAX+(x<0);
        if (shift>62 || (uint64_t)(x<0 ? -x : x)>(limit>>shift)) return 0;
        *out=rb_fixnum(x*(INT64_C(1)<<shift));
    } else {
        if (shift>62) shift=62;
        /* Avoid implementation-defined signed right shift for negatives. */
        *out=rb_fixnum(x<0 ? -1-((-1-x)>>shift) : x>>shift);
    }
    return 1;
}

/* Only exactly representable integers may join a floating comparison.
 * Wider mixed pairs retain the general magnitude comparison. */
static int leaf_double(rb_value value, double *out) {
    if (rb_is_fixnum(value)) {
        int64_t n=rb_fixnum_get(value);
        if (n<-INT64_C(9007199254740992) || n>INT64_C(9007199254740992)) return 0;
        *out=(double)n; return 1;
    }
    if (!rb_is_flonum(value) && !rb_type(value,RB_T_FLOAT)) return 0;
    return rb_number_double(value,out);
}

LEAF(compare) {
    rb_value other=argv[0]; double x,y;
    (void)call; (void)effects;
    if (id==B_IDENTITY) { *out=boolean(self==other); return 1; }
    if (id==B_NOT_EQUAL) return direct_not_equal(s,self,other,out);
    if (id==B_CASE_EQUAL) {
        if (self==other) { *out=RB_TRUE; return 1; }
        if (rb_is_symbol(self)) {
            if (!(rb_fast_flags(s)&RB_FAST_SYM_EQ)) return 0;
            *out=RB_FALSE; return 1;
        }
        if (self==RB_NIL) {
            if (!(rb_fast_flags(s)&RB_FAST_NIL_EQ)) return 0;
            *out=RB_FALSE; return 1;
        }
        if (self==RB_TRUE || self==RB_FALSE) {
            if (!(rb_fast_flags(s)&RB_FAST_BOOL_EQ)) return 0;
            *out=RB_FALSE; return 1;
        }
        return 0;
    }
    if (id==B_INTEGER_EQUAL && other==RB_NIL &&
        (rb_is_fixnum(self) || rb_is_flonum(self) || rb_type(self,RB_T_FLOAT))) {
        if (!(rb_fast_flags(s)&RB_FAST_NIL_EQ)) return 0;
        *out=RB_FALSE; return 1;
    }
    if (rb_is_fixnum(self) && rb_is_fixnum(other)) {
        int64_t a=rb_fixnum_get(self),b=rb_fixnum_get(other);
        if (id!=B_CMP) return 0; /* The inline arithmetic guard owns these. */
        *out=rb_fixnum((a>b)-(a<b)); return 1;
    }
    if (!leaf_double(self,&x) || !leaf_double(other,&y)) return 0;
    *out=float_compare(id,x,y); return 1;
}

LEAF(number) {
    uint64_t bits;
    if (call.argc) {
        double x,y;
        if (rb_is_fixnum(self) && rb_is_fixnum(argv[0])) return 0;
        if (!leaf_double(self,&x) || !leaf_double(argv[0],&y)) return 0;
        bits=float_arithmetic(arithmetic_op(id),x,y);
    } else if (id==B_UNARY_PLUS) {
        *out=self; return 1;
    } else if (id==B_NEG) {
        if (!rb_is_fixnum(self) || rb_fixnum_get(self)==RB_FIX_MIN) return 0;
        *out=rb_fixnum(-rb_fixnum_get(self)); return 1;
    } else if (id==B_INTEGER_SUCC) {
        if (!rb_is_fixnum(self) || rb_fixnum_get(self)==RB_FIX_MAX) return 0;
        *out=rb_fixnum(rb_fixnum_get(self)+1); return 1;
    } else if (id==B_TO_FLOAT) {
        double x;
        if (rb_float_bits(self,&bits)) { *out=self; return 1; }
        if (!leaf_double(self,&x)) return 0;
        memcpy(&bits,&x,8);
    } else {
        if (!rb_float_bits(self,&bits)) return 0;
        /* Non-finite and large conversions may raise or build a Bigint. */
        if (id==B_TO_INTEGER && ((bits>>52)&0x7ff)>=1023+62) return 0;
        *out=float_unary(s,id,bits);
        goto result;
    }
    *out=rb_float_new(s,bits);
result:
    if (*out==RB_UNDEF) return -1;
    if (rb_is_heap(*out)) *effects=RB_E_ALLOCATE;
    return 1;
}
#undef LEAF

/* Two bytes per builtin; direct family switch avoids indirect call misses
 * and pointer relocations. A zero mask declines holes in the ID space. */
#define FAMILIES(F) F(object) F(array) F(hash) F(string) F(bits) F(compare) F(number)
#define FAMILY(name) FAMILY_##name,
enum { FAMILIES(FAMILY) FAMILY_COUNT };
#undef FAMILY
_Static_assert(FAMILY_COUNT<=UINT8_MAX,"leaf family width");

#define GROUP(group,rows) rows
#define M(owner,id,text)
#define SMALL 4
enum { LEAF_TEXT=16u };
#define BORROW_TEXT(n) (LEAF_TEXT|(n))
#define L(owner,id,text,n,family) [B_##id]={FAMILY_##family, (n)==SMALL ? 15u : ((n)&LEAF_TEXT)|(1u<<((n)&3u))},
static const struct { uint8_t family,arities; } leaves[B_CORE_LAST]={
#include "rb_boot_methods.def"
};
#undef L
#undef BORROW_TEXT
#undef SMALL
#undef M
#undef GROUP

/* Copy short fragments without reading past either span. For 8..16
 * bytes the two destination stores may overlap, with identical bytes. */
static RB_ALWAYS_INLINE void copy_fragment(unsigned char *dst, const unsigned char *src, uint32_t n) {
    if (n == 1) *dst = *src;
    else if (n >= 8 && n <= 16) {
        memcpy(dst, src, 8);
        memcpy(dst + (n - 8), src + (n - 8), 8);
    } else if (n) memcpy(dst, src, n);
}

int rb_string_add_quick(rb_state *s, rb_value self, rb_value other, uint32_t flags, rb_value *out) {
    rb_string *left = (rb_string *)rb_header_of(self), *right, *result;
    uint32_t l_len, r_len, total;
    if (RB_UNLIKELY(!rb_type(other, RB_T_STRING))) return 0;
    right = (rb_string *)rb_header_of(other);
    l_len = left->length; r_len = right->length;
    if (RB_UNLIKELY(l_len > 256 || r_len > 256 || left->encoding != right->encoding)) return 0;
    total = l_len + r_len;
    /* Only a single-use intermediate produced by the builtin owns its
     * buffer. A Ruby override may have returned an aliased String. */
    if ((flags & RB_TEXT_CONSUME) && (left->flags & RB_STR_TEMPORARY) && total <= left->capacity) {
        if (r_len) copy_fragment(left->bytes + l_len, right->bytes, r_len);
        left->length = total;
        left->flags &= ~(RB_STR_TEMPORARY | RB_STR_HASHED);
        if ((flags & RB_TEXT_PRODUCE) && total < left->capacity) left->flags |= RB_STR_TEMPORARY;
        *out = self;
        return 1;
    }
    {
        uint32_t capacity = total;
        if ((flags & RB_TEXT_PRODUCE) && total <= 256) capacity += 16 - (total & 15u);
        result = rb_string_alloc(s, capacity);
        if (RB_UNLIKELY(!result)) return -1;
        result->encoding = left->encoding;
        copy_fragment(result->bytes, left->bytes, l_len);
        if (r_len) copy_fragment(result->bytes + l_len, right->bytes, r_len);
        result->length = total;
        if (flags & RB_TEXT_CONSUME) left->flags &= ~RB_STR_TEMPORARY;
        if ((flags & RB_TEXT_PRODUCE) && total < result->capacity) result->flags |= RB_STR_TEMPORARY;
        *out = rb_heap_value(result);
        return 2;
    }
}

int rb_leaf_meta(const rb_state *s, unsigned id, uint32_t argc, uint32_t flags, uint8_t *effects, uint8_t *ret_kind) {
    uint8_t eff = RB_LEAF_EFF_READ_ONLY, ret = RB_LEAF_RET_ANY;
    if (id >= B_NATIVE) {
        uint32_t idx = id - B_NATIVE;
        if (!s || idx >= s->native_count || argc > 3 || (flags & RB_ARGS_TEXT)) return 0;
        const rb_native_entry *ne = &s->natives[idx];
        if (!ne->leaf_flags || argc < ne->min_argc || argc > ne->max_argc) return 0;
        if (ne->leaf_flags & RB_LEAF_MAY_ALLOC) eff |= RB_LEAF_EFF_MAY_ALLOC;
        if (ne->leaf_flags & RB_LEAF_MUTATES_SELF) eff |= RB_LEAF_EFF_MUTATES;
        if (ne->leaf_flags & RB_LEAF_INVALIDATES) eff |= RB_LEAF_EFF_INVALIDATE;
        if (effects) *effects = eff;
        if (ret_kind) *ret_kind = ne->leaf_ret <= RB_LEAF_RET_FLOAT ? ne->leaf_ret : RB_LEAF_RET_ANY;
        return 1;
    }
    if (id == B_FIBER_ALIVE) {
        if (argc || (flags & RB_ARGS_TEXT)) return 0;
        if (effects) *effects = RB_LEAF_EFF_READ_ONLY;
        if (ret_kind) *ret_kind = RB_LEAF_RET_BOOL;
        return 1;
    }
    if (id >= B_CORE_LAST || argc > 3) return 0;
    {
        uint8_t arities = leaves[id].arities;
        if (!(arities & (1u << argc)) || ((flags & RB_ARGS_TEXT) && !(arities & LEAF_TEXT)))
            return 0;
    }
    switch (id) {
    case B_FROZEN: case B_MODULE_MATCH: case B_RESPOND_TO: case B_PROC_LAMBDA_P:
    case B_STRING_EMPTY: case B_HASH_EMPTY:
    case B_FLOAT_ZERO: case B_FLOAT_NAN: case B_FLOAT_FINITE: case B_FLOAT_INFINITE:
    case B_FLOAT_POSITIVE: case B_FLOAT_NEGATIVE:
        ret = RB_LEAF_RET_BOOL;
        break;
    case B_IDENTITY: case B_NOT_EQUAL: case B_INTEGER_EQUAL: case B_CASE_EQUAL:
    case B_LESS: case B_LESS_EQUAL: case B_GREATER: case B_GREATER_EQUAL:
    case B_STRING_EQUAL: case B_ARRAY_EMPTY: case B_HASH_KEY: case B_RANGE_EXCLUSIVE:
        eff = RB_LEAF_HAS_QUICKEN;
        ret = RB_LEAF_RET_BOOL;
        break;
    case B_NEG: case B_INTEGER_SUCC: case B_LSHIFT: case B_RSHIFT:
        ret = RB_LEAF_RET_FIXNUM;
        break;
    case B_BIT_AND: case B_BIT_OR: case B_BIT_XOR:
    case B_BYTESIZE: case B_ARRAY_SIZE: case B_HASH_SIZE: case B_TO_INTEGER:
        eff = RB_LEAF_HAS_QUICKEN;
        ret = RB_LEAF_RET_FIXNUM;
        break;
    case B_CMP: case B_CLASS_OF:
    case B_STOP_RESULT: case B_PROC_TO_PROC: case B_UNARY_PLUS:
        break;
    case B_ARRAY_AT: case B_HASH_GET: case B_RANGE_BEGIN: case B_RANGE_END:
        eff = RB_LEAF_HAS_QUICKEN;
        break;
    case B_TO_TEXT:
        eff = RB_LEAF_EFF_MAY_ALLOC;
        ret = RB_LEAF_RET_STRING;
        break;
    case B_FLOAT_DIV: case B_FLOAT_NEG:
        eff = RB_LEAF_EFF_MAY_ALLOC;
        ret = RB_LEAF_RET_FLOAT;
        break;
    case B_ADD: case B_SUB: case B_INTEGER_MUL: case B_INTEGER_DIVIDE:
    case B_FLOAT_ADD: case B_FLOAT_SUB: case B_FLOAT_MUL: case B_FLOAT_ABS: case B_TO_FLOAT:
        eff = RB_LEAF_EFF_MAY_ALLOC | RB_LEAF_HAS_QUICKEN;
        ret = RB_LEAF_RET_FLOAT;
        break;
    case B_ENUM_NEXT: case B_ENUM_FEED:
        eff = RB_LEAF_EFF_MUTATES;
        break;
    case B_ARRAY_STORE: case B_ARRAY_POP: case B_HASH_DELETE:
        eff = RB_LEAF_EFF_MUTATES | RB_LEAF_HAS_QUICKEN;
        break;
    case B_STRING_ADD:
        eff = RB_LEAF_EFF_MAY_ALLOC | RB_LEAF_EFF_MUTATES | RB_LEAF_HAS_QUICKEN;
        ret = RB_LEAF_RET_STRING;
        break;
    case B_ARRAY_PUSH: case B_ARRAY_APPEND: case B_HASH_SET:
        eff = RB_LEAF_EFF_MAY_ALLOC | RB_LEAF_EFF_MUTATES | RB_LEAF_HAS_QUICKEN;
        break;
    default:
        eff = RB_LEAF_EFF_MAY_ALLOC | RB_LEAF_EFF_MUTATES | RB_LEAF_EFF_INVALIDATE;
        break;
    }
    if (effects) *effects = eff;
    if (ret_kind) *ret_kind = ret;
    return 1;
}

int rb_leaf_call(rb_state *s, unsigned id, rb_value self, uint32_t args,
                 rb_leaf_args call, rb_value *out, uint32_t *effects) {
    const rb_value *argv; uint32_t argc=call.argc; uint8_t arities;
    if (id>=B_NATIVE) {
        uint32_t idx=id-B_NATIVE, i, cap0;
        rb_native_entry native;
        rb_handle_scope roots;
        rb_handle receiver, hargs[3], output={0};
        rb_value saved_err, result=RB_NIL;
        rb_status status;
        if (idx>=s->native_count || (s->flags & (RB_STRESS|RB_IN_LEAF|RB_IN_ALLOCATOR)) ||
            s->api_depth>=32 || argc>3 || (call.flags & RB_ARGS_TEXT))
            return 0;
        native=s->natives[idx];
        if (!native.leaf_flags || argc<native.min_argc || argc>native.max_argc) return 0;
        if (native.native_flags & RB_NATIVE_PRIMITIVE) {
            const rb_leaf_primitive *p=native.context;
            rb_value v=p->apply(self,s->current->values+args,argc);
            if (v!=RB_UNDEF) {
                *out=v;
                *effects=0;
                return 1;
            }
        }
        saved_err=s->pending_error;
        cap0=s->root_capacity;
        status=rb_scope_open(s,&roots);
        if (status!=RB_OK) return status==RB_OOM ? -1 : 0;
        status=rb_handle_push(&roots,self,&receiver);
        for (i=0; status==RB_OK && i<argc; ++i)
            status=rb_handle_push(&roots,s->current->values[args+i],&hargs[i]);
        if (status==RB_OK) {
            s->flags|=RB_IN_LEAF;
            ++s->api_depth;
            status=native.function(&roots,receiver,argc,hargs,&output,native.context);
            --s->api_depth;
            s->flags&=~RB_IN_LEAF;
        }
        if (status==RB_OK && s->current->transfer.kind==RB_X_NONE)
            status=rb_handle_get(&roots,output,&result);
        s->root_count=roots.base; s->scope_token=roots.previous_token; s->scope_depth=roots.depth-1;
        if (status==RB_OK && s->current->transfer.kind==RB_X_NONE) {
            *out=result;
            *effects=((native.leaf_flags & RB_LEAF_MAY_ALLOC) || s->root_capacity!=cap0) ? RB_E_ALLOCATE : 0u;
            return 1;
        }
        if (status==RB_OOM) return -1;
        s->pending_error=saved_err;
        return 0;
    }
    if (id==B_FIBER_ALIVE && !argc && !(call.flags & RB_ARGS_TEXT) && rb_type(self,RB_T_FIBER)) {
        *effects=0;
        *out=((const rb_fiber *)rb_header_of(self))->status==RB_FIBER_DEAD ? RB_FALSE : RB_TRUE;
        return 1;
    }
    if (id>=B_CORE_LAST || argc>3) return 0;
    arities=leaves[id].arities;
    if (!(arities & (1u<<argc)) || ((call.flags & RB_ARGS_TEXT) && !(arities & LEAF_TEXT))) return 0;
    argv=argc ? s->current->values+args : NULL;
    *effects=0;
    switch (leaves[id].family) {
#define DISPATCH(name) case FAMILY_##name: return rb_##name##_leaf(s,id,self,argv,call,out,effects);
    FAMILIES(DISPATCH)
#undef DISPATCH
    default: return 0;
    }
}
#undef FAMILIES
