#include "rb_internal.h"

/* Builtin scratch slots after argc: result, two callback args, observed table,
 * candidate key, copied String key, result Array. Scalar limit is the hash code,
 * cursor the observed mutation serial, child_destination the candidate index. */
static rb_step hash_fail(rb_state *s, rb_status status) {
    if (status==RB_LIMIT) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"Hash resource limit exceeded");
    return rb_builtin_fail(s,status);
}
static rb_status default_arity(rb_state *s, rb_value value) {
    int64_t arity; rb_status status; rb_proc *p;
    if (!rb_type(value,RB_T_PROC)) return RB_OK;
    p=(rb_proc *)rb_header_of(value);
    if (!(p->flags & RB_PROC_LAMBDA)) return RB_OK;
    status=rb_proc_arity(s,p,&arity); if (status!=RB_OK) return status;
    /* Ruby accepts variable arity by minimum alone; invocation still checks
     * its maximum, e.g. a one-optional-parameter lambda fails at lookup. */
    return arity==2 || (arity<0 && arity>=-3) ? RB_OK :
        rb_fail(s,RB_CORE_TYPE_ERROR,"default_proc takes two arguments");
}
static uint64_t identity_code(rb_value key) {
    key^=key>>33; key*=UINT64_C(0xff51afd7ed558ccd);
    key^=key>>33; return key;
}
static rb_step hash_request(rb_state *s, rb_index frame, rb_value receiver, rb_value selector,
                            rb_value argument, unsigned argc, unsigned stage) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; uint32_t slot=r->base+r->argc;
    rb_root_store(s,&f->values[slot+1],argument);
    f->continuations[r->continuation].stage=(uint16_t)stage;
    return rb_private_request(s,receiver,selector,slot+1,argc,slot);
}
rb_step rb_hash_callback(rb_state *s, rb_index frame, rb_value receiver, const char *name,
                         rb_value argument, unsigned argc, unsigned stage) {
    rb_value selector=rb_intern(s,name,strlen(name));
    if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
    return hash_request(s,frame,receiver,selector,argument,argc,stage);
}
/* Colliding keys must meet eql? oldest first. Each bucket stores its tail:
 * append is constant work, and walking stops when an index wraps to the head.
 * Resizes rebuild in entry order, without a second array of bucket pointers. */
static void bucket_append(rb_entry *entries, uint32_t *tail, uint32_t i) {
    if (*tail==RB_NO_INDEX) entries[i].next=i;
    else { entries[i].next=entries[*tail].next; entries[*tail].next=i; }
    *tail=i;
}
static uint32_t bucket_first(rb_table *t, uint64_t hash) {
    uint32_t tail=t && t->bucket_count ? t->buckets[hash & (t->bucket_count-1)] : RB_NO_INDEX;
    return tail==RB_NO_INDEX ? tail : t->entries[tail].next;
}
static uint32_t bucket_next(rb_table *t, uint32_t i) {
    uint32_t next=t->entries[i].next; return next>i ? next : RB_NO_INDEX;
}
static void bucket_delete(rb_table *t, uint32_t i) {
    rb_entry *e=&t->entries[i]; uint32_t *tail=&t->buckets[e->hash & (t->bucket_count-1)],prev=*tail;
    if (e->next==i) *tail=RB_NO_INDEX;
    else {
        while (t->entries[prev].next!=i) prev=t->entries[prev].next;
        t->entries[prev].next=e->next; if (i==*tail) *tail=prev;
    }
    e->state=0; --t->live; ++t->mutation; e->key=e->value=RB_NIL;
}
/* One allocation holds entries followed by the bucket tails. Keep the
 * table object stable across growth: suspended probes retain its identity.
 * There is no poll or fallible step between moving and rebuilding rings. */
static int hash_buffer(rb_state *s, rb_table *t, uint32_t cap) {
    int external=t->capacity>RB_HASH_INLINE;
    rb_entry *entries=rb_mem(s,external ? t->entries : NULL,
        external ? rb_hash_buffer_bytes(t->capacity) : 0,rb_hash_buffer_bytes(cap));
    if (!entries) return 0;
    if (!external && t->used) memcpy(entries,t->entries,(size_t)t->used*sizeof(*entries));
    t->entries=entries; t->buckets=(uint32_t *)(entries+cap);
    t->capacity=t->bucket_count=cap;
    t->h.flags&=(uint8_t)~RB_GC_FAST_FREE;
    return 1;
}
static rb_table *hash_table(rb_state *s, uint32_t cap) {
    rb_table *t;
    if (cap==RB_HASH_INLINE) return rb_table_new(s,RB_TABLE_HASH);
    /* Large copies and resumable rebuilds initialize their own buckets. */
    t=(rb_table *)rb_object_new(s,RB_T_TABLE,sizeof(*t),RB_CORE_COUNT);
    if (!t || !hash_buffer(s,t,cap)) return NULL;
    return t;
}
static rb_status hash_reserve(rb_state *s, rb_table *t) {
    uint32_t cap=t->capacity,i;
    if (t->used<cap) return RB_OK;
    if (cap>UINT32_MAX/2) return RB_LIMIT;
    cap*=2;
    if (!hash_buffer(s,t,cap)) return RB_OOM;
    memset(t->buckets,0xff,(size_t)cap*sizeof(*t->buckets));
    for (i=0;i<t->used;++i) if (t->entries[i].state) {
        uint32_t bucket=(uint32_t)(t->entries[i].hash & (cap-1));
        bucket_append(t->entries,&t->buckets[bucket],i);
    }
    return RB_OK;
}
rb_status rb_hash_promote(rb_state *s, rb_hash *h) {
    rb_table *t; uint32_t i, n;
    if (h->table || !h->small_len) return RB_OK;
    t = rb_table_new(s, RB_TABLE_HASH);
    if (!t) return RB_OOM;
    n = h->small_len;
    for (i = 0; i < n; ++i) {
        rb_value k = h->small[i].key, v = h->small[i].value;
        uint64_t code = rb_is_symbol(k) ? rb_hash_symbol_code(k) :
            rb_is_fixnum(k) ? rb_hash_fixnum_code(k) :
            ((const rb_fstring *)rb_header_of(k))->hash;
        rb_entry *e = &t->entries[i];
        e->hash = code;
        rb_gc_store(s, &t->h, &e->key, k);
        rb_gc_store(s, &t->h, &e->value, v);
        e->state = 1;
        bucket_append(t->entries, &t->buckets[code & (t->bucket_count - 1)], i);
    }
    t->used = t->live = n;
    t->mutation = n;
    rb_gc_link(s, &h->h, &t->h);
    h->table = t;
    h->small_len = 0;
    return RB_OK;
}
/* Storage copies preserve cached hashes, subclass/defaults and identity mode.
 * No Ruby callback or safepoint occurs before the caller roots the result. */
