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
    if (s->flags & RB_IN_LEAF) return RB_BUSY;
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
    if (s->flags & RB_IN_LEAF) return RB_BUSY;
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
static rb_status add_native_ext(rb_state *s, rb_class *owner, const char *name, rb_native_function function,
                                void *context, int private_method, uint8_t min_argc, uint8_t max_argc,
                                uint8_t leaf_flags, uint8_t leaf_ret, uint8_t native_flags) {
    rb_value symbol;
    uint32_t index;
    rb_status status;
    if (!s || !name || !function) return RB_BAD_HANDLE;
    if (s->flags & (RB_IN_ALLOCATOR | RB_IN_LEAF)) return RB_BUSY;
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
    s->natives[index]=(rb_native_entry){function,context,min_argc,max_argc,leaf_flags,leaf_ret,native_flags};
    ++s->native_count; return RB_OK;
}
static rb_status add_native(rb_state *s, rb_class *owner, const char *name, rb_native_function function,
                            void *context, int private_method) {
    return add_native_ext(s,owner,name,function,context,private_method,0,0,0,0,0);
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
rb_status rb_define_private_method(rb_handle_scope *sc,rb_handle owner,const char *name,rb_native_function fn,void *ctx) {
    rb_class *klass;
    TRY(api_owner(sc,&owner,&klass));
    if (klass->h.flags&RB_OBJ_FROZEN) return rb_fail(sc->state,RB_CORE_FROZEN_ERROR,"frozen namespace");
    return add_native(sc->state,klass,name,fn,ctx,1);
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
rb_status rb_define_kw_method(rb_handle_scope *sc,rb_handle owner,const char *name,rb_native_function fn,void *ctx) {
    rb_class *klass;
    TRY(api_owner(sc,&owner,&klass));
    if (klass->h.flags&RB_OBJ_FROZEN) return rb_fail(sc->state,RB_CORE_FROZEN_ERROR,"frozen namespace");
    return add_native_ext(sc->state,klass,name,fn,ctx,0,0,0,0,0,RB_NATIVE_KW);
}
rb_status rb_define_singleton_kw_method(rb_handle_scope *sc,rb_handle recv,const char *name,rb_native_function fn,void *ctx) {
    rb_class *klass; rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,recv,&v));
    if (rb_is_heap(v) && (rb_header_of(v)->flags&RB_OBJ_FROZEN))
        return rb_fail(sc->state,RB_CORE_FROZEN_ERROR,"frozen receiver");
    TRY(rb_singleton_class(sc->state,v,&klass));
    return add_native_ext(sc->state,klass,name,fn,ctx,0,0,0,0,0,RB_NATIVE_KW);
}
static uint8_t normalize_leaf_flags(uint32_t leaf_flags) {
    uint8_t f = (uint8_t)(leaf_flags & (RB_LEAF_READ_ONLY|RB_LEAF_MAY_ALLOC|RB_LEAF_MUTATES_SELF|RB_LEAF_INVALIDATES));
    return f ? f : (uint8_t)RB_LEAF_READ_ONLY;
}
rb_status rb_define_leaf_method(rb_handle_scope *sc,rb_handle owner,const char *name,rb_native_function fn,void *ctx,
                                uint8_t min_argc,uint8_t max_argc,uint32_t leaf_flags,uint8_t ret_hint) {
    rb_class *klass;
    TRY(api_owner(sc,&owner,&klass));
    if (min_argc>max_argc || max_argc>3) return RB_BAD_HANDLE;
    if (klass->h.flags&RB_OBJ_FROZEN) return rb_fail(sc->state,RB_CORE_FROZEN_ERROR,"frozen namespace");
    return add_native_ext(sc->state,klass,name,fn,ctx,0,min_argc,max_argc,normalize_leaf_flags(leaf_flags),ret_hint,0);
}
rb_status rb_define_primitive(rb_handle_scope *sc, rb_handle owner, const char *name,
                              rb_native_function fallback, rb_leaf_primitive *primitive,
                              uint8_t min_argc, uint8_t max_argc, uint8_t ret_hint) {
    rb_class *klass;
    TRY(api_owner(sc,&owner,&klass));
    if (!primitive || !primitive->apply || min_argc>max_argc || max_argc>3) return RB_BAD_HANDLE;
    if (klass->h.flags&RB_OBJ_FROZEN) return rb_fail(sc->state,RB_CORE_FROZEN_ERROR,"frozen namespace");
    return add_native_ext(sc->state,klass,name,fallback,primitive,0,min_argc,max_argc,
                          RB_LEAF_READ_ONLY,ret_hint,RB_NATIVE_PRIMITIVE);
}
rb_status rb_define_leaf_singleton_method(rb_handle_scope *sc,rb_handle recv,const char *name,rb_native_function fn,void *ctx,
                                          uint8_t min_argc,uint8_t max_argc,uint32_t leaf_flags,uint8_t ret_hint) {
    rb_class *klass; rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,recv,&v));
    if (min_argc>max_argc || max_argc>3) return RB_BAD_HANDLE;
    if (rb_is_heap(v) && (rb_header_of(v)->flags&RB_OBJ_FROZEN))
        return rb_fail(sc->state,RB_CORE_FROZEN_ERROR,"frozen receiver");
    TRY(rb_singleton_class(sc->state,v,&klass));
    return add_native_ext(sc->state,klass,name,fn,ctx,0,min_argc,max_argc,normalize_leaf_flags(leaf_flags),ret_hint,0);
}
rb_status rb_define_leaf_module_function(rb_handle_scope *sc,rb_handle owner,const char *name,rb_native_function fn,void *ctx,
                                         uint8_t min_argc,uint8_t max_argc,uint32_t leaf_flags,uint8_t ret_hint) {
    rb_class *klass;
    TRY(api_owner(sc,&owner,&klass));
    if (klass->h.type!=RB_T_MODULE) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"Module required");
    if (min_argc>max_argc || max_argc>3) return RB_BAD_HANDLE;
    TRY(rb_define_leaf_singleton_method(sc,owner,name,fn,ctx,min_argc,max_argc,leaf_flags,ret_hint));
    return add_native_ext(sc->state,klass,name,fn,ctx,1,min_argc,max_argc,normalize_leaf_flags(leaf_flags),ret_hint,0);
}
rb_status rb_define_alias(rb_handle_scope *sc,rb_handle owner,const char *new_name,const char *old_name) {
    rb_handle args[2], out;
    if (!new_name || !old_name) return RB_BAD_HANDLE;
    TRY(api_scope(sc));
    if (sc->state->flags & RB_IN_LEAF) return RB_BUSY;
    TRY(rb_make_symbol(sc,new_name,strlen(new_name),&args[0]));
    TRY(rb_make_symbol(sc,old_name,strlen(old_name),&args[1]));
    return rb_call(sc,owner,"alias_method",2,args,&out);
}
rb_status rb_include_module(rb_handle_scope *sc,rb_handle owner,rb_handle module) {
    rb_handle out;
    TRY(api_scope(sc));
    if (sc->state->flags & RB_IN_LEAF) return RB_BUSY;
    return rb_call(sc,owner,"include",1,&module,&out);
}
rb_status rb_define_global(rb_handle_scope *sc,const char *name,rb_handle value) {
    rb_state *s; rb_value sym, v;
    rb_table *globals;
    TRY(api_scope(sc));
    if (!name || name[0]!='$' || !name[1]) return RB_BAD_HANDLE;
    TRY(rb_handle_get(sc,value,&v));
    s=sc->state;
    if (s->flags & RB_IN_LEAF) return RB_BUSY;
    sym=rb_intern(s,name,strlen(name));
    if (sym==RB_UNDEF) return RB_OOM;
    globals=(rb_table *)rb_header_of(s->core[RB_CORE_GLOBALS]);
    return rb_table_set(s,globals,sym,v);
}
rb_status rb_get_global(rb_handle_scope *sc,const char *name,rb_handle *out) {
    rb_state *s; rb_value sym, v;
    rb_table *globals;
    TRY(api_scope(sc));
    if (!name || name[0]!='$' || !name[1] || !out) return RB_BAD_HANDLE;
    s=sc->state;
    sym=rb_intern(s,name,strlen(name));
    if (sym==RB_UNDEF) return RB_OOM;
    globals=(rb_table *)rb_header_of(s->core[RB_CORE_GLOBALS]);
    v=rb_table_get(globals,sym);
    return rb_handle_push(sc,v==RB_UNDEF ? RB_NIL : v,out);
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
rb_status rb_value_type(rb_handle_scope *sc,rb_handle h,rb_type_tag *out) {
    rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!out) return RB_BAD_HANDLE;
    if (v==RB_NIL) { *out=RB_TYPE_NIL; return RB_OK; }
    if (v==RB_FALSE) { *out=RB_TYPE_FALSE; return RB_OK; }
    if (v==RB_TRUE) { *out=RB_TYPE_TRUE; return RB_OK; }
    if (rb_is_fixnum(v)) { *out=RB_TYPE_INTEGER; return RB_OK; }
    if (rb_is_flonum(v)) { *out=RB_TYPE_FLOAT; return RB_OK; }
    if (rb_is_symbol(v)) { *out=RB_TYPE_SYMBOL; return RB_OK; }
    switch (rb_header_of(v)->type) {
    case RB_T_BIGINT: *out=RB_TYPE_INTEGER; break;
    case RB_T_FLOAT: *out=RB_TYPE_FLOAT; break;
    case RB_T_STRING: *out=RB_TYPE_STRING; break;
    case RB_T_ARRAY: *out=RB_TYPE_ARRAY; break;
    case RB_T_HASH: *out=RB_TYPE_HASH; break;
    case RB_T_RANGE: *out=RB_TYPE_RANGE; break;
    case RB_T_PROC: *out=RB_TYPE_PROC; break;
    case RB_T_CLASS: *out=RB_TYPE_CLASS; break;
    case RB_T_MODULE: *out=RB_TYPE_MODULE; break;
    case RB_T_EXCEPTION: *out=RB_TYPE_EXCEPTION; break;
    case RB_T_DATA: *out=RB_TYPE_DATA; break;
    default: *out=RB_TYPE_OBJECT; break;
    }
    return RB_OK;
}
rb_status rb_is_truthy(rb_handle_scope *sc,rb_handle h,int *out) {
    rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!out) return RB_BAD_HANDLE;
    *out=rb_truthy(v) ? 1 : 0;
    return RB_OK;
}
rb_status rb_is_frozen(rb_handle_scope *sc,rb_handle h,int *out) {
    rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!out) return RB_BAD_HANDLE;
    *out=(!rb_is_heap(v) || (rb_header_of(v)->flags & RB_OBJ_FROZEN)) ? 1 : 0;
    return RB_OK;
}
rb_status rb_freeze(rb_handle_scope *sc,rb_handle h) {
    rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (rb_is_heap(v)) rb_header_of(v)->flags|=RB_OBJ_FROZEN;
    return RB_OK;
}
rb_status rb_equal_identity(rb_handle_scope *sc,rb_handle a,rb_handle b,int *out) {
    rb_value va,vb;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,a,&va)); TRY(rb_handle_get(sc,b,&vb));
    if (!out) return RB_BAD_HANDLE;
    *out=(va==vb) ? 1 : 0;
    return RB_OK;
}
rb_status rb_make_string_uninit(rb_handle_scope *sc,size_t length,char **bytes_out,rb_handle *out) {
    rb_string *str;
    TRY(api_scope(sc));
    if (!out || (!bytes_out && length)) return RB_BAD_HANDLE;
    if (length>UINT32_MAX) return RB_LIMIT;
    str=rb_string_alloc(sc->state,(uint32_t)length);
    if (!str) return RB_OOM;
    str->length=(uint32_t)length;
    if (bytes_out) *bytes_out=(char *)str->bytes;
    return rb_handle_push(sc,rb_heap_value(str),out);
}
rb_status rb_string_view(rb_handle_scope *sc,rb_handle h,const char **bytes,size_t *length) {
    rb_value v; rb_string *str;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!bytes && !length) return RB_BAD_HANDLE;
    if (rb_type(v,RB_T_EXCEPTION)) v=((rb_exception *)rb_header_of(v))->message;
    if (!rb_type(v,RB_T_STRING)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"String required");
    str=(rb_string *)rb_header_of(v);
    if (bytes) *bytes=(const char *)(str->bytes ? str->bytes : (const unsigned char *)"");
    if (length) *length=str->length;
    return RB_OK;
}
static rb_status string_ensure_mut(rb_state *s,rb_string *str,size_t need) {
    if (str->h.flags & RB_OBJ_FROZEN) return rb_fail(s,RB_CORE_FROZEN_ERROR,"can't modify frozen String");
    if (need>UINT32_MAX) return RB_LIMIT;
    if (need>str->capacity || (str->flags & RB_STR_STATIC_BYTES)) {
        uint32_t cap=str->capacity ? str->capacity : 16u;
        unsigned char *buf;
        while (cap<need) {
            if (cap>UINT32_MAX/2u) { cap=(uint32_t)need; break; }
            cap*=2u;
        }
        if (str->flags & (RB_STR_EMBEDDED|RB_STR_STATIC_BYTES)) {
            buf=rb_mem(s,NULL,0,cap);
            if (!buf) return RB_OOM;
            if (str->length) memcpy(buf,str->bytes,str->length);
            str->flags&=(uint16_t)~(RB_STR_EMBEDDED|RB_STR_STATIC_BYTES);
            str->h.flags&=(uint8_t)~RB_GC_FAST_FREE;
        } else {
            buf=rb_mem(s,str->bytes,str->capacity,cap);
            if (!buf) return RB_OOM;
            str->h.flags&=(uint8_t)~RB_GC_FAST_FREE;
        }
        str->bytes=buf;
        str->capacity=cap;
    }
    str->flags&=(uint16_t)~(RB_STR_HASHED|RB_STR_VALID|RB_STR_INVALID|RB_STR_TEMPORARY);
    return RB_OK;
}
rb_status rb_string_append(rb_handle_scope *sc,rb_handle target,const char *bytes,size_t length) {
    rb_value v; rb_string *str;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,target,&v));
    if (!bytes && length) return RB_BAD_HANDLE;
    if (!rb_type(v,RB_T_STRING)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"String required");
    str=(rb_string *)rb_header_of(v);
    if (length>UINT32_MAX-str->length) return RB_LIMIT;
    TRY(string_ensure_mut(sc->state,str,(size_t)str->length+length));
    if (length) {
        memcpy(str->bytes+str->length,bytes,length);
        str->length+=(uint32_t)length;
    }
    return RB_OK;
}
rb_status rb_string_set_byte(rb_handle_scope *sc,rb_handle target,size_t index,unsigned char byte) {
    rb_value v; rb_string *str;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,target,&v));
    if (!rb_type(v,RB_T_STRING)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"String required");
    str=(rb_string *)rb_header_of(v);
    if (index>=str->length) return rb_fail(sc->state,RB_CORE_INDEX_ERROR,"index out of string");
    TRY(string_ensure_mut(sc->state,str,str->length));
    str->bytes[index]=byte;
    return RB_OK;
}
rb_status rb_string_resize(rb_handle_scope *sc,rb_handle target,size_t length,char **bytes_out) {
    rb_value v; rb_string *str;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,target,&v));
    if (!rb_type(v,RB_T_STRING)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"String required");
    str=(rb_string *)rb_header_of(v);
    TRY(string_ensure_mut(sc->state,str,length));
    str->length=(uint32_t)length;
    if (bytes_out) *bytes_out=(char *)(str->bytes ? str->bytes : (unsigned char *)"");
    return RB_OK;
}
rb_status rb_make_array_cap(rb_handle_scope *sc,size_t capacity,rb_handle *out) {
    rb_array *a; rb_state *s;
    TRY(api_scope(sc));
    if (!out) return RB_BAD_HANDLE;
    if (capacity>UINT32_MAX) return RB_LIMIT;
    s=sc->state;
    a=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*a),RB_CORE_ARRAY);
    if (!a) return RB_OOM;
    if (capacity) { TRY(rb_array_reserve(s,a,(uint32_t)capacity)); }
    return rb_handle_push(sc,rb_heap_value(a),out);
}
rb_status rb_array_length(rb_handle_scope *sc,rb_handle h,size_t *out) {
    rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!out) return RB_BAD_HANDLE;
    if (!rb_type(v,RB_T_ARRAY)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"Array required");
    *out=((rb_array *)rb_header_of(v))->length;
    return RB_OK;
}
rb_status rb_array_get(rb_handle_scope *sc,rb_handle h,size_t index,rb_handle *out) {
    rb_value v; rb_array *a;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!out) return RB_BAD_HANDLE;
    if (!rb_type(v,RB_T_ARRAY)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"Array required");
    a=(rb_array *)rb_header_of(v);
    return rb_handle_push(sc,index<a->length ? a->items[index] : RB_NIL,out);
}
rb_status rb_array_set(rb_handle_scope *sc,rb_handle h,size_t index,rb_handle val) {
    rb_value av, vv; rb_array *a; rb_state *s;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&av)); TRY(rb_handle_get(sc,val,&vv));
    s=sc->state;
    if (!rb_type(av,RB_T_ARRAY)) return rb_fail(s,RB_CORE_TYPE_ERROR,"Array required");
    a=(rb_array *)rb_header_of(av);
    if (a->h.flags & RB_OBJ_FROZEN) return rb_fail(s,RB_CORE_FROZEN_ERROR,"can't modify frozen Array");
    if (index>=UINT32_MAX) return RB_LIMIT;
    if (index>=a->length) {
        uint32_t need=(uint32_t)(index+1);
        TRY(rb_array_reserve(s,a,need));
        while (a->length<need) a->items[a->length++]=RB_NIL;
    }
    rb_gc_store(s,&a->h,&a->items[index],vv);
    ++a->mutation;
    return RB_OK;
}
rb_status rb_array_push(rb_handle_scope *sc,rb_handle h,rb_handle val) {
    rb_value av, vv; rb_array *a; rb_state *s;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&av)); TRY(rb_handle_get(sc,val,&vv));
    s=sc->state;
    if (!rb_type(av,RB_T_ARRAY)) return rb_fail(s,RB_CORE_TYPE_ERROR,"Array required");
    a=(rb_array *)rb_header_of(av);
    if (a->h.flags & RB_OBJ_FROZEN) return rb_fail(s,RB_CORE_FROZEN_ERROR,"can't modify frozen Array");
    return rb_array_append(s,a,vv);
}
static rb_status writable_array(rb_handle_scope *sc,rb_handle dest,rb_array **out) {
    rb_value v;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,dest,&v));
    if (!rb_type(v,RB_T_ARRAY)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"Array required");
    if (rb_header_of(v)->flags & RB_OBJ_FROZEN)
        return rb_fail(sc->state,RB_CORE_FROZEN_ERROR,"can't modify frozen Array");
    *out=(rb_array *)rb_header_of(v);
    return RB_OK;
}

