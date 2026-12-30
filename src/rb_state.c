#include "rb_internal.h"

static void *default_allocator(void *context, void *old, size_t before, size_t after) {
    (void)context; (void)before;
    if (!after) { free(old); return NULL; }
    return realloc(old, after);
}

rb_status rb_scope_open(rb_state *s, rb_handle_scope *scope) {
    if (s && (s->flags & RB_IN_ALLOCATOR)) return RB_BUSY;
    if (!s || !scope) return RB_BAD_HANDLE;
    if (s->next_scope_token == UINT64_MAX || s->scope_depth == UINT32_MAX) return RB_LIMIT;
    scope->state = s; scope->base = s->root_count; scope->previous_token = s->scope_token;
    scope->token = ++s->next_scope_token; scope->depth = ++s->scope_depth;
    s->scope_token = scope->token;
    return RB_OK;
}
rb_status rb_scope_close(rb_handle_scope *scope) {
    rb_state *s = scope ? scope->state : NULL;
    if (s && (s->flags & RB_IN_ALLOCATOR)) return RB_BUSY;
    if (!s || !scope->token || !scope->depth || scope->token != s->scope_token ||
        scope->depth != s->scope_depth || scope->base > s->root_count) return RB_BAD_HANDLE;
    s->root_count = scope->base; s->scope_token = scope->previous_token;
    --s->scope_depth; scope->state = NULL;
    return RB_OK;
}
rb_status rb_handle_push(rb_handle_scope *scope, rb_value v, rb_handle *out) {
    rb_state *s = scope ? scope->state : NULL;
    uint32_t index;
    if (s && (s->flags & RB_IN_ALLOCATOR)) return RB_BUSY;
    if (!s || !out || scope->token != s->scope_token) return RB_BAD_HANDLE;
    if (s->next_handle_serial == UINT64_MAX) return RB_LIMIT;
    rb_root_store(s, &s->handoff, v);
    if (s->root_count == s->root_capacity) {
        uint32_t cap = s->root_capacity ? s->root_capacity * 2 : 32;
        rb_root_slot *p;
        if (cap < s->root_capacity) { s->handoff = RB_NIL; return RB_LIMIT; }
        p = rb_mem(s, s->roots, (size_t)s->root_capacity * sizeof(*p), (size_t)cap * sizeof(*p));
        if (!p) { s->handoff = RB_NIL; return RB_OOM; }
        s->roots = p; s->root_capacity = cap;
    }
    index = s->root_count++;
    rb_root_store(s, &s->roots[index].value, v);
    s->roots[index].serial = ++s->next_handle_serial;
    out->state = s; out->index = index; out->serial = s->roots[index].serial; out->reserved = 0;
    s->handoff = RB_NIL;
    return RB_OK;
}
rb_status rb_handle_get(rb_handle_scope *scope, rb_handle h, rb_value *out) {
    rb_state *s = scope ? scope->state : NULL;
    if (s && (s->flags & RB_IN_ALLOCATOR)) return RB_BUSY;
    if (!s || !out || h.state != s || h.index >= s->root_count || s->roots[h.index].serial != h.serial)
        return RB_BAD_HANDLE;
    *out = s->roots[h.index].value;
    return RB_OK;
}

