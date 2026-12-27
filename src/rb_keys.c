#include "rb_internal.h"

static rb_step key_fail(rb_state *s, rb_status status) {
    if (status==RB_LIMIT) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"key operation resource limit exceeded");
    return rb_builtin_fail(s,status);
}
static uint64_t mix(uint64_t hash, uint64_t part) {
    hash ^= part + UINT64_C(0x9e3779b97f4a7c15);
    hash = (hash << 13) | (hash >> 51);
    return hash * UINT64_C(0x100000001b3);
}
static rb_step hash_result(rb_state *s, uint64_t hash) {
    return rb_builtin_return(s,rb_fixnum((int64_t)rb_hash_finalize(hash)));
}
static inline uint64_t hash_bytes_chunk(uint64_t hash, const unsigned char *p, uint32_t len, unsigned *high) {
    uint64_t hi = 0;
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        hi |= w;
        hash = mix(hash, w);
        p += 8;
        len -= 8;
    }
    if (len) {
        uint64_t tail = 0;
        if (len >= 4) {
            uint32_t v;
            memcpy(&v, p, 4);
            tail = v;
            p += 4;
            len -= 4;
            if (len) {
                uint32_t shift = 32;
                while (len--) { tail |= (uint64_t)(*p++) << shift; shift += 8; }
            }
        } else {
            uint32_t shift = 0;
            while (len--) { tail |= (uint64_t)(*p++) << shift; shift += 8; }
        }
        hi |= tail;
        hash = mix(hash, tail);
    }
    if (hi & UINT64_C(0x8080808080808080)) *high = 1;
    return hash;
}
static inline uint32_t string_hash32(uint64_t raw) {
    uint64_t f = rb_hash_finalize(raw);
    return (uint32_t)(f ^ (f >> 32));
}
static inline uint64_t string_hash_from32(uint32_t h32) {
    return rb_hash_finalize((uint64_t)h32 * UINT64_C(0x9e3779b97f4a7c15));
}
uint64_t rb_hash_string_code(const rb_string *a) {
    uint64_t hash; unsigned high=0; uint32_t h32;
    if (a->flags & RB_STR_INTERNED) return ((const rb_fstring *)a)->hash;
    if (a->flags & RB_STR_HASHED) return string_hash_from32(a->cached_hash);
    hash=mix(13,a->length);
    hash=hash_bytes_chunk(hash,a->bytes,a->length,&high);
    hash=mix(hash,high ? a->encoding : 0);
    h32=string_hash32(hash);
    if (!(a->flags & RB_STR_STATIC_BYTES)) {
        ((rb_string *)a)->cached_hash=h32;
        ((rb_string *)a)->flags|=RB_STR_HASHED;
    }
    return string_hash_from32(h32);
}
static void link_fstring(rb_fstring **buckets, uint32_t capacity, rb_fstring *v) {
    v->prev=&buckets[v->hash & (capacity-1)];
    v->next=*v->prev; *v->prev=v;
    if (v->next) v->next->prev=&v->next;
}
/* Canonical plain frozen keys. Buckets own no Ruby references. A sweep
 * unlinks a dead entry in constant time, even after a table resize. */
static rb_value intern_key(rb_state *s, const rb_string *source, uint64_t hash, rb_fstring *copy) {
    uint32_t cap=s->fstring_capacity,n=source->length,i;
    rb_fstring *v;
    if (cap) for (v=s->fstrings[hash & (cap-1)];v;v=v->next) {
        if (s->gc.phase==RB_GC_SWEEP && v->text.h.epoch!=s->gc.epoch) continue;
        if (v->hash==hash && v->text.encoding==source->encoding && v->text.length==n &&
            (!n || !memcmp(v->text.bytes,source->bytes,n))) {
            rb_publish(s,&v->text.h);
            return rb_heap_value(v);
        }
    }
    v=copy ? copy : rb_fstring_alloc(s,n);
    if (!v) return RB_UNDEF;
    if (s->fstring_count==cap && cap<=UINT32_MAX/2) {
        uint32_t size=cap ? cap*2 : 16;
        rb_fstring **buckets=rb_mem(s,NULL,0,(size_t)size*sizeof(*buckets));
        if (!buckets) return RB_UNDEF;
        memset(buckets,0,(size_t)size*sizeof(*buckets));
        for (i=0;i<cap;++i) {
            rb_fstring *entry=s->fstrings[i];
            while (entry) {
                rb_fstring *next=entry->next;
                link_fstring(buckets,size,entry); entry=next;
            }
        }
        if (cap) rb_mem(s,s->fstrings,(size_t)cap*sizeof(*buckets),0);
        s->fstrings=buckets; s->fstring_capacity=cap=size;
    }
    if (!copy && n) memcpy(v->text.bytes,source->bytes,n);
    v->text.length=n; v->text.encoding=source->encoding; v->hash=hash;
    v->text.h.flags|=RB_OBJ_FROZEN; v->text.flags|=RB_STR_INTERNED;
    link_fstring(s->fstrings,cap,v); ++s->fstring_count;
    return rb_heap_value(v);
}

