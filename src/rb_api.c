#include "rb_internal.h"

static rb_status api_scope(rb_handle_scope *scope) {
    rb_state *s = scope ? scope->state : NULL;
    if (s && (s->flags & RB_IN_ALLOCATOR)) return RB_BUSY;
    if (!s || !scope->token || scope->token != s->scope_token ||
        !scope->depth || scope->depth != s->scope_depth || scope->base > s->root_count)
        return RB_BAD_HANDLE;
    return RB_OK;
}

/* The output is published only after every input has been consumed. The saved
 * watermark includes its slot, but excludes all compiler/callback temporaries. */
static rb_status api_result(rb_handle_scope *saved, rb_handle slot, rb_status status,
                            rb_value value, rb_handle *out) {
    rb_state *s = saved->state;
    if (status == RB_OK) s->pending_error = RB_NIL;
    else if (status == RB_TRANSFER) value = s->current->transfer.value;
    else {
        if (status == RB_LIMIT) {
            if (rb_fail(s, RB_CORE_RANGE_ERROR, "execution resource limit exceeded") == RB_OOM)
                status = RB_OOM;
        } else if (status == RB_EXCEPTION && s->pending_error == RB_NIL)
            status = rb_fail(s, RB_CORE_RUNTIME_ERROR, "execution failed without an exception");
        if (status == RB_OOM) rb_root_store(s, &s->pending_error, s->core[RB_CORE_OOM]);
        value = s->pending_error;
    }
    rb_root_store(s, &s->roots[slot.index].value, value);
    s->root_count = saved->base; s->scope_token = saved->token; s->scope_depth = saved->depth;
    if (s->current==s->main_fiber) rb_stack_trim(s,s->main_fiber);
    *out = slot;
    return status;
}