rb_value rb_string_new(rb_state *s, const char *bytes, size_t size) {
    rb_string *v;
    if (size > UINT32_MAX) return RB_UNDEF;
    v=rb_string_alloc(s,(uint32_t)size);
    if (!v) return RB_UNDEF;
    if (size) memcpy(v->bytes,bytes,size);
    v->length=(uint32_t)size;
    return rb_heap_value(v);
}
rb_value rb_string_copy(rb_state *s, const rb_string *source) {
    rb_value copy=rb_string_new(s,(const char *)source->bytes,source->length);
    if (copy!=RB_UNDEF) ((rb_string *)rb_header_of(copy))->encoding=source->encoding;
    return copy;
}
rb_status rb_fail(rb_state *s, unsigned error, const char *message) {
    rb_exception *e = (rb_exception *)rb_object_new(s, RB_T_EXCEPTION, sizeof(*e), error);
    rb_value text;
    if (!e) return RB_OOM;
    e->message = e->backtrace = e->cause = e->result = RB_NIL;
    if (s->current) rb_gc_store(s, &e->h, &e->cause, s->current->handled_exception);
    text = rb_string_new(s, message, strlen(message));
    if (text == RB_UNDEF) return RB_OOM;
    rb_gc_store(s, &e->h, &e->message, text);
    rb_root_store(s, &s->pending_error, rb_heap_value(e));
    return RB_EXCEPTION;
}
#ifdef RB_PROFILE_VM
static void profile_intern(const char *bytes, size_t size, uint32_t probes) {
    RB_PROFILE(RB_PROF_INTERN,probes);
    if (size==4 && memcmp(bytes,"hash",4)==0) RB_PROFILE(RB_PROF_INTERN_HASH,probes);
    if (size==4 && memcmp(bytes,"eql?",4)==0) RB_PROFILE(RB_PROF_INTERN_EQL,probes);
}
#else
#define profile_intern(bytes,size,probes) ((void)0)
#endif
static inline rb_name *intern_match(const rb_symbol_entry *entry, const char *bytes, size_t size) {
    rb_name *name = (rb_name *)entry->name;
    return name && name->length == size && (!size || !memcmp(name->bytes, bytes, size)) ? name : NULL;
}
rb_value rb_intern(rb_state *s, const char *bytes, size_t size) {
    uint32_t i, bucket;
    rb_name *name;
    if (size > UINT32_MAX - sizeof(*name)) return RB_UNDEF;
    /* Repeated native names (including generated attribute readers) need
     * just one comparison. GC can recycle the index between any two hits. */
    bucket = size ? ((uint32_t)size * 31u + (uint8_t)bytes[0] * 7u +
                     (uint8_t)bytes[size / 2] * 17u + (uint8_t)bytes[size - 1]) & 127u : 0;
    i = s->intern_hint[bucket];
    name = i < s->symbol_count ? intern_match(&s->symbols[i],bytes,size) : NULL;
    if (!name) {
        for (i = 0; i < s->symbol_count; ++i)
            if ((name = intern_match(&s->symbols[i],bytes,size)) != NULL) break;
        profile_intern(bytes,size,i+(name!=NULL)+(s->symbol_count!=0));
    } else profile_intern(bytes,size,1);
    if (name) {
        /* A weak hit can revive an unswept NAME. It is an immutable
         * internal leaf, so retaining it needs no tracing or allocation. */
        if (s->gc.phase == RB_GC_SWEEP) {
            name->h.epoch = s->gc.epoch;
            name->h.color = (uint8_t)((name->h.color & ~RB_GC_COLOR_MASK) | RB_BLACK);
        } else rb_publish(s, &name->h);
    } else {
        if (s->free_symbol != RB_NO_INDEX) i = s->free_symbol;
        else {
            if (s->symbol_count == s->symbol_capacity) {
                uint32_t cap = s->symbol_capacity ? s->symbol_capacity * 2 : 64;
                rb_symbol_entry *p;
                if (cap < s->symbol_capacity) return RB_UNDEF;
                p = rb_mem(s, s->symbols, (size_t)s->symbol_capacity * sizeof(*p), (size_t)cap * sizeof(*p));
                if (!p) return RB_UNDEF;
                s->symbols = p; s->symbol_capacity = cap;
            }
            i = s->symbol_count;
        }
        name = (rb_name *)rb_object_new(s, RB_T_NAME, sizeof(*name) + size, RB_CORE_COUNT);
        if (!name) return RB_UNDEF;
        name->length = (uint32_t)size; name->hash = i;
        if (size) memcpy(name->bytes, bytes, size);
        if (i == s->symbol_count) {
            ++s->symbol_count; s->symbols[i].generation = 1;
        } else s->free_symbol = s->symbols[i].next_free;
        s->symbols[i].name = &name->h;
        s->symbols[i].pair_slot = 0;
    }
    if (i <= UINT16_MAX) s->intern_hint[bucket] = (uint16_t)i;
    return rb_symbol(i, s->symbols[i].generation);
}