rb_status rb_array_append_span(rb_handle_scope *sc,rb_handle dest,rb_handle source,
                               size_t start,size_t count,size_t repetitions) {
    rb_array *a=NULL,*src; rb_value v;
    TRY(writable_array(sc,dest,&a)); TRY(rb_handle_get(sc,source,&v));
    if (!rb_type(v,RB_T_ARRAY)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"Array required");
    src=(rb_array *)rb_header_of(v);
    if (start>src->length || count>src->length-start) return RB_LIMIT;
    if (!count || !repetitions) return RB_OK;
    if (repetitions>(UINT32_MAX-a->length)/count) return RB_LIMIT;
    uint32_t total=(uint32_t)(count*repetitions),base=a->length;
    TRY(rb_array_reserve(sc->state,a,base+total));
    /* Resolve items after reserve for self-concat. Only the first copy
     * introduces new edges. Further copies repeat those same references. */
    rb_value *dst=a->items+base;
    memcpy(dst,src->items+start,count*sizeof(*dst));
    for (size_t i=0;i<count;++i) rb_gc_barrier_value_fast(sc->state,&a->h,dst[i]);
    for (size_t filled=count;filled<total;) {
        size_t n=total-filled<filled ? total-filled : filled;
        memcpy(dst+filled,dst,n*sizeof(*dst));
        filled+=n;
    }
    a->length+=total; ++a->mutation;
    return RB_OK;
}