rb_value rb_hash_copy(rb_state *s, rb_value value) {
    rb_value result=rb_hash_new(s); rb_hash *from,*to; rb_table *a,*b; uint32_t i;
    if (result==RB_UNDEF || !rb_type(value,RB_T_HASH)) return result;
    from=(rb_hash *)rb_header_of(value); to=(rb_hash *)rb_header_of(result);
    a=from->table;
    if (RB_LIKELY(!rb_gc_marking(s))) {
        /* Both to and any fresh table b are young and GC is not marking. */
        to->h.klass=from->h.klass; to->flags=from->flags;
        to->default_value=from->default_value;
        to->default_proc=from->default_proc;
        if (!a) {
            if (from->small_len) {
                memcpy(to->small,from->small,(size_t)from->small_len*sizeof(*to->small));
                to->small_len=from->small_len;
            }
            return result;
        }
        if (!a->live) return result;
        b=hash_table(s,a->capacity); if (!b) return RB_UNDEF;
        to->table=b;
        memcpy(b->buckets,a->buckets,(size_t)a->bucket_count*sizeof(*b->buckets));
        memcpy(b->entries,a->entries,(size_t)a->used*sizeof(*b->entries));
        b->used=a->used; b->live=a->live; return result;
    }
    rb_gc_link(s,&to->h,(rb_header *)from->h.klass); to->h.klass=from->h.klass; to->flags=from->flags;
    rb_gc_store(s,&to->h,&to->default_value,from->default_value);
    rb_gc_store(s,&to->h,&to->default_proc,from->default_proc);
    if (!a) {
        if (!from->small_len) return result;
        for (i=0;i<from->small_len;++i) {
            rb_gc_store(s,&to->h,&to->small[i].key,from->small[i].key);
            rb_gc_store(s,&to->h,&to->small[i].value,from->small[i].value);
        }
        to->small_len=from->small_len;
        return result;
    }
    if (!a->live) return result;
    b=hash_table(s,a->capacity); if (!b) return RB_UNDEF;
    rb_gc_link(s,&to->h,&b->h); to->table=b;
    memcpy(b->buckets,a->buckets,(size_t)a->bucket_count*sizeof(*b->buckets));
    for (i=0;i<a->used;++i) {
        b->entries[i]=a->entries[i];
        rb_gc_store(s,&b->h,&b->entries[i].key,a->entries[i].key);
        rb_gc_store(s,&b->h,&b->entries[i].value,a->entries[i].value);
    }
    b->used=a->used; b->live=a->live; return result;
}
rb_status rb_hash_symbol_set(rb_state *s, rb_hash *h, rb_value key, rb_value value) {
    rb_table *t=h->table; uint32_t i,bucket; rb_entry *e; rb_status status;
    assert(rb_is_symbol(key));
    if (!t) {
        for (i=0;i<h->small_len;++i) if (h->small[i].key==key) {
            rb_gc_store_fast(s,&h->h,&h->small[i].value,value);
            return RB_OK;
        }
        if (h->small_len<RB_HASH_SMALL && !(h->flags & RB_HASH_IDENTITY) && !h->iterators) {
            rb_gc_store_fast(s,&h->h,&h->small[h->small_len].key,key);
            rb_gc_store_fast(s,&h->h,&h->small[h->small_len].value,value);
            ++h->small_len;
            return RB_OK;
        }
        if (h->small_len) {
            status=rb_hash_promote(s,h); if (status!=RB_OK) return status;
            t=h->table;
        } else {
            t=rb_table_new(s,RB_TABLE_HASH); if (!t) return RB_OOM; rb_gc_link(s,&h->h,&t->h); h->table=t;
        }
    }
    if (t->mutation==UINT64_MAX || t->used==UINT32_MAX) return RB_LIMIT;
    for (i=0;i<t->used;++i) if (t->entries[i].state && t->entries[i].key==key) {
        rb_gc_store(s,&t->h,&t->entries[i].value,value); ++t->mutation; return RB_OK;
    }
    status=hash_reserve(s,t); if (status!=RB_OK) return status;
    e=&t->entries[t->used]; memset(e,0,sizeof(*e));
    e->hash=h->flags & RB_HASH_IDENTITY ? identity_code(key) : rb_hash_symbol_code(key);
    bucket=(uint32_t)(e->hash & (t->bucket_count-1));
    rb_gc_store(s,&t->h,&e->key,key); rb_gc_store(s,&t->h,&e->value,value);
    e->state=1; bucket_append(t->entries,&t->buckets[bucket],t->used++); ++t->live; ++t->mutation; return RB_OK;
}
void rb_hash_symbol_delete(rb_hash *h, rb_value key) {
    rb_table *t=h->table; uint32_t i;
    if (!t) {
        for (i=0;i<h->small_len;++i) if (h->small[i].key==key) {
            if (i+1<h->small_len) h->small[0]=h->small[1];
            --h->small_len;
            return;
        }
        return;
    }
    for (i=0;i<t->used;++i) if (t->entries[i].state && t->entries[i].key==key) {
        bucket_delete(t,i); return;
    }
}
static rb_step hash_key_error(rb_state *s, rb_index frame) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_exception *e; rb_array *payload;
    rb_status status=rb_fail(s,RB_CORE_KEY_ERROR,"key not found");
    if (status!=RB_EXCEPTION) return hash_fail(s,status);
    e=(rb_exception *)rb_header_of(s->pending_error);
    payload=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*payload),RB_CORE_ARRAY);
    if (!payload) return rb_builtin_fail(s,RB_OOM);
    rb_gc_store(s,&e->h,&e->result,rb_heap_value(payload));
    payload->items=rb_mem(s,NULL,0,2*sizeof(*payload->items));
    if (!payload->items) return rb_builtin_fail(s,RB_OOM);
    payload->capacity=2;
    rb_gc_store(s,&payload->h,&payload->items[0],r->self);
    rb_gc_store(s,&payload->h,&payload->items[1],f->values[r->base]); payload->length=2;
    return hash_fail(s,RB_EXCEPTION);
}
static RB_ALWAYS_INLINE int hash_fast_key(rb_state *s, rb_value key, uint64_t *code, int *kind) {
    if (rb_is_symbol(key)) { *code=rb_hash_symbol_code(key); *kind=1; return 1; }
    if (rb_type(key,RB_T_STRING)) {
        const rb_string *str=(const rb_string *)rb_header_of(key);
        if (str->h.klass==(rb_class *)rb_header_of(s->core[RB_CORE_STRING]) &&
            str->length<=256 && (rb_fast_flags(s) & RB_FAST_STR_KEY)) {
            *code=(str->flags & RB_STR_INTERNED) ? ((const rb_fstring *)str)->hash :
                  (str->flags & RB_STR_HASHED) ? rb_string_hash_from32(str->cached_hash) :
                  rb_hash_string_code(str);
            *kind=2; return 1;
        }
        return 0;
    }
    if (rb_is_fixnum(key) && (rb_fast_flags(s) & RB_FAST_INT_KEY)) {
        *code=rb_hash_fixnum_code(key); *kind=3; return 1;
    }
    return 0;
}
/* Returns entry index, RB_NO_INDEX if absent, or RB_NO_INDEX-1 to fall back. */
static RB_ALWAYS_INLINE uint32_t hash_fast_find(rb_table *t, rb_value key, uint64_t code, int kind) {
    uint32_t i;
    if (!t || !t->live) return RB_NO_INDEX;
    for (i=bucket_first(t,code); i!=RB_NO_INDEX; i=bucket_next(t,i)) {
        const rb_entry *e=&t->entries[i];
        if (e->hash!=code) continue;
        if (e->key==key) return i;
        if (kind==2) {
            if (rb_type(e->key,RB_T_STRING) &&
                rb_eql_string_fast((const rb_string *)rb_header_of(key),(const rb_string *)rb_header_of(e->key)))
                return i;
        } else if (kind==3 && rb_type(e->key,RB_T_BIGINT)) {
            return RB_NO_INDEX-1;
        }
    }
    return RB_NO_INDEX;
}
#if RB_FAST_FIXNUM
static RB_ALWAYS_INLINE int hash_key_disjoint_fstr(rb_value ek, uint32_t enc) {
    if (rb_is_symbol(ek) || rb_is_fixnum(ek)) return 1;
    if (rb_type(ek, RB_T_STRING)) {
        const rb_string *es = (const rb_string *)rb_header_of(ek);
        return (es->flags & RB_STR_INTERNED) && es->encoding == enc;
    }
    return 0;
}
int rb_hash_get_quick(rb_state *s, rb_hash *h, rb_value key, rb_value *out) {
    rb_table *t = h->table;
    uint64_t code; int kind; uint32_t idx;
    if (RB_UNLIKELY(h->flags & RB_HASH_IDENTITY)) return 0;
    if (RB_LIKELY(!t)) {
        uint32_t n = h->small_len;
        if (!n) {
            if (RB_LIKELY(h->default_proc == RB_NIL && (rb_fast_flags(s) & RB_FAST_HASH_DEFAULT))) {
                *out = h->default_value; return 1;
            }
            return 0;
        }
        if (rb_type(key, RB_T_STRING)) {
            const rb_string *ks = (const rb_string *)rb_header_of(key);
            if (RB_LIKELY((ks->flags & RB_STR_INTERNED) && (rb_fast_flags(s) & RB_FAST_STR_KEY))) {
                if (h->small[0].key == key) { *out = h->small[0].value; return 1; }
                if (n == 2 && h->small[1].key == key) { *out = h->small[1].value; return 1; }
                if (hash_key_disjoint_fstr(h->small[0].key, ks->encoding) &&
                    (n == 1 || hash_key_disjoint_fstr(h->small[1].key, ks->encoding))) {
                    if (RB_LIKELY(h->default_proc == RB_NIL &&
                        (rb_fast_flags(s) & RB_FAST_HASH_DEFAULT))) {
                        *out = h->default_value; return 1;
                    }
                    return 0;
                }
            }
            if (ks->h.klass == (rb_class *)rb_header_of(s->core[RB_CORE_STRING]) &&
                ks->length <= 256 && (rb_fast_flags(s) & RB_FAST_STR_KEY)) {
                uint32_t i;
                for (i = 0; i < n; ++i) {
                    rb_value ek = h->small[i].key;
                    if (ek == key || (rb_type(ek, RB_T_STRING) &&
                        rb_eql_string_fast(ks, (const rb_string *)rb_header_of(ek)))) {
                        *out = h->small[i].value; return 1;
                    }
                }
                if (RB_LIKELY(h->default_proc == RB_NIL &&
                    (rb_fast_flags(s) & RB_FAST_HASH_DEFAULT))) {
                    *out = h->default_value; return 1;
                }
            }
            return 0;
        }
        if (rb_is_symbol(key)) {
            if (h->small[0].key == key) { *out = h->small[0].value; return 1; }
            if (n == 2 && h->small[1].key == key) { *out = h->small[1].value; return 1; }
            if (RB_LIKELY(h->default_proc == RB_NIL && (rb_fast_flags(s) & RB_FAST_HASH_DEFAULT))) {
                *out = h->default_value; return 1;
            }
            return 0;
        }
        if (rb_is_fixnum(key) && (rb_fast_flags(s) & RB_FAST_INT_KEY)) {
            if (h->small[0].key == key) { *out = h->small[0].value; return 1; }
            if (n == 2 && h->small[1].key == key) { *out = h->small[1].value; return 1; }
            if (RB_LIKELY(h->default_proc == RB_NIL && (rb_fast_flags(s) & RB_FAST_HASH_DEFAULT))) {
                *out = h->default_value; return 1;
            }
            return 0;
        }
        return 0;
    }
    if (RB_UNLIKELY(!hash_fast_key(s, key, &code, &kind))) return 0;
    idx = hash_fast_find(t, key, code, kind);
    if (RB_UNLIKELY(idx == RB_NO_INDEX - 1)) return 0;
    if (idx != RB_NO_INDEX) { *out = t->entries[idx].value; return 1; }
    if (RB_LIKELY(h->default_proc == RB_NIL && (rb_fast_flags(s) & RB_FAST_HASH_DEFAULT))) {
        *out = h->default_value; return 1;
    }
    return 0;
}
int rb_hash_probe_quick(rb_state *s, rb_hash *h, rb_value key, rb_value *out) {
    rb_table *t = h->table;
    uint64_t code; int kind; uint32_t idx;
    if (RB_UNLIKELY(h->flags & RB_HASH_IDENTITY)) return -1;
    if (RB_LIKELY(!t)) {
        uint32_t n = h->small_len;
        if (!n) return 0;
        if (rb_type(key, RB_T_STRING)) {
            const rb_string *ks = (const rb_string *)rb_header_of(key);
            if (RB_LIKELY((ks->flags & RB_STR_INTERNED) && (rb_fast_flags(s) & RB_FAST_STR_KEY))) {
                if (h->small[0].key == key) { if (out) *out = h->small[0].value; return 1; }
                if (n == 2 && h->small[1].key == key) { if (out) *out = h->small[1].value; return 1; }
                if (hash_key_disjoint_fstr(h->small[0].key, ks->encoding) &&
                    (n == 1 || hash_key_disjoint_fstr(h->small[1].key, ks->encoding))) return 0;
            }
            if (ks->h.klass == (rb_class *)rb_header_of(s->core[RB_CORE_STRING]) &&
                ks->length <= 256 && (rb_fast_flags(s) & RB_FAST_STR_KEY)) {
                uint32_t i;
                for (i = 0; i < n; ++i) {
                    rb_value ek = h->small[i].key;
                    if (ek == key || (rb_type(ek, RB_T_STRING) &&
                        rb_eql_string_fast(ks, (const rb_string *)rb_header_of(ek)))) {
                        if (out) *out = h->small[i].value;
                        return 1;
                    }
                }
                return 0;
            }
            return -1;
        }
        if (rb_is_symbol(key)) {
            if (h->small[0].key == key) { if (out) *out = h->small[0].value; return 1; }
            if (n == 2 && h->small[1].key == key) { if (out) *out = h->small[1].value; return 1; }
            return 0;
        }
        if (rb_is_fixnum(key) && (rb_fast_flags(s) & RB_FAST_INT_KEY)) {
            if (h->small[0].key == key) { if (out) *out = h->small[0].value; return 1; }
            if (n == 2 && h->small[1].key == key) { if (out) *out = h->small[1].value; return 1; }
            return 0;
        }
        return -1;
    }
    if (RB_UNLIKELY(!hash_fast_key(s, key, &code, &kind))) return -1;
    idx = hash_fast_find(t, key, code, kind);
    if (RB_UNLIKELY(idx == RB_NO_INDEX - 1)) return -1;
    if (idx != RB_NO_INDEX) { if (out) *out = t->entries[idx].value; return 1; }
    return 0;
}
int rb_hash_key_quick(rb_state *s, rb_hash *h, rb_value key) {
    return rb_hash_probe_quick(s, h, key, NULL);
}
static RB_NOINLINE int hash_set_table(rb_state *s, rb_hash *h, rb_value key, rb_value value) {
    rb_table *t = h->table;
    uint64_t code; int kind; uint32_t idx, bucket;
    rb_entry *e; rb_status status; int alloc = 0;
    if (t && RB_UNLIKELY(t->mutation == UINT64_MAX)) return 0;
    if (RB_UNLIKELY(!hash_fast_key(s, key, &code, &kind))) return 0;
    if (!t && h->small_len) {
        if (rb_hash_promote(s, h) != RB_OK) return -1;
        t = h->table; alloc = 1;
    }
    idx = hash_fast_find(t, key, code, kind);
    if (RB_UNLIKELY(idx == RB_NO_INDEX - 1)) return 0;
    if (idx != RB_NO_INDEX) {
        rb_gc_store_fast(s, &t->h, &t->entries[idx].value, value);
        ++t->mutation;
        return alloc ? 2 : 1;
    }
    if (RB_UNLIKELY(h->iterators)) return 0;
    if (!t) {
        t = rb_table_new(s, RB_TABLE_HASH);
        if (RB_UNLIKELY(!t)) return -1;
        rb_gc_link_fast(s, &h->h, &t->h);
        h->table = t; alloc = 1;
    }
    if (RB_UNLIKELY(t->used == UINT32_MAX)) return 0;
    {
        uint32_t cap = t->capacity, bc = t->bucket_count;
        status = hash_reserve(s, t);
        if (status == RB_LIMIT) return 0;
        if (status != RB_OK) return -1;
        if (t->capacity != cap || t->bucket_count != bc) alloc = 1;
    }
    if (kind == 2 && !(rb_header_of(key)->flags & RB_OBJ_FROZEN)) {
        key = rb_frozen_string(s, (const rb_string *)rb_header_of(key), code);
        if (RB_UNLIKELY(key == RB_UNDEF)) return -1;
        alloc = 1;
    }
    bucket = (uint32_t)(code & (t->bucket_count - 1));
    e = &t->entries[t->used];
    e->hash = code;
    rb_gc_store_fast(s, &t->h, &e->key, key);
    rb_gc_store_fast(s, &t->h, &e->value, value);
    e->state = 1;
    bucket_append(t->entries, &t->buckets[bucket], t->used++);
    ++t->live; ++t->mutation;
    return alloc ? 2 : 1;
}
/* Keep growth, key copies and bucket probes out of the inline-pair path. */
int rb_hash_set_quick(rb_state *s, rb_hash *h, rb_value key, rb_value value) {
    uint32_t n;
    const rb_string *ks = NULL;
    if (RB_UNLIKELY((h->flags & RB_HASH_IDENTITY) || (h->h.flags & RB_OBJ_FROZEN))) return 0;
    if (h->table) return hash_set_table(s, h, key, value);
    n = h->small_len;
    if (rb_type(key, RB_T_STRING)) {
        ks = (const rb_string *)rb_header_of(key);
        if (!(ks->flags & RB_STR_INTERNED) || !(rb_fast_flags(s) & RB_FAST_STR_KEY))
            return hash_set_table(s, h, key, value);
    } else if (!rb_is_symbol(key) && !(rb_is_fixnum(key) && (rb_fast_flags(s) & RB_FAST_INT_KEY))) {
        return 0;
    }
    if (n && h->small[0].key == key) {
        rb_gc_store_fast(s, &h->h, &h->small[0].value, value);
    } else if (n == 2 && h->small[1].key == key) {
        rb_gc_store_fast(s, &h->h, &h->small[1].value, value);
    } else {
        if (n == RB_HASH_SMALL || h->iterators ||
            (ks && n && !hash_key_disjoint_fstr(h->small[0].key, ks->encoding)))
            return hash_set_table(s, h, key, value);
        rb_gc_store_fast(s, &h->h, &h->small[n].key, key);
        rb_gc_store_fast(s, &h->h, &h->small[n].value, value);
        h->small_len = (uint16_t)(n + 1);
    }
    return 1;
}
int rb_hash_leaf(rb_state *s, unsigned id, rb_value self, const rb_value *argv,
                 rb_leaf_args call, rb_value *out, uint32_t *effects) {
    rb_hash *h; rb_table *t; uint64_t code; int kind; uint32_t idx;
    rb_value key;
    (void)call;
    if (!rb_type(self,RB_T_HASH)) return 0;
    h=(rb_hash *)rb_header_of(self); t=h->table;
    if (id==B_HASH_SIZE || id==B_HASH_EMPTY) {
        uint32_t n=rb_hash_live(h);
        *out=id==B_HASH_SIZE ? rb_fixnum(n) : n ? RB_FALSE : RB_TRUE;
        return 1;
    }
    key=argv[0];
    if (h->flags & RB_HASH_IDENTITY) return 0;
    if (id==B_HASH_SET) {
        int r=rb_hash_set_quick(s,h,key,argv[1]);
        if (r<=0) return r;
        if (r==2) *effects=RB_E_ALLOCATE;
        *out=argv[1];
        return 1;
    }
    if (id==B_HASH_KEY) {
        int k=rb_hash_key_quick(s,h,key);
        if (k<0) return 0;
        *out=k ? RB_TRUE : RB_FALSE;
        return 1;
    }
    if (id==B_HASH_GET) {
        if (h->h.klass==(rb_class *)rb_header_of(s->core[RB_CORE_HASH]))
            return rb_hash_get_quick(s,h,key,out);
        if (!t) {
            uint32_t i, n=h->small_len;
            if (!n) return 0;
            if (!hash_fast_key(s,key,&code,&kind)) return 0;
            for (i=0;i<n;++i) {
                rb_value ek=h->small[i].key;
                if (ek==key || (kind==2 && rb_type(ek,RB_T_STRING) &&
                    rb_eql_string_fast((const rb_string *)rb_header_of(key),(const rb_string *)rb_header_of(ek)))) {
                    *out=h->small[i].value; return 1;
                }
            }
            return 0;
        }
        if (!hash_fast_key(s,key,&code,&kind)) return 0;
        idx=hash_fast_find(t,key,code,kind);
        if (idx==RB_NO_INDEX-1 || idx==RB_NO_INDEX) return 0;
        *out=t->entries[idx].value;
        return 1;
    }
    assert(id==B_HASH_DELETE);
    if ((h->h.flags & RB_OBJ_FROZEN) || (t && t->mutation==UINT64_MAX)) return 0;
    if (!hash_fast_key(s,key,&code,&kind)) return 0;
    if (!t) {
        uint32_t i, n=h->small_len;
        for (i=0;i<n;++i) {
            rb_value ek=h->small[i].key;
            if (ek==key || (kind==2 && rb_type(ek,RB_T_STRING) &&
                rb_eql_string_fast((const rb_string *)rb_header_of(key),(const rb_string *)rb_header_of(ek)))) {
                *out=h->small[i].value;
                if (i+1<n) h->small[0]=h->small[1];
                --h->small_len;
                return 1;
            }
        }
        *out=RB_NIL;
        return 1;
    }
    idx=hash_fast_find(t,key,code,kind);
    if (idx==RB_NO_INDEX-1) return 0;
    *out=idx==RB_NO_INDEX ? RB_NIL : t->entries[idx].value;
    if (idx!=RB_NO_INDEX) bucket_delete(t,idx);
    return 1;
}
#endif
static rb_step hash_missing(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; uint32_t slot=r->base+r->argc;
    rb_status status;
    if (id==B_HASH_PROBE) return rb_builtin_return(s,RB_UNDEF);
    if (id==B_HASH_KEY) return rb_builtin_return(s,RB_FALSE);
    if (id==B_HASH_GET) {
        rb_hash *h=(rb_hash *)rb_header_of(r->self);
        if (h->h.klass==(rb_class *)rb_header_of(s->core[RB_CORE_HASH]) &&
            h->default_proc==RB_NIL && (rb_fast_flags(s) & RB_FAST_HASH_DEFAULT))
            return rb_builtin_return(s,h->default_value);
        return hash_request(s,frame,r->self,s->core[RB_CORE_DEFAULT_SELECTOR],f->values[r->base],1,9);
    }
    if (id==B_HASH_FETCH && !rb_type(r->block,RB_T_PROC))
        return r->argc==2 ? rb_builtin_return(s,f->values[r->base+1]) : hash_key_error(s,frame);
    if (!rb_type(r->block,RB_T_PROC)) return rb_builtin_return(s,RB_NIL);
    rb_root_store(s,&f->values[slot+1],f->values[r->base]);
    f->continuations[r->continuation].stage=9;
    status=rb_push_proc(s,(rb_proc *)rb_header_of(r->block),1,slot+1,slot);
    return status==RB_OK ? RB_STEP_DISPATCH : hash_fail(s,status);
}
static rb_step hash_found(rb_state *s, rb_index frame, unsigned id, uint32_t index) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_hash *h=(rb_hash *)rb_header_of(r->self);
    rb_table *t=h->table; rb_entry *e=&t->entries[index]; rb_value value=e->value;
    if (id==B_HASH_KEY) return rb_builtin_return(s,RB_TRUE);
    if (id==B_HASH_GET || id==B_HASH_PROBE || id==B_HASH_FETCH) return rb_builtin_return(s,value);
    if (t->mutation==UINT64_MAX) return hash_fail(s,RB_LIMIT);
    if (id==B_HASH_SET) {
        value=f->values[r->base+1]; rb_gc_store(s,&t->h,&e->value,value); ++t->mutation;
    } else {
        rb_root_store(s,&f->values[r->base+r->argc],value);
        bucket_delete(t,index);
    }
    return rb_builtin_return(s,value);
}
static rb_step hash_insert(rb_state *s, rb_index frame) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    rb_hash *h=(rb_hash *)rb_header_of(r->self); rb_table *t=h->table;
    uint32_t slot=r->base+r->argc, bucket; rb_value key=f->values[r->base]; rb_entry *e;
    rb_status status;
    if (h->iterators) return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,"can't add a new key into hash during iteration");
    if (!(h->flags & RB_HASH_IDENTITY) && rb_type(key,RB_T_STRING) && !(rb_header_of(key)->flags & RB_OBJ_FROZEN)) {
        key=rb_string_key_step(s,(const rb_string *)rb_header_of(key),c,&f->values[slot+5]);
        if (key==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        if (key==RB_NIL) return RB_STEP_DISPATCH;
    }
    if (!t) {
        t=rb_table_new(s,RB_TABLE_HASH); if (!t) return rb_builtin_fail(s,RB_OOM);
        rb_gc_link(s,&h->h,&t->h); h->table=t;
    }
    if (t->mutation==UINT64_MAX || t->used==UINT32_MAX) return hash_fail(s,RB_LIMIT);
    status=hash_reserve(s,t); if (status!=RB_OK) return hash_fail(s,status);
    bucket=(uint32_t)(c->limit & (t->bucket_count-1)); e=&t->entries[t->used];
    memset(e,0,sizeof(*e)); e->key=e->value=RB_NIL; e->hash=c->limit;
    rb_gc_store(s,&t->h,&e->key,key); rb_gc_store(s,&t->h,&e->value,f->values[r->base+1]);
    e->state=1; bucket_append(t->entries,&t->buckets[bucket],t->used++); ++t->live; ++t->mutation;
    return rb_builtin_return(s,f->values[r->base+1]);
}
static int hash_pair(rb_state *s, rb_value *root, const rb_entry *e) {
    rb_array *a=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*a),RB_CORE_ARRAY);
    if (!a) return 0;
    rb_root_store(s,root,rb_heap_value(a));
    a->items=rb_mem(s,NULL,0,2*sizeof(*a->items)); if (!a->items) return 0;
    a->capacity=2;
    rb_gc_store(s,&a->h,&a->items[0],e->key); rb_gc_store(s,&a->h,&a->items[1],e->value);
    a->length=2; return 1;
}
static rb_step hash_each(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    rb_hash *h=(rb_hash *)rb_header_of(r->self); rb_table *t=h->table;
    uint32_t slot=r->base+r->argc,work=128; rb_value value;
    if (!rb_type(r->block,RB_T_PROC) && !rb_is_sblock(r->block)) {
        value=rb_enumerator_new(s,r->self,r->method->selector,RB_NIL,RB_NIL,RB_ENUM_HASH_SIZE);
        return value==RB_UNDEF ? rb_builtin_fail(s,RB_OOM) : rb_builtin_return(s,value);
    }
    if (!c->stage) {
        if (!rb_hash_live(h)) return rb_builtin_return(s,r->self);
        if (!t && h->small_len) {
            if (rb_hash_promote(s,h)!=RB_OK) return rb_builtin_fail(s,RB_OOM);
            t=h->table;
        }
        if (h->iterators==UINT32_MAX) return hash_fail(s,RB_LIMIT);
        /* Unwind releases this scalar guard, including failures before yield.
         * Abandoning a suspended Fiber does not unwind it (Ruby 3.4.1). */
        ++h->iterators; r->flags|=RB_F_HASH_ITERATION; c->stage=10;
        rb_root_store(s,&f->values[slot+3],rb_heap_value(t));
    }
    if (!t || f->values[slot+3]!=rb_heap_value(t)) return rb_builtin_return(s,r->self);
    while (c->cursor<t->used && work--) {
        rb_entry *e=&t->entries[c->cursor++];
        if (!e->state) continue;
        if (id==B_HASH_EACH) {
            if (rb_is_sblock(r->block) && !(s->flags & RB_STRESS)) {
                uint32_t arity=rb_sblock_arity(f,r->block);
                if (arity==2 || arity==0) {
                    if (arity==2) {
                        rb_root_store(s,&f->values[slot+1],e->key);
                        rb_root_store(s,&f->values[slot+2],e->value);
                    }
                    if (rb_fast_push_sblock(s,f,r,slot+1,arity,slot)) return RB_STEP_DISPATCH;
                }
            }
            if (!hash_pair(s,&f->values[slot+1],e)) return rb_builtin_fail(s,RB_OOM);
        } else rb_root_store(s,&f->values[slot+1],id==B_HASH_EACH_KEY ? e->key : e->value);
        return rb_push_iter_block(s,frame,slot+1,1,slot);
    }
    return c->cursor<t->used ? RB_STEP_DISPATCH : rb_builtin_return(s,r->self);
}
static rb_step hash_any(rb_state *s, rb_index frame) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    rb_hash *h=(rb_hash *)rb_header_of(r->self); rb_table *t=h->table;
    uint32_t slot=r->base+r->argc, work=128;
    int patterned=r->argc==1;
    if (!c->stage) {
        if (!patterned && r->block==RB_NIL)
            return rb_builtin_return(s,rb_hash_live(h) ? RB_TRUE : RB_FALSE);
        if (!rb_hash_live(h)) return rb_builtin_return(s,RB_FALSE);
        if (!t && h->small_len) {
            if (rb_hash_promote(s,h)!=RB_OK) return rb_builtin_fail(s,RB_OOM);
            t=h->table;
        }
        if (h->iterators==UINT32_MAX) return hash_fail(s,RB_LIMIT);
        ++h->iterators; r->flags|=RB_F_HASH_ITERATION; c->stage=21;
        rb_root_store(s,&f->values[slot+3],rb_heap_value(t));
    } else if (rb_truthy(f->values[slot])) {
        return rb_builtin_return(s,RB_TRUE);
    }
    if (!t || f->values[slot+3]!=rb_heap_value(t)) return rb_builtin_return(s,RB_FALSE);
    while (c->cursor<t->used && work--) {
        rb_entry *e=&t->entries[c->cursor++];
        if (!e->state) continue;
        if (!hash_pair(s,&f->values[slot+1],e)) return rb_builtin_fail(s,RB_OOM);
        if (patterned)
            return hash_request(s,frame,f->values[r->base],s->core[RB_CORE_CASE_EQ_SELECTOR],f->values[slot+1],1,21);
        return rb_push_iter_block(s,frame,slot+1,1,slot);
    }
    return c->cursor<t->used ? RB_STEP_DISPATCH : rb_builtin_return(s,RB_FALSE);
}
/* Keyword expansion uses each's unwind-owned source guard. Future source
 * replacements/deletions remain visible after callbacks. */