rb_table *rb_table_new(rb_state *s, unsigned storage) {
    size_t extra=storage==RB_TABLE_HASH ? rb_hash_buffer_bytes(RB_HASH_INLINE) : 0;
    rb_table *t=(rb_table *)rb_object_alloc(s,RB_T_TABLE,sizeof(*t)+extra,sizeof(*t),RB_CORE_COUNT);
    if (!t) return NULL;
    if (storage==RB_TABLE_PAIRS) { t->h.flags|=RB_TABLE_PAIRS; t->pairs=NULL; }
    else {
        assert(storage==RB_TABLE_HASH);
        t->h.flags|=RB_GC_FAST_FREE;
        t->capacity=t->bucket_count=RB_HASH_INLINE;
        t->entries=(rb_entry *)(t+1); t->buckets=(uint32_t *)(t->entries+RB_HASH_INLINE);
        t->buckets[0]=RB_NO_INDEX; t->buckets[1]=RB_NO_INDEX;
    }
    return t;
}
rb_status rb_pairs_reserve(rb_state *s, rb_table *t, uint32_t need) {
    rb_name_pair *pairs; uint32_t cap=t->capacity ? t->capacity : 4;
    assert(t->h.flags & RB_TABLE_PAIRS);
    if (need<=t->capacity) return RB_OK;
    while (cap<need) { if (cap>UINT32_MAX/2) return RB_LIMIT; cap*=2; }
    if (sizeof(*pairs)>SIZE_MAX/cap) return RB_LIMIT;
    pairs=rb_mem(s,t->pairs,(size_t)t->capacity*sizeof(*pairs),(size_t)cap*sizeof(*pairs));
    if (!pairs) return RB_OOM;
    t->pairs=pairs; t->capacity=cap; return RB_OK;
}
rb_value rb_table_get(rb_table *t, rb_value key) {
    uint32_t i;
    if (!t) return RB_UNDEF;
    if (t->h.flags & RB_TABLE_PAIRS) {
        for (i=0;i<t->used;++i) if (t->pairs[i].key==key) return t->pairs[i].value;
    } else for (i = 0; i < t->used; ++i)
        if (t->entries[i].state && t->entries[i].key == key) return t->entries[i].value;
    return RB_UNDEF;
}
static inline rb_symbol_entry *pair_symbol(rb_state *s, rb_value key) {
    uint32_t index=rb_symbol_index(key);
    if (!rb_is_symbol(key) || index>=s->symbol_count) return NULL;
    rb_symbol_entry *e=&s->symbols[index];
    return e->name && e->generation==rb_symbol_generation(key) ? e : NULL;
}
/* Wide objects leave the shape tree, but repeated names usually retain
 * their positions. The hint is independent of owner, capacity and epoch. */
rb_value rb_pair_get(rb_state *s, rb_table *t, rb_value key) {
    if (!t) return RB_UNDEF;
    assert(t->h.flags & RB_TABLE_PAIRS);
    rb_symbol_entry *e=pair_symbol(s,key);
    if (!e) return rb_table_get(t,key);
    uint32_t i=e->pair_slot;
    if (i<t->used && t->pairs[i].key==key) return t->pairs[i].value;
    for (i=0;i<t->used;++i) if (t->pairs[i].key==key) {
        e->pair_slot=i;
        return t->pairs[i].value;
    }
    return RB_UNDEF;
}
rb_status rb_table_set(rb_state *s, rb_table *t, rb_value key, rb_value value) {
    uint32_t i, vacant=t->used;
    rb_symbol_entry *e=pair_symbol(s,key);
    assert((t->h.flags & RB_TABLE_PAIRS) && key!=RB_UNDEF);
    if (e && (i=e->pair_slot)<t->used && t->pairs[i].key==key) {
        rb_gc_store_fast(s,&t->h,&t->pairs[i].value,value);
        ++t->mutation;
        return RB_OK;
    }
    for (i=0;i<t->used;++i) {
        if (t->pairs[i].key==key) break;
        if (vacant==t->used && t->pairs[i].key==RB_UNDEF) vacant=i;
    }
    if (i==t->used) {
        i=vacant;
        if (i==t->used) {
            rb_status status;
            if (i==UINT32_MAX) return RB_LIMIT;
            status=rb_pairs_reserve(s,t,i+1); if (status!=RB_OK) return status;
            ++t->used;
        }
        ++t->live;
    }
    rb_gc_store(s, &t->h, &t->pairs[i].key, key);
    rb_gc_store(s, &t->h, &t->pairs[i].value, value);
    if (e) e->pair_slot=i;
    ++t->mutation;
    return RB_OK;
}
rb_class *rb_class_of(rb_state *s, rb_value v) {
    unsigned id;
    if (rb_is_heap(v)) return rb_header_of(v)->klass;
    if (rb_is_fixnum(v)) id = RB_CORE_INTEGER;
    else if (rb_is_flonum(v)) id = RB_CORE_FLOAT;
    else if (rb_is_symbol(v)) id = RB_CORE_SYMBOL;
    else id = v == RB_NIL ? RB_CORE_NIL_CLASS : (v == RB_TRUE ? RB_CORE_TRUE_CLASS : RB_CORE_FALSE_CLASS);
    return (rb_class *)rb_header_of(s->core[id]);
}
rb_method *rb_lookup(rb_class *c, rb_value selector) {
    /* Return the selected entry, including a visibility-only override. The
     * executor uses its caller guard and resolves the current superclass body. */
    for (; c; c = c->superclass) {
        if (c->lookup_head) { rb_ancestor *a=c->lookup_head; return rb_lookup_chain(&a,selector); }
        rb_value m = rb_table_get(c->methods, selector);
        if (m != RB_UNDEF) return m==RB_NIL ? NULL : (rb_method *)rb_header_of(m);
    }
    return NULL;
}
/* An unmaterialized singleton has no definitions, undef entries or mixins.
 * Sends and probes start at the first real lookup host. Defining or exposing
 * a singleton first publishes it and invalidates the shared lookup epoch. */