rb_status rb_array_fill_span(rb_handle_scope *sc,rb_handle dest,size_t start,
                             size_t count,rb_handle value) {
    rb_array *a=NULL; rb_value v;
    TRY(writable_array(sc,dest,&a)); TRY(rb_handle_get(sc,value,&v));
    if (start>UINT32_MAX || count>UINT32_MAX-start) return RB_LIMIT;
    if (!count) return RB_OK;
    uint32_t end=(uint32_t)(start+count);
    TRY(rb_array_reserve(sc->state,a,end));
    while (a->length<start) a->items[a->length++]=RB_NIL;
    rb_gc_barrier_value_fast(sc->state,&a->h,v);
    for (uint32_t i=(uint32_t)start;i<end;++i) a->items[i]=v;
    if (a->length<end) a->length=end;
    ++a->mutation;
    return RB_OK;
}

rb_status rb_string_bytes_array(rb_handle_scope *sc,rb_handle string,rb_handle *out) {
    rb_value v,av; rb_string *str; rb_array *a; rb_handle result;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,string,&v));
    if (!out) return RB_BAD_HANDLE;
    if (!rb_type(v,RB_T_STRING)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"String required");
    str=(rb_string *)rb_header_of(v);
    TRY(rb_make_array_cap(sc,str->length,&result));
    TRY(rb_handle_get(sc,result,&av));
    a=(rb_array *)rb_header_of(av);
    for (uint32_t i=0;i<str->length;++i) a->items[i]=rb_fixnum((unsigned char)str->bytes[i]);
    a->length=str->length;
    *out=result;
    return RB_OK;
}