static rb_status evaluate(int from_file,rb_handle_scope *scope,const char *source,size_t length,const char *filename,int64_t first_line,
                        const rb_handle *binding,rb_handle *result) {
    rb_state *s;
    rb_handle_scope roots, saved;
    rb_handle slot;
    rb_value text, v = RB_NIL, bind = RB_NIL;
    rb_binding *b = NULL;
    rb_code *code = NULL;
    rb_status status = api_scope(scope);
    rb_target home = {0,0};
    uint32_t boundary, base;
    if (status != RB_OK) return status;
    s = scope->state;
    if ((!source && length) || !result) return RB_BAD_HANDLE;
    if (length>RB_SOURCE_LIMIT) return RB_LIMIT;
    if (binding) {
        status = rb_handle_get(scope, *binding, &bind);
        if (status != RB_OK) return status;
    }
    if (s->current->transfer.kind != RB_X_NONE) return RB_TRANSFER;
    status = rb_handle_push(scope, RB_NIL, &slot);
    if (status != RB_OK) return status;
    saved = *scope; saved.base = s->root_count;
    base = s->current->value_count; boundary = s->current->frame_count;
    s->pending_error = RB_NIL;
    status = rb_scope_open(s, &roots);
    if (status == RB_OK && binding) {
        if (!rb_type(bind, RB_T_BINDING)) status = rb_fail(s, RB_CORE_TYPE_ERROR, "Binding required");
        else { b = (rb_binding *)rb_header_of(bind); home = b->return_home; }
    }
    if (status == RB_OK && !from_file) {
        text = rb_string_new(s, source, length);
        if (text == RB_UNDEF) status = RB_OOM;
        else rb_root_store(s, &s->roots[slot.index].value, text);
    } else text = RB_NIL;
    if (status==RB_OK && from_file) status=rb_file_code(s,filename,&code);
    else if (status==RB_OK) {rb_value file=filename ? rb_string_new(s,filename,strlen(filename)) : RB_NIL;
        status=file==RB_UNDEF ? RB_OOM : rb_compile_named(s,text,b,file,first_line,&code);}
    if (status == RB_OK) {
        rb_root_store(s, &s->roots[slot.index].value, rb_heap_value(code));
        status = rb_push_code(s, code, b ? b->env : NULL, b,
                              b ? b->self : s->core[RB_CORE_TOP_SELF], home, 0, 0, RB_NO_INDEX);
    }
    if (status == RB_OK) {
        s->current->frames[boundary].flags |= RB_F_API_BOUNDARY;
        status = rb_run(s, boundary, &v);
    }
    s->current->value_count = base;
    rb_request_clear(s);
    return api_result(&saved, slot, status, v, result);
}
rb_status rb_eval_named(rb_handle_scope *scope,const char *source,size_t length,const char *filename,int64_t first_line,
                        const rb_handle *binding,rb_handle *result) {
    return evaluate(0,scope,source,length,filename,first_line,binding,result);
}
rb_status rb_eval_file(rb_handle_scope *scope,const char *path,rb_handle *out) {
    if (!path) return RB_BAD_HANDLE;
    return evaluate(1,scope,NULL,0,path,1,NULL,out);
}
rb_status rb_add_load_path(rb_handle_scope *scope,const char *directory) {
    rb_value path; rb_state *s;
    rb_status status=api_scope(scope);
    if (status!=RB_OK) return status;
    if (!directory) return RB_BAD_HANDLE;
    s=scope->state;
    path=rb_string_new(s,directory,strlen(directory));
    if (path==RB_UNDEF) return RB_OOM;
    return rb_array_append(s,(rb_array *)rb_header_of(s->core[RB_CORE_LOAD_PATH]),path);
}
rb_status rb_eval(rb_handle_scope *scope,const char *source,size_t length,const rb_handle *binding,rb_handle *result) {
    return rb_eval_named(scope,source,length,NULL,1,binding,result);
}
rb_status rb_call(rb_handle_scope *scope, rb_handle receiver, const char *method,
                  uint32_t argc, const rb_handle *arguments, rb_handle *result) {
    rb_state *s;
    rb_handle_scope roots, saved;
    rb_handle slot;
    rb_value recv, name, out = RB_NIL;
    rb_status status = api_scope(scope);
    uint32_t i, base, boundary;
    if (status != RB_OK) return status;
    s = scope->state;
    if (!method || !result || (argc && !arguments)) return RB_BAD_HANDLE;
    status = rb_handle_get(scope, receiver, &recv); if (status != RB_OK) return status;
    base = s->current->value_count; boundary = s->current->frame_count;
    if (argc > UINT32_MAX-base) return RB_LIMIT;
    for (i = 0; i < argc; ++i) {
        rb_value v;
        status = rb_handle_get(scope, arguments[i], &v);
        if (status != RB_OK) return status;
    }
    if (s->current->transfer.kind != RB_X_NONE) return RB_TRANSFER;
    status = rb_handle_push(scope, RB_NIL, &slot);
    if (status != RB_OK) return status;
    saved = *scope; saved.base = s->root_count;
    s->pending_error = RB_NIL;
    status = rb_scope_open(s, &roots);
    if (status == RB_OK) status = rb_stack_reserve(s, base+argc, boundary, s->current->cont_count);
    for (i = 0; status == RB_OK && i < argc; ++i) {
        rb_value v;
        /* Handles were checked before entering the private scope. No host
         * callback runs until the complete indexed argument window is ready. */
        v = s->roots[arguments[i].index].value;
        rb_root_store(s, &s->current->values[base+i], v);
        ++s->current->value_count;
    }
    if (status == RB_OK) {
        name = rb_intern(s, method, strlen(method));
        if (name == RB_UNDEF) status = RB_OOM;
        else {
            rb_root_store(s, &s->current->request.receiver, recv);
            rb_root_store(s, &s->current->request.selector, name);
            s->current->request.block = RB_NIL;
            s->current->request.keywords = RB_UNDEF;
            s->current->request.args_base = base; s->current->request.argc = argc;
            s->current->request.destination = RB_NO_INDEX; s->current->request.call_flags=0;
            status = rb_start_call(s);
        }
    }
    if (status == RB_OK) {
        s->current->frames[boundary].flags |= RB_F_API_BOUNDARY;
        status = rb_run(s, boundary, &out);
    }
    s->current->value_count = base;
    rb_request_clear(s);
    return api_result(&saved, slot, status, out, result);
}
rb_status rb_get_integer(rb_handle_scope *scope, rb_handle h, int64_t *out) {
    rb_value v;
    rb_status status = api_scope(scope);
    if (status != RB_OK) return status;
    if (!out) return RB_BAD_HANDLE;
    status = rb_handle_get(scope, h, &v);
    if (status != RB_OK) return status;
    if (rb_is_fixnum(v)) { *out = rb_fixnum_get(v); return RB_OK; }
    if (rb_type(v, RB_T_BIGINT)) {
        rb_bigint *b = (rb_bigint *)rb_header_of(v);
        uint64_t u = b->length ? b->limbs[0] : 0;
        if (b->length > 2) return RB_LIMIT;
        if (b->length == 2) u |= (uint64_t)b->limbs[1] << 32;
        if (u > (uint64_t)INT64_MAX + (b->sign < 0)) return RB_LIMIT;
        *out = b->sign < 0 ? (u == (UINT64_C(1)<<63) ? INT64_MIN : -(int64_t)u) : (int64_t)u;
        return RB_OK;
    }
    return rb_fail(scope->state, RB_CORE_TYPE_ERROR, "Integer required");
}
rb_status rb_get_float(rb_handle_scope *scope, rb_handle h, double *out) {
    rb_value v; uint64_t bits;
    rb_status status=api_scope(scope);
    if (status!=RB_OK) return status;
    if (!out) return RB_BAD_HANDLE;
    status=rb_handle_get(scope,h,&v);
    if (status!=RB_OK) return status;
    if (!rb_float_bits(v,&bits)) return rb_fail(scope->state,RB_CORE_TYPE_ERROR,"Float required");
    memcpy(out,&bits,sizeof(*out)); return RB_OK;
}
rb_status rb_copy_string(rb_handle_scope *scope, rb_handle h, char *out, size_t capacity, size_t *length) {
    rb_value v;
    rb_string *str;
    rb_status status = api_scope(scope);
    if (status != RB_OK) return status;
    status = rb_handle_get(scope, h, &v);
    if (status != RB_OK) return status;
    if (rb_type(v, RB_T_EXCEPTION)) v = ((rb_exception *)rb_header_of(v))->message;
    if (!rb_type(v, RB_T_STRING)) return rb_fail(scope->state, RB_CORE_TYPE_ERROR, "String required");
    str = (rb_string *)rb_header_of(v);
    if (length) *length = str->length;
    if (capacity < str->length || (!out && str->length)) return RB_LIMIT;
    if (str->length) memcpy(out, str->bytes, str->length);
    return RB_OK;
}
rb_status rb_error(rb_handle_scope *scope, rb_handle *out) {
    rb_status status = api_scope(scope);
    if (status != RB_OK) return status;
    return rb_handle_push(scope, scope->state->pending_error, out);
}
static rb_status add_native(rb_state *s, rb_class *owner, const char *name, rb_native_function function,
                            void *context, int private_method) {
    rb_value symbol;
    uint32_t index;
    rb_status status;
    if (!s || !name || !function) return RB_BAD_HANDLE;
    if (s->flags & RB_IN_ALLOCATOR) return RB_BUSY;
    if (s->current->transfer.kind != RB_X_NONE) return RB_TRANSFER;
    index = s->native_count;
    if (index > UINT32_MAX-B_NATIVE) return RB_LIMIT;
    if (index == s->native_capacity) {
        uint32_t cap = s->native_capacity ? s->native_capacity * 2 : 4;
        rb_native_entry *p;
        size_t bytes = (size_t)cap*sizeof(*p);
        if (cap < s->native_capacity || cap > UINT32_MAX-B_NATIVE || bytes/sizeof(*p) != cap)
            return RB_LIMIT;
        p = rb_mem(s, s->natives, (size_t)s->native_capacity*sizeof(*p), bytes);
        if (!p) return RB_OOM;
        s->natives=p; s->native_capacity=cap;
    }
    symbol=rb_intern(s,name,strlen(name));
    if (symbol==RB_UNDEF) return RB_OOM;
    status=private_method ? rb_define_private(s,owner,symbol,B_NATIVE+index) :
                            rb_define(s,owner,symbol,NULL,B_NATIVE+index);
    if (status!=RB_OK) return status;
    s->natives[index].function=function; s->natives[index].context=context;
    ++s->native_count; return RB_OK;
}
rb_status rb_api_drive(rb_state *s, rb_handle *result) {
    rb_handle_scope scope, roots, saved;
    rb_handle slot;
    rb_value v = RB_NIL;
    rb_status status;
    if (!s || !result) return RB_BAD_HANDLE;
    scope.state = s; scope.token = s->scope_token; scope.previous_token = 0;
    scope.base = 0; scope.depth = s->scope_depth;
    status = api_scope(&scope);
    if (status != RB_OK) return status;
    if (s->current->transfer.kind != RB_X_NONE) return RB_TRANSFER;
    status = rb_handle_push(&scope, RB_NIL, &slot);
    if (status != RB_OK) return status;
    saved = scope; saved.base = s->root_count;
    s->pending_error = RB_NIL;
    status = rb_scope_open(s, &roots);
    if (status == RB_OK) {
        if (s->current->frame_count) s->current->frames[0].flags |= RB_F_API_BOUNDARY;
        status = rb_run(s, 0, &v);
    }
    rb_request_clear(s);
    return api_result(&saved, slot, status, v, result);
}
rb_status rb_compile_source(rb_handle_scope *scope, rb_handle source, rb_handle binding,
                             rb_handle filename, int64_t first_line, rb_handle *code) {
    rb_value v, b, file;
    rb_code *compiled = NULL;
    rb_handle_scope roots, saved;
    rb_handle slot;
    rb_status status = api_scope(scope);
    rb_state *s;
    if (status != RB_OK) return status;
    if (!code) return RB_BAD_HANDLE;
    s = scope->state;
    status = rb_handle_get(scope, source, &v); if (status != RB_OK) return status;
    status = rb_handle_get(scope, binding, &b); if (status != RB_OK) return status;
    status=rb_handle_get(scope,filename,&file); if (status!=RB_OK) return status;
    if (s->current->transfer.kind != RB_X_NONE) return RB_TRANSFER;
    status = rb_handle_push(scope, RB_NIL, &slot);
    if (status != RB_OK) return status;
    saved = *scope; saved.base = s->root_count;
    s->pending_error = RB_NIL;
    status = rb_scope_open(s, &roots);
    if (status == RB_OK && !rb_type(b, RB_T_BINDING)) status = rb_fail(s, RB_CORE_TYPE_ERROR, "Binding required");
    if (status == RB_OK && !rb_type(file, RB_T_STRING)) status = rb_fail(s, RB_CORE_TYPE_ERROR, "filename must be String");
    if (status==RB_OK) status=rb_compile_named(s,v,(rb_binding *)rb_header_of(b),file,first_line,&compiled);
    return api_result(&saved, slot, status, status == RB_OK ? rb_heap_value(compiled) : RB_NIL, code);
}

