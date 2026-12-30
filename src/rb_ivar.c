#include "rb_internal.h"

static const rb_shape *shape_find(const rb_shape *shape, rb_value name) {
    for (; shape; shape=shape->parent) if (shape->name==name) return shape;
    return NULL;
}

void rb_shape_release(rb_state *s, rb_shape *shape) {
    while (shape && !--shape->references) {
        shape->child_hint = 0;
        shape->flags &= (uint8_t)~RB_SHAPE_OLD_NAMES;
#if RB_ENABLE_JIT && RB_JIT_X64
        if (shape->flags & RB_SHAPE_JIT_USED) {
            shape->flags &= (uint8_t)~RB_SHAPE_JIT_USED;
            if (s->jit_mode && s->jit) rb_jit_forget_shape(s, shape);
        }
#endif
        if (s->shape_epoch == UINT64_MAX) {
            memset(s->ivar_cache, 0, sizeof(s->ivar_cache));
            memset(s->ivar_set_cache, 0, sizeof(s->ivar_set_cache));
            s->shape_epoch = 1;
        } else ++s->shape_epoch;
        shape = shape->parent;
    }
}

bool rb_ivar_name(const rb_state *s, rb_value value) {
    const rb_symbol_entry *symbol;
    const rb_name *name;
    uint32_t i, index;
    if (!rb_is_symbol(value)) return false;
    index=rb_symbol_index(value);
    if (index>=s->symbol_count) return false;
    symbol=&s->symbols[index];
    if (!symbol->name || symbol->generation!=rb_symbol_generation(value)) return false;
    name=(const rb_name *)symbol->name;
    if (name->length<2 || name->bytes[0]!='@') return false;
    for (i=1;i<name->length;++i) {
        unsigned char ch=name->bytes[i];
        if (!(ch=='_' || (ch>='A' && ch<='Z') || (ch>='a' && ch<='z') || (i>1 && ch>='0' && ch<='9')))
            return false;
    }
    return true;
}

rb_value rb_ivar_get(rb_value receiver, rb_value name) {
    rb_table *table=rb_is_heap(receiver) ? rb_header_of(receiver)->ivars : NULL;
    if (table && (table->h.flags & RB_TABLE_SHAPED)) {
        const rb_shape *shape=shape_find(table->shape,name);
        return shape ? *rb_shape_slot(table,shape->slot) : RB_UNDEF;
    }
    return rb_table_get(table,name);
}

rb_status rb_ivars_copy(rb_state *s, rb_header *destination, rb_table *source) {
    rb_table *table;
    rb_status status;
    uint32_t i, used;
    int shaped;
    if (!source) return RB_OK;
    shaped=(source->h.flags & RB_TABLE_SHAPED)!=0;
    used=shaped ? rb_shape_count(source) : source->used;
    table=rb_table_new(s,RB_TABLE_PAIRS);
    if (!table) return RB_OOM;
    status=rb_pairs_reserve(s,table,used);
    if (status!=RB_OK) return status;
    for (i=0;i<used;++i) {
        rb_value key=shaped ? rb_shape_key(source->shape,i) : source->pairs[i].key;
        rb_value value=shaped ? *rb_shape_slot(source,i) : source->pairs[i].value;
        rb_gc_store(s,&table->h,&table->pairs[i].key,key);
        rb_gc_store(s,&table->h,&table->pairs[i].value,value);
        if (key!=RB_UNDEF) ++table->live;
    }
    table->used=used;
    rb_gc_link(s,destination,&table->h);
    destination->ivars=table;
    return RB_OK;
}

#if RB_IVAR_SHAPES
static rb_shape *shape_alloc_chunk(rb_state *s) {
    if (s->shape_chunk_count >= RB_SHAPE_CHUNKS) return NULL;
    rb_value pending = s->pending_error;
    size_t bytes = RB_SHAPE_CHUNK * sizeof(rb_shape);
    rb_shape *chunk = rb_mem(s, NULL, 0, bytes);
    if (!chunk) {
        s->pending_error = pending;
        return NULL;
    }
    memset(chunk, 0, bytes);
    uint32_t base = (uint32_t)s->shape_chunk_count * RB_SHAPE_CHUNK;
    for (uint32_t j = 0; j < RB_SHAPE_CHUNK; ++j)
        chunk[j].id = (uint16_t)(base + j + 1u);
    s->shape_chunks[s->shape_chunk_count++] = chunk;
    return chunk;
}

static inline uint32_t shape_trans_slot(const rb_shape *parent, rb_value name) {
    uint32_t pid = parent ? (uint32_t)parent->id : 0u;
    uint32_t k = (uint32_t)(name >> 3) ^ (uint32_t)(name >> 27);
    return (pid * 37u ^ k) & 255u;
}

/* A vacant descriptor has no table or child referring to it. Its stale
 * contents are ignored, so the registry never roots a Symbol or a table. */
static rb_shape *shape_transition(rb_state *s, rb_shape *parent, rb_value name) {
    rb_shape *vacant=NULL;
    uint16_t hint=parent ? parent->child_hint : s->root_shape_hint;
    if (hint) {
        rb_shape *h=rb_shape_by_id(s,hint);
        if (h && h->references && h->parent==parent && h->name==name) return h;
    }
    uint32_t tslot=shape_trans_slot(parent,name);
    uint16_t tid=s->shape_trans_cache[tslot];
    if (tid) {
        rb_shape *h=rb_shape_by_id(s,tid);
        if (h && h->references && h->parent==parent && h->name==name) {
            if (parent) parent->child_hint=tid;
            else s->root_shape_hint=tid;
            return h;
        }
    }
    for (uint32_t c=0; c<s->shape_chunk_count; ++c) {
        rb_shape *chunk=s->shape_chunks[c];
        for (uint32_t i=0; i<RB_SHAPE_CHUNK; ++i) {
            rb_shape *shape=&chunk[i];
            if (shape->references) {
                if (shape->parent==parent && shape->name==name) {
                    if (parent) parent->child_hint=shape->id;
                    else s->root_shape_hint=shape->id;
                    s->shape_trans_cache[tslot]=shape->id;
                    return shape;
                }
            } else if (!vacant) vacant=shape;
        }
    }
    if (!vacant) vacant=shape_alloc_chunk(s);
    return vacant;
}