rb_status rb_array_ensure(rb_handle_scope *sc,rb_handle h,size_t capacity) {
    rb_value av; rb_array *a; rb_state *s;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&av));
    s=sc->state;
    if (!rb_type(av,RB_T_ARRAY)) return rb_fail(s,RB_CORE_TYPE_ERROR,"Array required");
    a=(rb_array *)rb_header_of(av);
    if (capacity>UINT32_MAX) return RB_LIMIT;
    return rb_array_reserve(s,a,(uint32_t)capacity);
}
static void reverse_values(rb_value *items,uint32_t begin,uint32_t end) {
    while (begin<end && begin<--end) {
        rb_value tmp=items[begin];
        items[begin++]=items[end];
        items[end]=tmp;
    }
}

rb_status rb_array_rotate(rb_handle_scope *sc,rb_handle h,int64_t offset) {
    rb_array *a=NULL;
    TRY(writable_array(sc,h,&a));
    if (!a->length) return RB_OK;
    offset%=a->length;
    if (offset<0) offset+=a->length;
    uint32_t shift=(uint32_t)offset;
    if (!shift) return RB_OK;
    /* During incremental marking a moved edge may cross the scan cursor. */
    if (rb_gc_marking(sc->state)) for (uint32_t i=0;i<a->length;++i)
        rb_gc_barrier_value_fast(sc->state,&a->h,a->items[i]);
    reverse_values(a->items,0,shift);
    reverse_values(a->items,shift,a->length);
    reverse_values(a->items,0,a->length);
    ++a->mutation;
    return RB_OK;
}