rb_value rb_frozen_string(rb_state *s, const rb_string *source, uint64_t hash) {
    return intern_key(s,source,hash,NULL);
}
/* The Hash probe is complete. Reuse its cursor and child slot to hash
 * each copied chunk independently of a possibly overridden String#hash.
 * Publish the candidate only after the final chunk, checking for a live
 * canonical key again at that point. Subclasses keep their own class. */
rb_value rb_string_key_step(rb_state *s, const rb_string *source, rb_cont *c, rb_value *slot) {
    int plain=source->h.klass==(rb_class *)rb_header_of(s->core[RB_CORE_STRING]);
    rb_string *copy;
    uint32_t chunk,end;
    unsigned high=0;
    if (c->stage!=4) {
        if (plain && source->length<=256) return rb_frozen_string(s,source,rb_hash_string_code(source));
        copy=plain ? (rb_string *)rb_fstring_alloc(s,source->length) : rb_string_alloc(s,source->length);
        if (!copy) return RB_UNDEF;
        rb_root_store(s,slot,rb_heap_value(copy));
        rb_gc_link(s,&copy->h,(rb_header *)source->h.klass); copy->h.klass=source->h.klass;
        copy->encoding=source->encoding; copy->h.flags|=RB_OBJ_FROZEN;
        c->cursor=mix(13,source->length); c->child_destination=0; c->stage=4;
    }
    copy=(rb_string *)rb_header_of(*slot);
    chunk=source->length-copy->length>256 ? 256 : source->length-copy->length;
    end=copy->length+chunk;
    if (chunk) {
        memcpy(copy->bytes+copy->length,source->bytes+copy->length,chunk);
        c->cursor=hash_bytes_chunk(c->cursor,source->bytes+copy->length,chunk,&high);
        if (high) c->child_destination=source->encoding;
    }
    copy->length=end;
    if (end<source->length) return RB_NIL;
    if (!plain) return *slot;
    c->cursor=mix(c->cursor,c->child_destination);
    return intern_key(s,copy,string_hash_from32(string_hash32(c->cursor)),(rb_fstring *)copy);
}
int rb_eql_string(const rb_string *a, const rb_string *b) {
    unsigned high=0; uint32_t i;
    if (a->length!=b->length) return 0;
    if (a->encoding==b->encoding) return !a->length || memcmp(a->bytes,b->bytes,a->length)==0;
    for (i=0;i<a->length;++i) {
        unsigned char byte=a->bytes[i];
        if (byte>=128) high=1;
        if (byte!=b->bytes[i]) return 0;
    }
    return !high;
}
uint64_t rb_hash_integer_code(rb_value value) {
    rb_bigint *b; uint64_t n;
    if (rb_is_fixnum(value)) return (uint64_t)rb_fixnum_get(value);
    b=(rb_bigint *)rb_header_of(value); n=b->length ? b->limbs[0] : 0;
    if (b->length>1) n|=(uint64_t)b->limbs[1]<<32;
    return b->sign<0 ? UINT64_C(0)-n : n;
}
static int integer(rb_value v) { return rb_is_fixnum(v) || rb_type(v,RB_T_BIGINT); }
static uint32_t magnitude(rb_value value, uint32_t small[2], const uint32_t **limbs, int *sign) {
    if (rb_is_fixnum(value)) {
        int64_t n=rb_fixnum_get(value); uint64_t u=n<0 ? (uint64_t)(-(n+1))+1 : (uint64_t)n;
        small[0]=(uint32_t)u; small[1]=(uint32_t)(u>>32); *limbs=small;
        *sign=n<0 ? -1 : n!=0; return small[1] ? 2u : u!=0;
    } else {
        rb_bigint *b=(rb_bigint *)rb_header_of(value); *limbs=b->limbs; *sign=b->sign; return b->length;
    }
}
/* -1 continues the bounded scan, 0 completes it, 1 closes recursion.
 * A cycle makes every enclosing Array/Hash hash invocation coarse, including
 * acyclic prefixes and mixed container graphs. Equality closes active pairs. */