#define TRY(expr) do { rb_status status_=(expr); if (status_!=RB_OK) return status_; } while (0)

rb_status rb_define_native(rb_state *s,const char *name,rb_native_function fn,void *ctx) {
    if (!s) return RB_BAD_HANDLE;
    return add_native(s,(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]),name,fn,ctx,0);
}
rb_status rb_install_builtin(rb_state *s,rb_extension_init init) {
    rb_handle_scope scope;
    rb_status status;
    if (!s || !init) return RB_BAD_HANDLE;
    TRY(rb_scope_open(s,&scope));
    status=init(&scope);
    s->root_count=scope.base; s->scope_token=scope.previous_token; s->scope_depth=scope.depth-1;
    return status;
}
static rb_status api_owner(rb_handle_scope *scope,const rb_handle *owner,rb_class **out) {
    rb_value v;
    TRY(api_scope(scope));
    if (owner) { TRY(rb_handle_get(scope,*owner,&v)); }
    else v=scope->state->core[RB_CORE_OBJECT];
    if (!rb_type(v,RB_T_CLASS) && !rb_type(v,RB_T_MODULE))
        return rb_fail(scope->state,RB_CORE_TYPE_ERROR,"Class or Module required");
    *out=(rb_class *)rb_header_of(v);
    return RB_OK;
}
static rb_status api_constant(rb_handle_scope *scope,const rb_handle *owner,const char *name,
                              rb_class **klass,rb_value *key) {
    TRY(api_owner(scope,owner,klass));
    if (!name || *name<'A' || *name>'Z') return RB_BAD_HANDLE;
    *key=rb_intern(scope->state,name,strlen(name));
    return *key==RB_UNDEF ? RB_OOM : RB_OK;
}
rb_status rb_get_constant(rb_handle_scope *scope,const rb_handle *owner,const char *name,rb_handle *out) {
    rb_class *klass; rb_value key,v;
    TRY(api_constant(scope,owner,name,&klass,&key));
    v=rb_table_get(klass->constants,key);
    if (v==RB_UNDEF || rb_type(v,RB_T_AUTOLOAD)) return rb_fail(scope->state,RB_CORE_NAME_ERROR,"uninitialized constant");
    return rb_handle_push(scope,v,out);
}
rb_status rb_define_constant(rb_handle_scope *scope,const rb_handle *owner,const char *name,rb_handle value) {
    rb_class *klass; rb_value key,v;
    TRY(api_constant(scope,owner,name,&klass,&key));
    TRY(rb_handle_get(scope,value,&v));
    return rb_const_store(scope->state,klass,key,v);
}
static rb_status api_namespace(rb_handle_scope *scope,const rb_handle *owner,const char *name,
                               const rb_handle *parent,int module,rb_handle *out) {
    rb_class *space,*superclass=NULL,*klass; rb_value key,v;
    rb_state *s;
    if (!out) return RB_BAD_HANDLE;
    TRY(api_constant(scope,owner,name,&space,&key));
    s=scope->state;
    if (!module) {
        TRY(api_owner(scope,parent,&superclass));
        if (superclass->h.type!=RB_T_CLASS || superclass->attached!=RB_NIL ||
            rb_heap_value(superclass)==s->core[RB_CORE_CLASS])
            return rb_fail(s,RB_CORE_TYPE_ERROR,"invalid superclass");
    }
    v=rb_table_get(space->constants,key);
    if (v==RB_UNDEF) {
        TRY(rb_namespace_new(s,space,key,superclass,&klass));
        v=rb_heap_value(klass);
    } else if (!rb_type(v,module ? RB_T_MODULE : RB_T_CLASS) ||
               (parent && ((rb_class *)rb_header_of(v))->superclass!=superclass))
        return rb_fail(s,RB_CORE_TYPE_ERROR,"incompatible namespace");
    return rb_handle_push(scope,v,out);
}
rb_status rb_define_module(rb_handle_scope *sc,const rb_handle *owner,const char *name,rb_handle *out) {
    return api_namespace(sc,owner,name,NULL,1,out);
}
rb_status rb_define_class(rb_handle_scope *sc,const rb_handle *owner,const char *name,const rb_handle *parent,rb_handle *out) {
    return api_namespace(sc,owner,name,parent,0,out);
}
rb_status rb_define_method(rb_handle_scope *sc,rb_handle owner,const char *name,rb_native_function fn,void *ctx) {
    rb_class *klass;
    TRY(api_owner(sc,&owner,&klass));
    if (klass->h.flags&RB_OBJ_FROZEN) return rb_fail(sc->state,RB_CORE_FROZEN_ERROR,"frozen namespace");
    return add_native(sc->state,klass,name,fn,ctx,0);
}
rb_status rb_define_singleton_method(rb_handle_scope *sc,rb_handle recv,const char *name,rb_native_function fn,void *ctx) {
    rb_class *klass; rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,recv,&v));
    if (rb_is_heap(v) && (rb_header_of(v)->flags&RB_OBJ_FROZEN))
        return rb_fail(sc->state,RB_CORE_FROZEN_ERROR,"frozen receiver");
    TRY(rb_singleton_class(sc->state,v,&klass));
    return add_native(sc->state,klass,name,fn,ctx,0);
}
rb_status rb_define_module_function(rb_handle_scope *sc,rb_handle owner,const char *name,rb_native_function fn,void *ctx) {
    rb_class *klass;
    TRY(api_owner(sc,&owner,&klass));
    if (klass->h.type!=RB_T_MODULE) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"Module required");
    TRY(rb_define_singleton_method(sc,owner,name,fn,ctx));
    return add_native(sc->state,klass,name,fn,ctx,1);
}
rb_status rb_raise(rb_handle_scope *sc,rb_handle exception,const char *message) {
    rb_class *klass; rb_state *s; rb_status status;
    if (!message) return RB_BAD_HANDLE;
    TRY(api_owner(sc,&exception,&klass)); s=sc->state;
    if (klass->h.type!=RB_T_CLASS || !rb_class_has(klass,(rb_class *)rb_header_of(s->core[RB_CORE_EXCEPTION])))
        return rb_fail(s,RB_CORE_TYPE_ERROR,"exception class required");
    status=rb_fail(s,RB_CORE_EXCEPTION,message);
    if (status==RB_EXCEPTION) {
        rb_header *h=rb_header_of(s->pending_error);
        rb_gc_link(s,h,&klass->h); h->klass=klass;
    }
    return status;
}
static rb_status api_value(rb_handle_scope *sc,rb_value v,rb_handle *out) {
    return v==RB_UNDEF ? RB_OOM : rb_handle_push(sc,v,out);
}
rb_status rb_make_integer(rb_handle_scope *sc,int64_t n,rb_handle *out) {
    TRY(api_scope(sc));
    return api_value(sc,rb_integer_literal(sc->state,n<0 ? 0-(uint64_t)n : (uint64_t)n,n<0),out);
}
rb_status rb_make_float(rb_handle_scope *sc,double n,rb_handle *out) {
    uint64_t bits; TRY(api_scope(sc)); memcpy(&bits,&n,sizeof(bits));
    return api_value(sc,rb_float_new(sc->state,bits),out);
}
rb_status rb_get_number(rb_handle_scope *sc,rb_handle h,double *out) {
    rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!out) return RB_BAD_HANDLE;
    return rb_number_double(v,out) ? RB_OK : rb_fail(sc->state,RB_CORE_TYPE_ERROR,"Integer or Float required");
}
rb_status rb_make_nil(rb_handle_scope *sc,rb_handle *out) {
    TRY(api_scope(sc)); return rb_handle_push(sc,RB_NIL,out);
}
rb_status rb_make_bool(rb_handle_scope *sc,int truth,rb_handle *out) {
    TRY(api_scope(sc)); return rb_handle_push(sc,truth ? RB_TRUE : RB_FALSE,out);
}
rb_status rb_make_string(rb_handle_scope *sc,const char *p,size_t n,rb_handle *out) {
    TRY(api_scope(sc));
    if (!p && n) return RB_BAD_HANDLE;
    if (n>UINT32_MAX) return RB_LIMIT;
    return api_value(sc,rb_string_new(sc->state,p,n),out);
}
rb_status rb_make_array(rb_handle_scope *sc,uint32_t count,const rb_handle *items,rb_handle *out) {
    rb_array *a; uint32_t i; rb_state *s;
    TRY(api_scope(sc)); s=sc->state;
    if (count && !items) return RB_BAD_HANDLE;
    a=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*a),RB_CORE_ARRAY);
    if (!a) return RB_OOM;
    TRY(rb_array_reserve(s,a,count));
    for (i=0;i<count;++i) {
        rb_value v; TRY(rb_handle_get(sc,items[i],&v));
        rb_gc_store(s,&a->h,a->items+a->length++,v);
    }
    return rb_handle_push(sc,rb_heap_value(a),out);
}
rb_status rb_make_hash(rb_handle_scope *sc,rb_handle *out) {
    TRY(api_scope(sc)); return api_value(sc,rb_hash_new(sc->state),out);
}
rb_status rb_wrap_data(rb_handle_scope *sc,rb_handle owner,const rb_data_type *type,void *payload,
                       const rb_handle *reference,rb_handle *out) {
    rb_data *data; rb_class *klass; rb_value v=RB_NIL;
    TRY(api_owner(sc,&owner,&klass));
    if (!type || !out) return RB_BAD_HANDLE;
    if (klass->h.type!=RB_T_CLASS || klass->attached!=RB_NIL ||
        klass->superclass!=(rb_class *)rb_header_of(sc->state->core[RB_CORE_OBJECT]))
        return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"ordinary Object subclass required");
    for (unsigned i=0;i<RB_CORE_TOP_SELF;++i)
        if (rb_heap_value(klass)==sc->state->core[i])
            return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"cannot wrap a built-in class");
    if (reference) { TRY(rb_handle_get(sc,*reference,&v)); }
    data=(rb_data *)rb_object_new(sc->state,RB_T_DATA,sizeof(*data),RB_CORE_COUNT);
    if (!data) return RB_OOM;
    rb_gc_link(sc->state,&data->h,&klass->h); data->h.klass=klass;
    rb_gc_store(sc->state,&data->h,&data->reference,v);
    TRY(rb_handle_push(sc,rb_heap_value(data),out));
    data->type=type; data->payload=payload;
    return RB_OK;
}
rb_status rb_get_data(rb_handle_scope *sc,rb_handle h,const rb_data_type *type,void **payload,rb_handle *reference) {
    rb_value v; rb_data *data;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!payload || !type) return RB_BAD_HANDLE;
    if (!rb_type(v,RB_T_DATA) || ((rb_data *)rb_header_of(v))->type!=type)
        return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"wrong native data type");
    data=(rb_data *)rb_header_of(v);
    if (reference) { TRY(rb_handle_push(sc,data->reference,reference)); }
    *payload=data->payload;
    return RB_OK;
}