static void shape_append(rb_state *s, rb_table *table, rb_shape *shape, rb_value name, rb_value value) {
    rb_shape *parent=table->shape;
    uint32_t slot=rb_shape_count(table);
    uint16_t idx=shape->id;
    if (!shape->references) {
        shape->parent=parent;
        shape->name=name;
        shape->slot=(uint8_t)slot;
        shape->mark_epoch=0;
        shape->child_hint=0;
        shape->flags=0;
        if (parent) ++parent->references;
    }
    if (parent) parent->child_hint=idx;
    else s->root_shape_hint=idx;
    s->shape_trans_cache[shape_trans_slot(parent,name)]=idx;
    ++shape->references;
    rb_shape_release(s,parent);
    rb_gc_store_fast(s,&table->h,rb_shape_slot(table,slot),value);
    rb_gc_barrier_value_fast(s,&table->h,name);
    table->shape=shape;
}

static rb_status shape_to_pairs(rb_state *s, rb_table *table) {
    uint32_t i, used=rb_shape_count(table), capacity=RB_SHAPE_FIELDS;
    while (capacity<=used) capacity*=2;
    rb_name_pair *pairs=rb_mem(s,NULL,0,(size_t)capacity*sizeof(*pairs));
    if (!pairs) return RB_OOM;
    /* Keep key/value cursor positions stable if this table is being traced. */
    for (i=0;i<used;++i) {
        pairs[i].key=rb_shape_key(table->shape,i);
        pairs[i].value=*rb_shape_slot(table,i);
    }
    rb_shape_release(s,table->shape);
    table->buckets=NULL;
    table->pairs=pairs;
    table->used=table->live=used;
    table->capacity=capacity;
    table->bucket_count=0;
    table->mutation=0;
    table->h.flags=(uint8_t)((table->h.flags & ~RB_TABLE_SHAPED)|RB_TABLE_PAIRS);
    return RB_OK;
}
#endif

rb_status rb_ivar_set(rb_state *s, rb_value receiver, rb_value name, rb_value value) {
    rb_header *owner;
    rb_table *table;
    rb_status status;
    if (!rb_is_heap(receiver) || (rb_header_of(receiver)->flags & RB_OBJ_FROZEN) ||
        rb_type(receiver,RB_T_BIGINT) || rb_type(receiver,RB_T_FLOAT))
        return rb_fail(s,RB_CORE_FROZEN_ERROR,"can't modify frozen object");
    owner=rb_header_of(receiver);
    table=owner->ivars;
#if RB_IVAR_SHAPES
    if (table && (table->h.flags & RB_TABLE_SHAPED)) {
        const rb_shape *existing=shape_find(table->shape,name);
        rb_shape *shape;
        if (existing) {
            rb_gc_store_fast(s,&table->h,rb_shape_slot(table,existing->slot),value);
            return RB_OK;
        }
        shape=rb_shape_fits(table,rb_shape_count(table)) ? shape_transition(s,table->shape,name) : NULL;
        if (shape) { shape_append(s,table,shape,name,value); return RB_OK; }
        /* If an in-place object overflows during initialize (e.g., deep super chain
         * or helper method), expand the constructor's inline budget for future instances. */
        if (owner==&table->h && rb_shape_count(table)<RB_INLINE_FIELDS && s->current) {
            rb_fiber *f=s->current;
            uint32_t fi=f->frame_count, lim=fi>4u ? fi-4u : 0u;
            while (fi>lim) {
                rb_frame *fr=&f->frames[--fi];
                if ((fr->flags & RB_F_CONSTRUCT) && fr->self==receiver &&
                    fr->code && (fr->code->h.flags & RB_CODE_INITIAL_IVAR)) {
                    uint16_t full=(uint16_t)(sizeof(rb_inline_object)+
                        (RB_INLINE_FIELDS-RB_SHAPE_FIELDS)*sizeof(rb_value));
                    if (fr->code->instance_bytes<full) fr->code->instance_bytes=full;
                    break;
                }
            }
        }
        status=shape_to_pairs(s,table);
        if (status!=RB_OK) return status;
    }
#endif
    if (table) return rb_table_set(s,table,name,value);
    table=rb_table_new(s,RB_TABLE_PAIRS);
    if (!table) return RB_OOM;
#if RB_IVAR_SHAPES
    if (!s->shape_chunk_count) (void)shape_alloc_chunk(s);
    if (s->shape_chunk_count) {
        rb_shape *shape=shape_transition(s,NULL,name);
        if (shape) {
            table->h.flags=(uint8_t)((table->h.flags & ~RB_TABLE_PAIRS)|RB_TABLE_SHAPED);
            table->shape=NULL;
            shape_append(s,table,shape,name,value);
            rb_gc_link(s,owner,&table->h);
            owner->ivars=table;
            return RB_OK;
        }
    }
#endif
    status=rb_table_set(s,table,name,value);
    if (status!=RB_OK) return status;
    rb_gc_link(s,owner,&table->h);
    owner->ivars=table;
    return RB_OK;
}