static rb_step hash_merge(rb_state *s, rb_index frame) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    rb_hash *h=(rb_hash *)rb_header_of(r->self); rb_table *t=h->table;
    uint32_t slot=r->base+r->argc,work=128;
    if (!rb_type(f->values[r->base],RB_T_HASH)) return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,"invalid merge destination");
    if (!c->stage) {
        if (!rb_hash_live(h)) return rb_builtin_return(s,f->values[r->base]);
        if (!t && h->small_len) {
            if (rb_hash_promote(s,h)!=RB_OK) return rb_builtin_fail(s,RB_OOM);
            t=h->table;
        }
        if (h->iterators==UINT32_MAX) return hash_fail(s,RB_LIMIT);
        ++h->iterators; r->flags|=RB_F_HASH_ITERATION; c->stage=1;
        rb_root_store(s,&f->values[slot+3],rb_heap_value(t));
    }
    if (!t || f->values[slot+3]!=rb_heap_value(t)) return rb_builtin_return(s,f->values[r->base]);
    while (c->cursor<t->used && work--) {
        rb_entry *e=&t->entries[c->cursor++];
        if (!e->state) continue;
        rb_root_store(s,&f->values[slot+1],e->key); rb_root_store(s,&f->values[slot+2],e->value);
        rb_root_store(s,&f->request.receiver,f->values[r->base]); f->request.selector = RB_NIL;
        f->request.block = RB_NIL; f->request.keywords = RB_UNDEF;
        f->request.args_base=slot+1; f->request.argc=2; f->request.destination=slot;
        f->request.call_flags=RB_CALL_HASH_STORE; return RB_STEP_CALL;
    }
    return c->cursor<t->used ? RB_STEP_DISPATCH : rb_builtin_return(s,f->values[r->base]);
}
/* Rebuild roots: callback result/argument, unused, source table, current key,
 * current value, private destination. A pair is snapshotted before callbacks;
 * later deletions/replacements affect only entries not yet visited. */