rb_status rb_array_resize(rb_handle_scope *sc,rb_handle h,size_t new_length) {
    rb_value av; rb_array *a; rb_state *s;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&av));
    s=sc->state;
    if (!rb_type(av,RB_T_ARRAY)) return rb_fail(s,RB_CORE_TYPE_ERROR,"Array required");
    a=(rb_array *)rb_header_of(av);
    if (a->h.flags & RB_OBJ_FROZEN) return rb_fail(s,RB_CORE_FROZEN_ERROR,"can't modify frozen Array");
    if (new_length>UINT32_MAX) return RB_LIMIT;
    if (new_length>a->length) {
        TRY(rb_array_reserve(s,a,(uint32_t)new_length));
        while (a->length<(uint32_t)new_length) a->items[a->length++]=RB_NIL;
    } else {
        a->length=(uint32_t)new_length;
    }
    ++a->mutation;
    return RB_OK;
}
rb_status rb_make_symbol(rb_handle_scope *sc,const char *name,size_t length,rb_handle *out) {
    rb_value sym;
    TRY(api_scope(sc));
    if (!out || (!name && length)) return RB_BAD_HANDLE;
    sym=rb_intern(sc->state,name,length);
    return api_value(sc,sym,out);
}
rb_status rb_symbol_view(rb_handle_scope *sc,rb_handle h,const char **name,size_t *length) {
    rb_value v; rb_name *nm;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!rb_is_symbol(v)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"Symbol required");
    nm=(rb_name *)sc->state->symbols[rb_symbol_index(v)].name;
    if (name) *name=(const char *)nm->bytes;
    if (length) *length=nm->length;
    return RB_OK;
}
rb_status rb_hash_get(rb_handle_scope *sc,rb_handle hash,rb_handle key,rb_handle *out,int *found) {
    rb_value hv,kv; rb_state *s;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,hash,&hv)); TRY(rb_handle_get(sc,key,&kv));
    if (!out) return RB_BAD_HANDLE;
    s=sc->state;
    if (!rb_type(hv,RB_T_HASH)) return rb_fail(s,RB_CORE_TYPE_ERROR,"Hash required");