rb_class *rb_lookup_class(rb_state *s, rb_value receiver) {
    rb_class *klass=rb_class_of(s,receiver);
    if (rb_type(receiver,RB_T_CLASS)) {
        rb_class *c=(rb_class *)rb_header_of(receiver);
        while (c->superclass && klass->attached!=rb_heap_value(c)) {
            c=c->superclass; klass=c->h.klass;
        }
    }
    return klass;
}
/* Two pointers per group; no native pointer or padding per method. Group
 * boundaries keep special object/descriptor installation in its original order. */
typedef struct { uint8_t owner,builtin,length; } rb_boot_method;
_Static_assert(sizeof(rb_boot_method)==3 && RB_CORE_COUNT<=UINT8_MAX && B_CORE_LAST<=UINT8_MAX+1u,"bootstrap row width");
#define L(owner,id,text,arity,family) M(owner,id,text)
#define M(owner,id,text) _Static_assert(sizeof(text)>1 && sizeof(text)-1<=UINT8_MAX,"bootstrap selector length");
#define GROUP(group,rows) rows
#include "rb_boot_methods.def"
#undef M
#undef GROUP
#define M(owner,id,text) text
#define GROUP(group,rows) static const char boot_names_##group[]=rows;
#include "rb_boot_methods.def"
#undef M
#undef GROUP
#define M(owner,id,text) {RB_CORE_##owner,B_##id,sizeof(text)-1},
#define GROUP(group,rows) [RB_BOOT_##group]={boot_names_##group,(const rb_boot_method[]){rows {0,0,0}}},
static const struct { const char *names; const rb_boot_method *rows; } boot_methods[]={
#include "rb_boot_methods.def"
};
#undef M
#undef GROUP
#undef L
rb_status rb_install_methods(rb_state *s, enum rb_boot_group group) {
    const rb_boot_method *row=boot_methods[group].rows; const char *text=boot_methods[group].names;
    for (; row->length; ++row) {
        rb_value name=rb_intern(s,text,row->length); rb_status status;
        if (name==RB_UNDEF) return RB_OOM;
        status=rb_define(s,(rb_class *)rb_header_of(s->core[row->owner]),name,NULL,row->builtin);
        if (status!=RB_OK) return status;
        text+=row->length;
    }
    return RB_OK;
}