static int key_recursive(rb_state *s, rb_index frame, unsigned id, int hashing) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    uint32_t i,end=frame-(uint32_t)c->limit>64 ? (uint32_t)c->limit+64 : frame;
    for (i=(uint32_t)c->limit;i<end;++i) {
        rb_frame *p=&f->frames[i]; unsigned prior;
        if (!(p->flags & RB_F_BUILTIN)) continue;
        prior=p->method->builtin_id;
        if (hashing ? (prior!=B_HASH_ARRAY && prior!=B_HASH_CONTENT) : prior!=id) continue;
        if (c->stage==6) f->continuations[p->continuation].flags|=1u;
        else if (p->self==r->self && (hashing || f->values[p->base]==f->values[r->base])) {
            if (!hashing) return 1;
            c->stage=6; c->limit=0; return -1;
        }
    }
    c->limit=end;
    return end<frame ? -1 : c->stage==6;
}
static rb_step array_key(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    rb_array *a=(rb_array *)rb_header_of(r->self), *b=NULL;
    uint32_t slot=r->base+r->argc;
    int hashing=id==B_HASH_ARRAY;
    rb_value other=hashing ? RB_NIL : f->values[r->base];
    if (!hashing) {
        if (r->self==other) return rb_builtin_return(s,RB_TRUE);
        if (!rb_type(other,RB_T_ARRAY)) return rb_builtin_return(s,RB_FALSE);
        b=(rb_array *)rb_header_of(other);
    }
    if (!c->stage) c->stage=5;
    if (c->stage==5 || c->stage==6) {
        int recursive=key_recursive(s,frame,id,hashing);
        if (recursive<0) return RB_STEP_DISPATCH;
        if (recursive) return hashing ? hash_result(s,UINT64_C(0x7265637572736976)) : rb_builtin_return(s,RB_TRUE);
        c->stage=10; c->limit=mix(17,a->length);
    }
    if (c->stage==1 || c->stage==2) {
        rb_value v=f->values[slot];
        if (!hashing) { if (!rb_truthy(v)) return rb_builtin_return(s,RB_FALSE); }
        else {
            if (!integer(v)) {
                rb_value selector;
                if (c->stage==2) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"hash must return Integer");
                selector=rb_intern(s,"to_int",6);
                if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
                if (!rb_lookup(rb_lookup_class(s,v),selector)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"hash must return Integer");
                return rb_hash_callback(s,frame,v,"to_int",RB_NIL,0,2);
            }
            c->limit=mix(c->limit,rb_hash_integer_code(v));
        }
        ++c->cursor; c->stage=10;
    }
    if (!hashing && a->length!=b->length) return rb_builtin_return(s,RB_FALSE);
    if (c->cursor>=a->length) return hashing ?
        hash_result(s,c->flags & 1u ? UINT64_C(0x7265637572736976) : c->limit) : rb_builtin_return(s,RB_TRUE);
    if (!hashing && a->items[c->cursor]==b->items[c->cursor]) {
        ++c->cursor; return RB_STEP_DISPATCH;
    }
    return rb_hash_callback(s,frame,a->items[c->cursor],hashing ? "hash" : "eql?",
                    hashing ? RB_NIL : b->items[c->cursor],hashing ? 0u : 1u,1);
}
static rb_step hash_key(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    rb_hash *a=(rb_hash *)rb_header_of(r->self); rb_table *t=a->table;
    uint32_t slot=r->base+r->argc,work=128; int hashing=id==B_HASH_CONTENT;
    rb_value other=hashing ? RB_NIL : f->values[r->base];
    if (!c->stage) {
        uint32_t alive = rb_hash_live(a);
        if (!hashing) {
            rb_hash *b;
            if (r->self==other) return rb_builtin_return(s,RB_TRUE);
            if (!rb_type(other,RB_T_HASH)) {
                rb_value name=rb_intern(s,"to_hash",7);
                if (name==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
                if (!rb_lookup(rb_lookup_class(s,other),name)) return rb_builtin_return(s,RB_FALSE);
                return rb_hash_callback(s,frame,other,id==B_EQUAL_HASH ? "==" : "eql?",r->self,1,22);
            }
            b=(rb_hash *)rb_header_of(other);
            if (alive!=rb_hash_live(b)) return rb_builtin_return(s,RB_FALSE);
            if (!alive) return rb_builtin_return(s,RB_TRUE);
            if ((a->flags ^ b->flags) & RB_HASH_IDENTITY) return rb_builtin_return(s,RB_FALSE);
        } else if (!alive) return hash_result(s,mix(23,0));
        if (!t && a->small_len) {
            if (rb_hash_promote(s,a)!=RB_OK) return rb_builtin_fail(s,RB_OOM);
            t=a->table;
        }
        c->stage=5;
    }
    if (c->stage==22) return rb_builtin_return(s,rb_truthy(f->values[slot]) ? RB_TRUE : RB_FALSE);
    if (c->stage==5 || c->stage==6) {
        int recursive=key_recursive(s,frame,id,hashing);
        if (recursive<0) return RB_STEP_DISPATCH;
        if (recursive) return hashing ? hash_result(s,UINT64_C(0x7265637572736976)) : rb_builtin_return(s,RB_TRUE);
        if (a->iterators==UINT32_MAX) return key_fail(s,RB_LIMIT);
        ++a->iterators; r->flags|=RB_F_HASH_ITERATION;
        rb_root_store(s,&f->values[slot+3],rb_heap_value(t)); c->stage=10; c->limit=mix(23,t->live);
    }
    if (hashing && c->stage>=1 && c->stage<=4) {
        rb_value code=f->values[slot];
        if (!integer(code)) {
            rb_value name;
            if (!(c->stage & 1u)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"hash must return Integer");
            name=rb_intern(s,"to_int",6);
            if (name==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            if (!rb_lookup(rb_lookup_class(s,code),name)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"hash must return Integer");
            return rb_hash_callback(s,frame,code,"to_int",RB_NIL,0,c->stage+1u);
        }
        if (c->stage<=2) {
            rb_root_store(s,&f->values[slot+2],code);
            return rb_hash_callback(s,frame,f->values[slot+5],"hash",RB_NIL,0,3);
        }
        c->limit^=mix(rb_hash_integer_code(f->values[slot+2]),rb_hash_integer_code(code)); c->stage=10;
    }
    if (c->stage==20) {
        rb_value value=f->values[slot];
        if (value==RB_UNDEF) return rb_builtin_return(s,RB_FALSE);
        if (value!=f->values[slot+5]) return rb_hash_callback(s,frame,f->values[slot+5],id==B_EQUAL_HASH ? "==" : "eql?",value,1,21);
        c->stage=10;
    }
    if (c->stage==21) {
        if (!rb_truthy(f->values[slot])) return rb_builtin_return(s,RB_FALSE);
        c->stage=10;
    }
    if (t && f->values[slot+3]==rb_heap_value(t)) {
        while (c->cursor<t->used && work--) {
            rb_entry *e=&t->entries[c->cursor++]; rb_step step;
            if (!e->state) continue;
            rb_root_store(s,&f->values[slot+4],e->key); rb_root_store(s,&f->values[slot+5],e->value);
            if (hashing) return rb_hash_callback(s,frame,e->key,"hash",RB_NIL,0,1);
            step=rb_hash_callback(s,frame,other,"[]",e->key,1,20);
            if (step==RB_STEP_CALL) f->request.call_flags|=RB_CALL_HASH_PROBE;
            return step;
        }
        if (c->cursor<t->used) return RB_STEP_DISPATCH;
    }
    return hashing ? hash_result(s,c->flags & 1u ? UINT64_C(0x7265637572736976) : c->limit) : rb_builtin_return(s,RB_TRUE);
}
rb_step rb_key_step(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    rb_value self=r->self, other=f->values[r->base]; int hashing=id<=B_HASH_CONTENT;
    uint32_t i,end;
    if (r->argc!=(hashing ? 0u : 1u)) return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"wrong number of arguments");
    if (id==B_HASH_IDENTITY) return rb_builtin_return(s,rb_fixnum((int64_t)rb_hash_symbol_code(self)));
    if (id==B_HASH_CONTENT || id==B_EQL_HASH || id==B_EQUAL_HASH) return hash_key(s,frame,id);
    if (id==B_HASH_ARRAY || id==B_EQL_ARRAY) return array_key(s,frame,id);
    if (id==B_HASH_INTEGER || id==B_EQL_INTEGER) {
        uint32_t as[2],bs[2],an,bn=0; const uint32_t *a,*b=NULL; int sa,sb=0;
        if (hashing && rb_is_fixnum(self))
            return rb_builtin_return(s,rb_fixnum((int64_t)rb_hash_fixnum_code(self)));
        if (!hashing && !integer(other)) return rb_builtin_return(s,RB_FALSE);
        an=magnitude(self,as,&a,&sa);
        if (!hashing) {
            bn=magnitude(other,bs,&b,&sb);
            if (sa!=sb || an!=bn) return rb_builtin_return(s,RB_FALSE);
        }
        if (!c->stage) { c->stage=1; c->limit=mix(mix(11,(uint64_t)sa),an); }
        end=an-(uint32_t)c->cursor>128 ? (uint32_t)c->cursor+128 : an;
        for (i=(uint32_t)c->cursor;i<end;++i) {
            if (hashing) c->limit=mix(c->limit,a[i]);
            else if (a[i]!=b[i]) return rb_builtin_return(s,RB_FALSE);
        }
        c->cursor=end;
        if (end<an) return RB_STEP_DISPATCH;
        return hashing ? hash_result(s,c->limit) : rb_builtin_return(s,RB_TRUE);
    }
    if (id==B_HASH_STRING || id==B_EQL_STRING) {
        rb_string *a=(rb_string *)rb_header_of(self), *b=NULL;
        if (hashing && !c->stage) {
            if (a->flags & RB_STR_INTERNED)
                return rb_builtin_return(s,rb_fixnum((int64_t)((const rb_fstring *)a)->hash));
            if (a->flags & RB_STR_HASHED)
                return rb_builtin_return(s,rb_fixnum((int64_t)string_hash_from32(a->cached_hash)));
        }
        if (!hashing) {
            if (!rb_type(other,RB_T_STRING)) return rb_builtin_return(s,RB_FALSE);
            b=(rb_string *)rb_header_of(other);
            if (a->length!=b->length) return rb_builtin_return(s,RB_FALSE);
        }
        if (!c->stage) { c->stage=1; c->limit=mix(13,a->length); }
        end=a->length-(uint32_t)c->cursor>256 ? (uint32_t)c->cursor+256 : a->length;
        if (hashing) {
            unsigned high=0;
            c->limit=hash_bytes_chunk(c->limit,a->bytes+(uint32_t)c->cursor,end-(uint32_t)c->cursor,&high);
            if (high) c->flags|=1u;
        } else {
            for (i=(uint32_t)c->cursor;i<end;++i) {
                if (a->bytes[i]>=128) c->flags|=1u;
                if (a->bytes[i]!=b->bytes[i]) return rb_builtin_return(s,RB_FALSE);
            }
        }
        c->cursor=end;
        if (end<a->length) return RB_STEP_DISPATCH;
        if (hashing) {
            uint32_t h32=string_hash32(mix(c->limit,c->flags ? a->encoding : 0));
            if (!(a->flags & RB_STR_STATIC_BYTES)) { a->cached_hash=h32; a->flags|=RB_STR_HASHED; }
            return rb_builtin_return(s,rb_fixnum((int64_t)string_hash_from32(h32)));
        }
        return rb_builtin_return(s,!c->flags || a->encoding==b->encoding ? RB_TRUE : RB_FALSE);
    }
    if (id==B_HASH_FLOAT || id==B_EQL_FLOAT) {
        uint64_t a,b; double x,y;
        if (!rb_float_bits(self,&a)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Float required");
        if (hashing) return hash_result(s,mix(19,(a & ~RB_SIGN) ? a : 0));
        if (!rb_float_bits(other,&b)) return rb_builtin_return(s,RB_FALSE);
        memcpy(&x,&a,sizeof(x)); memcpy(&y,&b,sizeof(y)); return rb_builtin_return(s,x==y ? RB_TRUE : RB_FALSE);
    }
    return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,"unknown key builtin");
}