#if RB_FAST_FIXNUM
    {
        rb_value val=RB_NIL;
        int hit=rb_hash_probe_quick(s,(rb_hash *)rb_header_of(hv),kv,&val);
        if (hit>=0) {
            if (found) *found=hit;
            return rb_handle_push(sc,hit ? val : RB_NIL,out);
        }
    }
#endif
    if (s->flags & RB_IN_LEAF) return RB_BUSY;
    {
        rb_handle has_h; int has=0;
        TRY(rb_call(sc,hash,"key?",1,&key,&has_h));
        TRY(rb_is_truthy(sc,has_h,&has));
        if (found) *found=has;
        if (!has) return rb_make_nil(sc,out);
        return rb_call(sc,hash,"[]",1,&key,out);
    }
}
rb_status rb_hash_set(rb_handle_scope *sc,rb_handle hash,rb_handle key,rb_handle val) {
    rb_value hv,kv,vv; rb_state *s;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,hash,&hv));
    TRY(rb_handle_get(sc,key,&kv)); TRY(rb_handle_get(sc,val,&vv));
    s=sc->state;
    if (!rb_type(hv,RB_T_HASH)) return rb_fail(s,RB_CORE_TYPE_ERROR,"Hash required");
    if (rb_header_of(hv)->flags & RB_OBJ_FROZEN) return rb_fail(s,RB_CORE_FROZEN_ERROR,"can't modify frozen Hash");
#if RB_FAST_FIXNUM
    {
        int r=rb_hash_set_quick(s,(rb_hash *)rb_header_of(hv),kv,vv);
        if (r>0) return RB_OK;
        if (r<0) return RB_OOM;
    }