rb_status rb_boot_constant(rb_state *s, unsigned id, const char *text, size_t length) {
    rb_class *klass=(rb_class *)rb_header_of(s->core[id]);
    rb_class *object=(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
    rb_string *str=(rb_string *)rb_object_new(s,RB_T_STRING,sizeof(*str),RB_CORE_STRING);
    rb_value name;
    if (!str) return RB_OOM;
    str->flags=RB_STR_STATIC_BYTES; str->h.flags|=RB_OBJ_FROZEN; str->encoding=RB_ENC_UTF8;
    str->bytes=(unsigned char *)text; str->length=str->capacity=(uint32_t)length;
    rb_gc_store(s,&klass->h,&klass->name,rb_heap_value(str));
    name=rb_intern(s,text,length);
    return name==RB_UNDEF ? RB_OOM : rb_table_set(s,object->constants,name,s->core[id]);
}
rb_status rb_constants_init(rb_state *s) {
#define BOOT_NAMES(X) \
    X(BASIC_OBJECT,BasicObject) X(MODULE,Module) X(CLASS,Class) X(OBJECT,Object) \
    X(INTEGER,Integer) X(ARRAY,Array) X(STRING,String) X(PROC,Proc) X(BINDING,Binding) \
    X(HASH,Hash) X(FLOAT,Float) X(ENUMERATOR,Enumerator) X(SYMBOL,Symbol) X(ENUMERABLE,Enumerable) X(COMPARABLE,Comparable) X(RANGE,Range) \
    X(EXCEPTION,Exception) X(STANDARD_ERROR,StandardError) X(NO_MEMORY_ERROR,NoMemoryError) \
    X(LOCAL_JUMP_ERROR,LocalJumpError) X(FIBER_ERROR,FiberError) X(TYPE_ERROR,TypeError) \
    X(ARGUMENT_ERROR,ArgumentError) X(NAME_ERROR,NameError) X(NO_METHOD_ERROR,NoMethodError) \
    X(RANGE_ERROR,RangeError) X(SYNTAX_ERROR,SyntaxError) X(STOP_ITERATION,StopIteration) \
    X(RUNTIME_ERROR,RuntimeError) X(ENCODING_ERROR,EncodingError) X(INDEX_ERROR,IndexError) \
    X(FLOAT_DOMAIN_ERROR,FloatDomainError) X(ZERO_DIVISION_ERROR,ZeroDivisionError) \
    X(KEY_ERROR,KeyError) X(FROZEN_ERROR,FrozenError) X(LOAD_ERROR,LoadError) X(SCRIPT_ERROR,ScriptError) \
    X(NIL_CLASS,NilClass) X(TRUE_CLASS,TrueClass) X(FALSE_CLASS,FalseClass)
#define X(id,name) RB_CORE_##id,
    static const uint8_t ids[]={BOOT_NAMES(X)};
#undef X
#define X(id,name) #name "\0"
    static const char names[]=BOOT_NAMES(X);
#undef X
#undef BOOT_NAMES
    rb_class *object = (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
    rb_class *meta; const char *text=names; size_t i;
    rb_table *constants = rb_table_new(s,RB_TABLE_PAIRS);
    if (!constants) return RB_OOM;
    rb_gc_link(s, &object->h, &constants->h); object->constants = constants;
    for (i=0;i<sizeof(ids);++i) {
        size_t n=strlen(text); rb_status status=rb_boot_constant(s,ids[i],text,n);
        if (status!=RB_OK) return status;
        text+=n+1;
    }
    if (rb_install_methods(s,RB_BOOT_EARLY)!=RB_OK) return RB_OOM;
    if (rb_singleton_class(s,s->core[RB_CORE_EXCEPTION],&meta)!=RB_OK) return RB_OOM;
    {
        rb_value name = rb_intern(s, "exception", 9);
        if (name==RB_UNDEF || rb_define(s,meta,name,NULL,B_EXCEPTION_BUILD)!=RB_OK) return RB_OOM;
    }
    {
        rb_status status = rb_objects_init(s);
        if (status == RB_OK) status = rb_dispatch_init(s);
        if (status == RB_OK) status = rb_fibers_init(s);
        if (status == RB_OK) status = rb_install_methods(s,RB_BOOT_CORE);
        if (status == RB_OK) status = rb_install_methods(s,RB_BOOT_KEYS);
        if (status == RB_OK) status = rb_hash_init(s);
        return status == RB_OK ? rb_enumerators_init(s) : status;
    }
}
rb_status rb_open(const rb_config *config, rb_state **out) {
    rb_allocator allocator = config && config->allocator ? config->allocator : default_allocator;
    void *context = config ? config->context : NULL;
    rb_state *s;
    rb_fiber *f;
    unsigned i;
    rb_status status=RB_OOM;
    if (!out) return RB_BAD_HANDLE;
    *out = NULL;
    s = allocator(context, NULL, 0, sizeof(*s));
    if (!s) return RB_OOM;
    memset(s, 0, sizeof(*s));
    s->allocator = allocator; s->allocator_context = context;
    s->heap_limit = config && config->heap_limit ? config->heap_limit : SIZE_MAX;
    s->gc.allocated_bytes = sizeof(*s); s->gc.threshold = 4096; s->flags = RB_BOOT;
    s->lookup_epoch = 1; s->shape_epoch = 1; s->quick_epoch = 1; s->active_quick_epoch = 1;
    s->thread_count = 1; s->next_thread_id = 1; s->thread_report_on_exception = 1;
#if !defined(RB_PROFILE_VM) && !defined(__SANITIZE_ADDRESS__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer)
    if (!(config && config->allocator)) s->fast_alloc = 1;
#endif
#else
    if (!(config && config->allocator)) s->fast_alloc = 1;
#endif
#endif
    s->free_symbol = RB_NO_INDEX;
    for (i = 0; i < RB_CORE_COUNT; ++i) s->core[i] = RB_NIL;
    s->pending_error = s->handoff = RB_NIL;
    for (i = 0; i < RB_CORE_TOP_SELF; ++i) {
        int is_mod = i == RB_CORE_ENUMERABLE || i == RB_CORE_COMPARABLE;
        rb_class *c = (rb_class *)rb_object_new(s, is_mod ? RB_T_MODULE : RB_T_CLASS,
                                              sizeof(*c), RB_CORE_COUNT);
        if (!c) goto fail;
        c->attached = c->name = RB_NIL; s->core[i] = rb_heap_value(c);
    }
    for (i = 0; i < RB_CORE_TOP_SELF; ++i) {
        int is_mod = i == RB_CORE_ENUMERABLE || i == RB_CORE_COMPARABLE;
        rb_class *c = (rb_class *)rb_header_of(s->core[i]);
        c->h.klass = (rb_class *)rb_header_of(s->core[is_mod ? RB_CORE_MODULE : RB_CORE_CLASS]);
        if (i != RB_CORE_BASIC_OBJECT && !is_mod)
            c->superclass = (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
    }
    ((rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]))->superclass =
        (rb_class *)rb_header_of(s->core[RB_CORE_BASIC_OBJECT]);
    ((rb_class *)rb_header_of(s->core[RB_CORE_CLASS]))->superclass =
        (rb_class *)rb_header_of(s->core[RB_CORE_MODULE]);
    for (i = RB_CORE_STANDARD_ERROR; i <= RB_CORE_SCRIPT_ERROR; ++i) {
        unsigned parent = RB_CORE_STANDARD_ERROR;
        if (i == RB_CORE_STANDARD_ERROR || i == RB_CORE_NO_MEMORY_ERROR || i == RB_CORE_SCRIPT_ERROR)
            parent = RB_CORE_EXCEPTION;
        else if (i == RB_CORE_SYNTAX_ERROR || i == RB_CORE_LOAD_ERROR) parent = RB_CORE_SCRIPT_ERROR;
        else if (i == RB_CORE_NO_METHOD_ERROR) parent = RB_CORE_NAME_ERROR;
        else if (i == RB_CORE_STOP_ITERATION || i == RB_CORE_KEY_ERROR) parent = RB_CORE_INDEX_ERROR;
        else if (i == RB_CORE_FLOAT_DOMAIN_ERROR) parent = RB_CORE_RANGE_ERROR;
        else if (i == RB_CORE_FROZEN_ERROR) parent = RB_CORE_RUNTIME_ERROR;
        ((rb_class *)rb_header_of(s->core[i]))->superclass = (rb_class *)rb_header_of(s->core[parent]);
    }
    {
        rb_header *top = rb_object_new(s, RB_T_OBJECT, sizeof(*top), RB_CORE_OBJECT);
        if (!top) goto fail;
        s->core[RB_CORE_TOP_SELF] = rb_heap_value(top);
    }
    f = (rb_fiber *)rb_object_new(s, RB_T_FIBER, sizeof(*f), RB_CORE_FIBER);
    if (!f) goto fail;
    f->identity = ++s->next_identity; f->status = RB_FIBER_RUNNING; f->owner_thread = 1u;
    f->exception = f->entry_proc = f->storage = f->transfer.value = f->handled_exception = RB_NIL;
    f->request.receiver = f->request.selector = f->request.block = f->request.keywords = RB_NIL;
    s->current = s->main_fiber = f;
    if (rb_fail(s, RB_CORE_NO_MEMORY_ERROR, "out of memory") != RB_EXCEPTION) goto fail;
    s->core[RB_CORE_OOM] = s->pending_error; s->pending_error = RB_NIL;
    status=rb_constants_init(s); if (status!=RB_OK) goto fail;
    status=rb_load_init(s); if (status!=RB_OK) goto fail;
    s->flags = 0;
    status=rb_gems_install(s); if (status!=RB_OK) goto fail;
    if (f->values || f->frames || f->continuations) {
        /* These vectors served installation only; no published state has used them. */
        rb_mem(s,f->values,(size_t)f->value_capacity*sizeof(*f->values),0); f->values=NULL; f->value_capacity=0;
        rb_mem(s,f->frames,(size_t)f->frame_capacity*sizeof(*f->frames),0); f->frames=NULL; f->frame_capacity=0;
        rb_mem(s,f->continuations,(size_t)f->cont_capacity*sizeof(*f->continuations),0); f->continuations=NULL; f->cont_capacity=0;
    }
#ifndef RB_NO_GEMS
    rb_collect(s); rb_collect(s);
#endif
    s->gc.threshold = s->gc.allocated_bytes >> 2;
    if (s->gc.threshold < 4096) s->gc.threshold = 4096;
    s->gc.old_bytes = s->gc.allocated_bytes;
    s->gc.major_threshold = s->gc.old_bytes + (s->gc.old_bytes > 262144u ? s->gc.old_bytes : 262144u);
    s->gc.debt = 0; *out = s;
    return RB_OK;
fail:
    rb_close(s); return status;
}
void rb_close(rb_state *s) {
    rb_header *h, *next;
    if (!s) return;
    if (s->flags & RB_IN_ALLOCATOR) return;
    rb_threads_shutdown(s);
    s->flags |= RB_BOOT;
#if RB_ENABLE_JIT
    rb_jit_release(s);
#endif
    rb_call_cache_clear(s);
    for (h = s->gc.objects; h; h = next) { next = h->alloc_next; rb_object_free(s, h); }
    for (h = s->gc.old; h; h = next) { next = h->alloc_next; rb_object_free(s, h); }
    for (h = s->gc.unswept; h; h = next) { next = h->alloc_next; rb_object_free(s, h); }
    for (h = s->gc.unswept_old; h; h = next) { next = h->alloc_next; rb_object_free(s, h); }
    if (s->gc.rem_old) { free(s->gc.rem_old); s->gc.rem_old = NULL; s->gc.rem_count = s->gc.rem_cap = 0; }
    for (uint32_t c = 0; c < s->shape_chunk_count; ++c)
        rb_mem(s, s->shape_chunks[c], RB_SHAPE_CHUNK * sizeof(rb_shape), 0);
    if (s->roots) rb_mem(s, s->roots, (size_t)s->root_capacity * sizeof(*s->roots), 0);
    if (s->symbols) rb_mem(s, s->symbols, (size_t)s->symbol_capacity * sizeof(*s->symbols), 0);
    if (s->natives) rb_mem(s, s->natives, (size_t)s->native_capacity * sizeof(*s->natives), 0);
    rb_pool_drain(s);
    s->allocator(s->allocator_context, s, sizeof(*s), 0);
}
void rb_get_stats(const rb_state *s, rb_stats *out) {
    out->heap_bytes = (size_t)s->gc.allocated_bytes; out->peak_bytes = s->peak_bytes;
    out->collections = s->collections; out->instructions = s->instructions;
    out->stack_growths = s->stack_growths;
}

rb_status rb_set_jit_limit(rb_state *s, size_t max_code_bytes) {
    if (!s) return RB_BAD_HANDLE;
    if (s->flags & (RB_IN_ALLOCATOR | RB_BOOT)) return RB_BUSY;
#if RB_ENABLE_JIT && RB_JIT_X64
    if (max_code_bytes && (!s->fast_alloc || rb_gc_observed ||
        max_code_bytes < RB_JIT_PAGE || max_code_bytes > RB_JIT_LIMIT)) return RB_LIMIT;
    if (max_code_bytes == s->jit_limit && s->jit_mode == RB_JIT_DIRECT) return RB_OK;
    rb_jit_release(s);
    s->jit_limit = (uint32_t)max_code_bytes;
    if (max_code_bytes) s->jit_mode = RB_JIT_DIRECT;
    return RB_OK;
#else
    return max_code_bytes ? RB_LIMIT : RB_OK;
#endif
}