static rb_step hash_rebuild(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    rb_hash *h=(rb_hash *)rb_header_of(r->self); rb_table *source,*dest;
    uint32_t slot=r->base+r->argc,work=128; rb_value key;
    if (!c->stage) {
        uint32_t cap=4;
        if (id==B_HASH_IDENTITY_MODE && (h->flags & RB_HASH_IDENTITY)) return rb_builtin_return(s,r->self);
        if (h->iterators) return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,id==B_HASH_REHASH ?
            "rehash during iteration" : "compare_by_identity during iteration");
        c->flags=h->flags | (id==B_HASH_IDENTITY_MODE ? RB_HASH_IDENTITY : 0u);
        if (!h->table && h->small_len) {
            if (rb_hash_promote(s,h)!=RB_OK) return rb_builtin_fail(s,RB_OOM);
        }
        source=h->table;
        if (!source || !source->live) { h->table=NULL; h->small_len=0; h->flags=(uint16_t)c->flags; return rb_builtin_return(s,r->self); }
        while (cap<source->live) { if (cap>UINT32_MAX/2) return hash_fail(s,RB_LIMIT); cap*=2; }
        ++h->iterators; r->flags|=RB_F_HASH_ITERATION;
        rb_root_store(s,&f->values[slot+3],rb_heap_value(source));
        dest=hash_table(s,cap); if (!dest) return rb_builtin_fail(s,RB_OOM);
        rb_root_store(s,&f->values[slot+6],rb_heap_value(dest));
        c->stage=11;
    }
    source=(rb_table *)rb_header_of(f->values[slot+3]); dest=(rb_table *)rb_header_of(f->values[slot+6]);
    if (c->stage==11) {
        while (c->cursor<dest->bucket_count && work--) dest->buckets[c->cursor++]=RB_NO_INDEX;
        if (c->cursor<dest->bucket_count) return RB_STEP_DISPATCH;
        c->cursor=0; c->stage=12; return RB_STEP_DISPATCH;
    }
    if (c->stage==12) {
        while (source==h->table && c->cursor<source->used && work--) {
            rb_entry *e=&source->entries[c->cursor++];
            if (!e->state) continue;
            rb_root_store(s,&f->values[slot+4],e->key); rb_root_store(s,&f->values[slot+5],e->value);
            if (!(c->flags & RB_HASH_IDENTITY) && !rb_is_symbol(e->key))
                return hash_request(s,frame,e->key,s->core[RB_CORE_HASH_SELECTOR],RB_NIL,0,13);
            c->limit=c->flags & RB_HASH_IDENTITY ? identity_code(e->key) : rb_hash_symbol_code(e->key); c->stage=15; break;
        }
        if (c->stage==12) {
            if (source==h->table && c->cursor<source->used) return RB_STEP_DISPATCH;
            /* Single publication point: exceptions/OOM discard the private table.
             * Callback mutations to the source remain visible on failure. */
            rb_gc_link(s,&h->h,&dest->h); h->table=dest; h->small_len=0; h->flags=(uint16_t)c->flags;
            return rb_builtin_return(s,r->self);
        }
    }
    if (c->stage==13 || c->stage==14) {
        rb_value code=f->values[slot];
        if (!rb_is_fixnum(code) && !rb_type(code,RB_T_BIGINT)) {
            rb_value selector;
            if (c->stage==14) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"hash must return Integer");
            selector=rb_intern(s,"to_int",6);
            if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            if (!rb_lookup(rb_lookup_class(s,code),selector)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"hash must return Integer");
            return rb_hash_callback(s,frame,code,"to_int",RB_NIL,0,14);
        }
        c->limit=rb_hash_integer_code(code); c->stage=15;
    }
    if (c->stage==15) {
        c->child_destination=bucket_first(dest,c->limit); c->stage=18;
    }
    if (c->stage==16) {
        if (rb_truthy(f->values[slot])) c->stage=17;
        else { c->child_destination=bucket_next(dest,c->child_destination); c->stage=18; }
    }
    key=f->values[slot+4];
    if (c->stage==18 && c->child_destination!=RB_NO_INDEX) {
        rb_entry *e=&dest->entries[c->child_destination];
        if (e->hash==c->limit) {
            if (e->key==key) c->stage=17;
            else if (!(c->flags & RB_HASH_IDENTITY) && !rb_is_symbol(key))
                return hash_request(s,frame,key,s->core[RB_CORE_EQL_SELECTOR],e->key,1,16);
        }
        if (c->stage!=17) { c->child_destination=bucket_next(dest,c->child_destination); return RB_STEP_DISPATCH; }
    }
    {
        rb_entry *e;
        if (c->child_destination==RB_NO_INDEX) {
            uint32_t bucket=(uint32_t)(c->limit & (dest->bucket_count-1));
            assert(dest->used<dest->capacity); e=&dest->entries[dest->used];
            memset(e,0,sizeof(*e)); e->key=e->value=RB_NIL;
            e->hash=c->limit;
            rb_gc_store(s,&dest->h,&e->key,key); e->state=1;
            bucket_append(dest->entries,&dest->buckets[bucket],dest->used++); ++dest->live;
        } else e=&dest->entries[c->child_destination];
        rb_gc_store(s,&dest->h,&e->value,f->values[slot+5]); c->stage=12;
        return RB_STEP_DISPATCH;
    }
}
rb_step rb_hash_step(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    uint32_t base=r->base, argc=r->argc, slot=base+argc; rb_hash *h; rb_table *t;
    rb_value key=f->values[base]; unsigned expected=id==B_HASH_SET ? 2u :
        (id==B_HASH_GET || id==B_HASH_DELETE || id==B_HASH_KEY || id==B_HASH_PROBE ||
         id==B_HASH_DEFAULT_SET || id==B_HASH_DEFAULT_PROC_SET || id==B_HASH_MERGE ? 1u : 0u);
    if ((id==B_HASH_INIT || id==B_HASH_DEFAULT || id==B_HASH_ANY) ? argc>1 : id==B_HASH_FETCH ? (!argc || argc>2) : argc!=expected)
        return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"wrong number of arguments");
    if (id==B_KEY_ERROR_RECEIVER || id==B_KEY_ERROR_KEY) {
        rb_value payload;
        if (!rb_type(r->self,RB_T_EXCEPTION)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"KeyError required");
        payload=((rb_exception *)rb_header_of(r->self))->result;
        if (!rb_type(payload,RB_T_ARRAY) || ((rb_array *)rb_header_of(payload))->length!=2)
            return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,id==B_KEY_ERROR_KEY ? "no key is available" : "no receiver is available");
        return rb_builtin_return(s,((rb_array *)rb_header_of(payload))->items[id==B_KEY_ERROR_KEY]);
    }
    if (!rb_type(r->self,RB_T_HASH)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Hash required");
    if (id==B_HASH_MERGE) return hash_merge(s,frame);
    h=(rb_hash *)rb_header_of(r->self); t=h->table;
    if (id==B_HASH_IDENTITY_P) return rb_builtin_return(s,h->flags & RB_HASH_IDENTITY ? RB_TRUE : RB_FALSE);
    if (id==B_HASH_REHASH || id==B_HASH_IDENTITY_MODE) return hash_rebuild(s,frame,id);
    if (id>=B_HASH_EACH && id<=B_HASH_EACH_VALUE) return hash_each(s,frame,id);
    if (id==B_HASH_ANY) return hash_any(s,frame);
    if (c->stage==9) return rb_builtin_return(s,f->values[slot]);
    if (id==B_HASH_INIT) {
        rb_status status;
        if (argc && r->block!=RB_NIL) return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"default value and block both given");
        status=default_arity(s,r->block); if (status!=RB_OK) return hash_fail(s,status);
        rb_gc_store(s,&h->h,&h->default_value,argc ? key : RB_NIL);
        rb_gc_store(s,&h->h,&h->default_proc,r->block); return rb_builtin_return(s,r->self);
    }
    if (id==B_HASH_DEFAULT_PROC) return rb_builtin_return(s,h->default_proc);
    if (id==B_HASH_DEFAULT_SET || id==B_HASH_DEFAULT_PROC_SET) {
        rb_value value=c->stage==20 ? f->values[slot] : key;
        if (id==B_HASH_DEFAULT_PROC_SET && value!=RB_NIL && !rb_type(value,RB_T_PROC)) {
            rb_value selector;
            if (c->stage==20) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"default_proc must be a Proc");
            selector=rb_intern(s,"to_proc",7);
            if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            if (!rb_lookup(rb_lookup_class(s,value),selector)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"default_proc must be a Proc");
            return rb_hash_callback(s,frame,value,"to_proc",RB_NIL,0,20);
        }
        if (id==B_HASH_DEFAULT_PROC_SET && c->stage==20 && value==RB_NIL)
            return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"default_proc must be a Proc");
        if (id==B_HASH_DEFAULT_PROC_SET) {
            rb_status status=default_arity(s,value); if (status!=RB_OK) return hash_fail(s,status);
        }
        /* Validate conversion before the allocation-free publication. Callback
         * mutations remain visible on failure; successful conversion wins. */
        rb_gc_store(s,&h->h,&h->default_value,id==B_HASH_DEFAULT_SET ? value : RB_NIL);
        rb_gc_store(s,&h->h,&h->default_proc,id==B_HASH_DEFAULT_PROC_SET ? value : RB_NIL);
        return rb_builtin_return(s,value);
    }
    if (id==B_HASH_DEFAULT) {
        rb_status status;
        if (!argc || !rb_type(h->default_proc,RB_T_PROC)) return rb_builtin_return(s,h->default_value);
        rb_root_store(s,&f->values[slot+1],r->self); rb_root_store(s,&f->values[slot+2],key);
        c->stage=9; status=rb_push_proc(s,(rb_proc *)rb_header_of(h->default_proc),2,slot+1,slot);
        return status==RB_OK ? RB_STEP_DISPATCH : hash_fail(s,status);
    }
    if (id==B_HASH_SIZE) return rb_builtin_return(s,rb_fixnum(rb_hash_live(h)));
    if (id==B_HASH_EMPTY) return rb_builtin_return(s,!rb_hash_live(h) ? RB_TRUE : RB_FALSE);
    if (id==B_HASH_CLEAR) { h->table=NULL; h->small_len=0; return rb_builtin_return(s,r->self); }
    if (id==B_HASH_KEYS || id==B_HASH_VALUES || id==B_HASH_TO_A) {
        rb_array *a; uint32_t i,end;
        if (!c->stage) {
            if (!t && h->small_len) {
                if (rb_hash_promote(s,h)!=RB_OK) return rb_builtin_fail(s,RB_OOM);
                t=h->table;
            }
            a=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*a),RB_CORE_ARRAY);
            if (!a) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[slot+6],rb_heap_value(a));
            if (t && t->live) {
                a->items=rb_mem(s,NULL,0,(size_t)t->live*sizeof(*a->items));
                if (!a->items) return rb_builtin_fail(s,RB_OOM);
                a->capacity=t->live;
            }
            c->stage=8;
        }
        a=(rb_array *)rb_header_of(f->values[slot+6]);
        end=t ? t->used : 0;
        if (end-c->child_destination>128) end=c->child_destination+128;
        for (i=c->child_destination;i<end;++i) if (t->entries[i].state) {
            rb_value item=id==B_HASH_KEYS ? t->entries[i].key : t->entries[i].value;
            if (id==B_HASH_TO_A) {
                if (!hash_pair(s,&f->values[slot+1],&t->entries[i])) return rb_builtin_fail(s,RB_OOM);
                item=f->values[slot+1];
            }
            rb_gc_store(s,&a->h,&a->items[a->length++],item);
        }
        c->child_destination=end;
        return t && end<t->used ? RB_STEP_DISPATCH : rb_builtin_return(s,f->values[slot+6]);
    }
    if (c->stage==4) return hash_insert(s,frame);
    if ((h->flags & RB_HASH_IDENTITY) && !(c->flags & RB_HASH_IDENTITY)) {
        if (c->stage==3 && id==B_HASH_SET)
            return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,"hash representation was changed during iteration");
        c->flags|=RB_HASH_IDENTITY; c->stage=0;
    }
    if (!c->stage) {
        uint64_t code; int kind; uint32_t idx;
        if (id!=B_HASH_SET && !rb_hash_live(h)) return hash_missing(s,frame,id);
        if (!t && h->small_len) {
            if (rb_hash_promote(s,h)!=RB_OK) return rb_builtin_fail(s,RB_OOM);
            t=h->table;
        }
        if (!(c->flags & RB_HASH_IDENTITY) && hash_fast_key(s,key,&code,&kind)) {
            idx=hash_fast_find(t,key,code,kind);
            if (idx!=RB_NO_INDEX-1) {
                if (idx!=RB_NO_INDEX) return hash_found(s,frame,id,idx);
                c->limit=code;
                return id==B_HASH_SET ? hash_insert(s,frame) : hash_missing(s,frame,id);
            }
        }
        if (!(c->flags & RB_HASH_IDENTITY) && !rb_is_symbol(key))
            return hash_request(s,frame,key,s->core[RB_CORE_HASH_SELECTOR],RB_NIL,0,1);
        c->limit=c->flags & RB_HASH_IDENTITY ? identity_code(key) : rb_hash_symbol_code(key); c->stage=5;
    }
    if (c->stage==1 || c->stage==2) {
        rb_value code=f->values[slot];
        if (!rb_is_fixnum(code) && !rb_type(code,RB_T_BIGINT)) {
            rb_value selector;
            if (c->stage==2) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"hash must return Integer");
            selector=rb_intern(s,"to_int",6);
            if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            if (!rb_lookup(rb_lookup_class(s,code),selector)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"hash must return Integer");
            return rb_hash_callback(s,frame,code,"to_int",RB_NIL,0,2);
        }
        c->limit=rb_hash_integer_code(code); c->stage=5;
    }
    if (c->stage==3) {
        if (!t || f->values[slot+3]!=rb_heap_value(t) || t->mutation!=c->cursor) c->stage=5;
        else {
            if (rb_truthy(f->values[slot])) return hash_found(s,frame,id,c->child_destination);
            c->child_destination=bucket_next(t,c->child_destination); c->stage=7;
        }
    }
    if (c->stage==5) {
        c->child_destination=bucket_first(t,c->limit);
        c->stage=7;
    }
    if (c->child_destination!=RB_NO_INDEX) {
        rb_entry *e=&t->entries[c->child_destination];
        if (e->hash==c->limit) {
            if (e->key==key) return hash_found(s,frame,id,c->child_destination);
            if (!(c->flags & RB_HASH_IDENTITY) && !rb_is_symbol(key)) {
                rb_root_store(s,&f->values[slot+3],rb_heap_value(t));
                rb_root_store(s,&f->values[slot+4],e->key); c->cursor=t->mutation;
                return hash_request(s,frame,key,s->core[RB_CORE_EQL_SELECTOR],e->key,1,3);
            }
        }
        c->child_destination=bucket_next(t,c->child_destination); return RB_STEP_DISPATCH;
    }
    return id==B_HASH_SET ? hash_insert(s,frame) : hash_missing(s,frame,id);
}
rb_status rb_hash_init(rb_state *s) {
    static const struct { unsigned root, builtin; } internal_methods[]={
        {RB_CORE_HASH_STORE,B_HASH_SET}, {RB_CORE_HASH_PROBE,B_HASH_PROBE},
        {RB_CORE_HASH_MERGE,B_HASH_MERGE}
    };
    static const struct { unsigned root; const char *name; } selectors[]={
        {RB_CORE_HASH_SELECTOR,"hash"}, {RB_CORE_EQL_SELECTOR,"eql?"},
        {RB_CORE_DEFAULT_SELECTOR,"default"}, {RB_CORE_EQ_SELECTOR,"=="},
        {RB_CORE_CASE_EQ_SELECTOR,"==="}, {RB_CORE_LT_SELECTOR,"<"},
        {RB_CORE_PLUS_SELECTOR,"+"}, {RB_CORE_INITIALIZE_SELECTOR,"initialize"},
        {RB_CORE_RESPOND_MISSING_SELECTOR,"respond_to_missing?"},
        {RB_CORE_TO_STR_SELECTOR,"to_str"}, {RB_CORE_TO_HASH_SELECTOR,"to_hash"},
        {RB_CORE_TO_ARY_SELECTOR,"to_ary"}
    };
    rb_class *klass=(rb_class *)rb_header_of(s->core[RB_CORE_HASH]); rb_method *literal; rb_value selector; size_t i;
    rb_status installed=rb_install_methods(s,RB_BOOT_HASH); if (installed!=RB_OK) return installed;
    for (i=0;i<sizeof(selectors)/sizeof(*selectors);++i) {
        selector=rb_intern(s,selectors[i].name,strlen(selectors[i].name));
        if (selector==RB_UNDEF) return RB_OOM;
        rb_root_store(s,&s->core[selectors[i].root],selector);
    }
    for (i=0;i<2;++i) {
        const char *text=i ? "key" : "receiver";
        rb_value name=rb_intern(s,text,strlen(text)); rb_status status;
        if (name==RB_UNDEF) return RB_OOM;
        status=rb_define(s,(rb_class *)rb_header_of(s->core[RB_CORE_KEY_ERROR]),name,NULL,i ? B_KEY_ERROR_KEY : B_KEY_ERROR_RECEIVER);
        if (status!=RB_OK) return status;
    }
    for (i=0;i<sizeof(internal_methods)/sizeof(*internal_methods);++i) {
        literal=(rb_method *)rb_object_new(s,RB_T_METHOD,sizeof(*literal),RB_CORE_COUNT);
        if (!literal) return RB_OOM;
        literal->selector=RB_NIL; literal->builtin_id=internal_methods[i].builtin;
        rb_gc_link(s,&literal->h,&klass->h); literal->owner=klass;
        rb_root_store(s,&s->core[internal_methods[i].root],rb_heap_value(literal));
    }
    return RB_OK;
}
