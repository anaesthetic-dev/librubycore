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

rb_status rb_eval(rb_handle_scope *scope, const char *source, size_t length,
                  const rb_handle *binding, rb_handle *result) {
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
    if (status == RB_OK) {
        text = rb_string_new(s, source, length);
        if (text == RB_UNDEF) status = RB_OOM;
        else rb_root_store(s, &s->roots[slot.index].value, text);
    } else text = RB_NIL;
    if (status == RB_OK) status = rb_compile_text(s, text, b, &code);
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
rb_status rb_define_native(rb_state *s, const char *name, rb_native_function function, void *context) {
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
    status=rb_define(s,(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]),symbol,NULL,B_NATIVE+index);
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
    if (status == RB_OK) status = rb_compile_text(s, v, (rb_binding *)rb_header_of(b), &compiled);
    if (status==RB_OK) {
        struct source_map { uint32_t filename, reserved; int64_t first_line; } map;
        rb_value *constants;
        unsigned char *metadata;
        rb_root_store(s, &s->roots[slot.index].value, rb_heap_value(compiled));
        if (compiled->constant_count == UINT32_MAX ||
            (uint64_t)compiled->constant_count+1 > SIZE_MAX/sizeof(*constants) ||
            compiled->metadata_bytes > UINT32_MAX-sizeof(map)) {
            status = RB_LIMIT;
            goto done;
        }
        map.filename=compiled->constant_count; map.reserved=0; map.first_line=first_line;
        constants=rb_mem(s,compiled->constants,(size_t)compiled->constant_count*sizeof(*constants),
                          ((size_t)compiled->constant_count+1)*sizeof(*constants));
        if (!constants) { status = RB_OOM; goto done; }
        compiled->constants=constants;
        rb_gc_store(s,&compiled->h,&constants[compiled->constant_count++],file);
        metadata=rb_mem(s,compiled->metadata,compiled->metadata_bytes,
                        compiled->metadata_bytes+sizeof(map));
        if (!metadata) { status = RB_OOM; goto done; }
        compiled->metadata=metadata; compiled->linemap_offset=compiled->metadata_bytes;
        memcpy(metadata+compiled->metadata_bytes,&map,sizeof(map));
        compiled->metadata_bytes+=(uint32_t)sizeof(map);
    }
done:
    return api_result(&saved, slot, status, status == RB_OK ? rb_heap_value(compiled) : RB_NIL, code);
}