#endif
    if (s->flags & RB_IN_LEAF) return RB_BUSY;
    {
        rb_handle args[2]={key,val}, out;
        return rb_call(sc,hash,"[]=",2,args,&out);
    }
}
rb_status rb_make_range(rb_handle_scope *sc,rb_handle begin,rb_handle end,int exclusive,rb_handle *out) {
    rb_value bv,ev; rb_range *rg; rb_state *s;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,begin,&bv)); TRY(rb_handle_get(sc,end,&ev));
    if (!out) return RB_BAD_HANDLE;
    s=sc->state;
    rg=(rb_range *)rb_object_new(s,RB_T_RANGE,sizeof(*rg),RB_CORE_RANGE);
    if (!rg) return RB_OOM;
    rb_gc_store(s,&rg->h,&rg->first,bv);
    rb_gc_store(s,&rg->h,&rg->last,ev);
    rg->exclusive=exclusive ? 1u : 0u;
    rg->initialized=1u;
    return rb_handle_push(sc,rb_heap_value(rg),out);
}
rb_status rb_range_parts(rb_handle_scope *sc,rb_handle h,rb_handle *begin_out,rb_handle *end_out,int *exclusive_out) {
    rb_value v; rb_range *rg;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!rb_type(v,RB_T_RANGE)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"Range required");
    rg=(rb_range *)rb_header_of(v);
    if (begin_out) { TRY(rb_handle_push(sc,rg->first,begin_out)); }
    if (end_out) { TRY(rb_handle_push(sc,rg->last,end_out)); }
    if (exclusive_out) *exclusive_out=rg->exclusive ? 1 : 0;
    return RB_OK;
}
rb_status rb_to_integer(rb_handle_scope *sc,rb_handle value,int64_t *out) {
    rb_value v; rb_state *s;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,value,&v));
    if (!out) return RB_BAD_HANDLE;
    if (rb_is_fixnum(v) || rb_type(v,RB_T_BIGINT)) return rb_get_integer(sc,value,out);
    s=sc->state;
    if (s->flags & RB_IN_LEAF) return rb_fail(s,RB_CORE_TYPE_ERROR,"no implicit conversion into Integer");
    {
        rb_handle conv, has_h, sym; int has=0;
        TRY(rb_make_symbol(sc,"to_int",6,&sym));
        TRY(rb_call(sc,value,"respond_to?",1,&sym,&has_h));
        TRY(rb_is_truthy(sc,has_h,&has));
        if (!has) return rb_fail(s,RB_CORE_TYPE_ERROR,"no implicit conversion into Integer");
        TRY(rb_call(sc,value,"to_int",0,NULL,&conv));
        return rb_get_integer(sc,conv,out);
    }
}
rb_status rb_to_string(rb_handle_scope *sc,rb_handle value,rb_handle *out) {
    rb_value v; rb_state *s;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,value,&v));
    if (!out) return RB_BAD_HANDLE;
    if (rb_type(v,RB_T_STRING)) return rb_handle_push(sc,v,out);
    s=sc->state;
    if (s->flags & RB_IN_LEAF) return rb_fail(s,RB_CORE_TYPE_ERROR,"no implicit conversion into String");
    {
        rb_handle conv, has_h, sym; int has=0;
        TRY(rb_make_symbol(sc,"to_str",6,&sym));
        TRY(rb_call(sc,value,"respond_to?",1,&sym,&has_h));
        TRY(rb_is_truthy(sc,has_h,&has));
        if (!has) return rb_fail(s,RB_CORE_TYPE_ERROR,"no implicit conversion into String");
        TRY(rb_call(sc,value,"to_str",0,NULL,&conv));
        TRY(rb_handle_get(sc,conv,&v));
        if (!rb_type(v,RB_T_STRING)) return rb_fail(s,RB_CORE_TYPE_ERROR,"to_str did not return String");
        *out=conv;
        return RB_OK;
    }
}
static rb_frame *active_native_frame(rb_state *s) {
    rb_fiber *f=s->current;
    if (!f || !f->frame_count || (s->flags & RB_IN_LEAF)) return NULL;
    rb_frame *r=&f->frames[f->frame_count-1];
    if (!(r->flags & RB_F_BUILTIN) || !r->method || r->method->builtin_id<B_NATIVE) return NULL;
    return r;
}
rb_status rb_block_given(rb_handle_scope *sc,int *out) {
    rb_frame *r;
    TRY(api_scope(sc));
    if (!out) return RB_BAD_HANDLE;
    r=active_native_frame(sc->state);
    *out=(r && rb_type(r->block,RB_T_PROC)) ? 1 : 0;
    return RB_OK;
}
rb_status rb_get_block(rb_handle_scope *sc,rb_handle *out) {
    rb_frame *r;
    TRY(api_scope(sc));
    if (!out) return RB_BAD_HANDLE;
    r=active_native_frame(sc->state);
    return rb_handle_push(sc,(r && rb_type(r->block,RB_T_PROC)) ? r->block : RB_NIL,out);
}
rb_status rb_yield(rb_handle_scope *sc,uint32_t argc,const rb_handle *arguments,rb_handle *result) {
    rb_state *s; rb_fiber *f; rb_frame *nf;
    rb_handle_scope roots, saved;
    rb_handle slot;
    rb_value blk, out=RB_NIL;
    rb_status status=api_scope(sc);
    uint32_t i, base, boundary;
    if (status!=RB_OK) return status;
    s=sc->state;
    if (s->flags & RB_IN_LEAF) return RB_BUSY;
    if (!result || (argc && !arguments)) return RB_BAD_HANDLE;
    if (s->current->transfer.kind!=RB_X_NONE) return RB_TRANSFER;
    nf=active_native_frame(s);
    blk=(nf && rb_type(nf->block,RB_T_PROC)) ? nf->block : RB_NIL;
    if (blk==RB_NIL) return rb_fail(s,RB_CORE_LOCAL_JUMP_ERROR,"no block given (yield)");
    f=s->current;
    base=f->value_count; boundary=f->frame_count;
    if (argc>UINT32_MAX-base) return RB_LIMIT;
    for (i=0;i<argc;++i) {
        rb_value v;
        status=rb_handle_get(sc,arguments[i],&v);
        if (status!=RB_OK) return status;
    }
    status=rb_handle_push(sc,RB_NIL,&slot);
    if (status!=RB_OK) return status;
    saved=*sc; saved.base=s->root_count;
    s->pending_error=RB_NIL;
    status=rb_scope_open(s,&roots);
    if (status==RB_OK) status=rb_stack_reserve(s,base+argc,boundary,f->cont_count);
    for (i=0; status==RB_OK && i<argc; ++i) {
        rb_value v=s->roots[arguments[i].index].value;
        rb_root_store(s,&f->values[base+i],v);
        ++f->value_count;
    }
    if (status==RB_OK)
        status=rb_push_proc(s,(rb_proc *)rb_header_of(blk),argc,base,RB_NO_INDEX);
    if (status==RB_OK) {
        f->frames[boundary].flags|=RB_F_API_BOUNDARY;
        status=rb_run(s,boundary,&out);
    }
    s->current->value_count=base;
    rb_request_clear(s);
    return api_result(&saved,slot,status,out,result);
}
rb_status rb_has_keywords(rb_handle_scope *sc,int *out) {
    rb_frame *r;
    TRY(api_scope(sc));
    if (!out) return RB_BAD_HANDLE;
    r=active_native_frame(sc->state);
    *out=(r && rb_keyword_count(r->keywords)>0) ? 1 : 0;
    return RB_OK;
}
rb_status rb_keyword_get(rb_handle_scope *sc,const char *name,rb_handle *out,int *found) {
    rb_frame *r; rb_value sym, val;
    TRY(api_scope(sc));
    if (!name || !out) return RB_BAD_HANDLE;
    r=active_native_frame(sc->state);
    if (!r || !rb_type(r->keywords,RB_T_HASH)) {
        if (found) *found=0;
        return rb_handle_push(sc,RB_NIL,out);
    }
    sym=rb_intern(sc->state,name,strlen(name));
    if (sym==RB_UNDEF) return RB_OOM;
    val=rb_hash_symbol_get((const rb_hash *)rb_header_of(r->keywords),sym);
    if (val==RB_UNDEF) {
        if (found) *found=0;
        return rb_handle_push(sc,RB_NIL,out);
    }
    if (found) *found=1;
    return rb_handle_push(sc,val,out);
}
rb_status rb_wrap_data(rb_handle_scope *sc,rb_handle owner,const rb_data_type *type,void *payload,
                       const rb_handle *reference,rb_handle *out) {
    rb_data *data; rb_class *klass, *obj_class, *walk; rb_value v=RB_NIL;
    TRY(api_owner(sc,&owner,&klass));
    if (!type || !out) return RB_BAD_HANDLE;
    obj_class=(rb_class *)rb_header_of(sc->state->core[RB_CORE_OBJECT]);
    if (klass->h.type!=RB_T_CLASS || klass->attached!=RB_NIL || klass==obj_class)
        return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"ordinary Object subclass required");
    /* Allow subclasses of Object or user/data classes (e.g., File < IO),
     * while rejecting built-in non-Object core classes and their subclasses. */
    for (walk=klass; walk && walk!=obj_class; walk=walk->superclass) {
        for (unsigned i=0;i<RB_CORE_TOP_SELF;++i)
            if (rb_heap_value(walk)==sc->state->core[i])
                return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"cannot wrap a built-in class");
    }
    if (walk!=obj_class)
        return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"ordinary Object subclass required");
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
    rb_value v; rb_data *data; const rb_data_type *dt;
    TRY(api_scope(sc)); TRY(rb_handle_get(sc,h,&v));
    if (!payload || !type) return RB_BAD_HANDLE;
    if (!rb_type(v,RB_T_DATA)) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"wrong native data type");
    data=(rb_data *)rb_header_of(v);
    for (dt=data->type; dt && dt!=type; dt=dt->parent) {}
    if (!dt) return rb_fail(sc->state,RB_CORE_TYPE_ERROR,"wrong native data type");
    if (reference) { TRY(rb_handle_push(sc,data->reference,reference)); }
    *payload=data->payload;
    return RB_OK;
}
