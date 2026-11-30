#include "rb_internal.h"
#include <float.h>

static rb_value range_count(rb_state *s, rb_range *range) {
    const uint64_t infinity=UINT64_C(0x7ff0000000000000);
    rb_value first=range->first,last=range->last;
    double low,high,span,error,steps;
    uint64_t bits;
    if (!rb_is_fixnum(first) && !rb_type(first,RB_T_BIGINT)) return RB_NIL;
    if (last==RB_NIL) return rb_float_new(s,infinity);
    if (rb_is_fixnum(first) && rb_is_fixnum(last)) {
        int64_t difference=rb_fixnum_get(last)-rb_fixnum_get(first);
        return difference<0 ? rb_fixnum(0) : rb_integer_literal(s,(uint64_t)difference+!range->exclusive,0);
    }
    if (!rb_float_bits(last,&bits)) return RB_NIL;
    memcpy(&high,&bits,sizeof(high));
    (void)rb_number_double(first,&low);
    if (high<low) return rb_fixnum(0);
    span=high-low;
    memcpy(&bits,&span,sizeof(bits));
    if (bits==infinity) return rb_float_new(s,infinity);
    if ((bits & infinity)==infinity) return rb_float_integer(s,bits);
    if (range->exclusive && span<1.0) return rb_fixnum(span>0.0);
    /* Round the distance conservatively for an exclusive bound, then check
     * the next projected element against the original endpoint. */
    error=((low<0 ? -low : low)+(high<0 ? -high : high)+span)*DBL_EPSILON;
    if (error>0.5) error=0.5;
    span+=range->exclusive ? -error : error;
    memcpy(&bits,&span,sizeof(bits));
    bits=rb_float_floor_bits(bits);
    memcpy(&steps,&bits,sizeof(steps));
    if (range->exclusive && low+(steps+1.0)<high) steps+=1.0;
    steps+=1.0;
    memcpy(&bits,&steps,sizeof(bits));
    return rb_float_integer(s,bits);
}

static rb_step primitive_fail(rb_state *s, rb_status status) {
    if (status==RB_LIMIT) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"primitive resource limit exceeded");
    return rb_builtin_fail(s,status);
}
rb_step rb_primitive_step(rb_state *s, uint32_t frame, uint32_t destination, uint32_t offset) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_site site;
    uint32_t base,count; rb_value value=RB_NIL; rb_status status;
    if (destination>=r->nslot || offset>r->code->metadata_bytes || sizeof(site)>r->code->metadata_bytes-offset) goto invalid;
    memcpy(&site,r->code->metadata+offset,sizeof(site));
    if (site.args>r->nslot || site.argc>r->nslot-site.args || site.argc<(unsigned)((site.flags & 2u)!=0)) goto invalid;
    base=r->base+site.args; destination+=r->base; count=site.argc-((site.flags & 2u)!=0);
    switch (site.selector) {
    case P_BLOCK_GIVEN:
        if (count) goto invalid;
        value=r->block!=RB_NIL ? RB_TRUE : RB_FALSE; break;
    case P_ENUMERATOR: case P_RECEIVER_ENUMERATOR: case P_FIXED_ENUMERATOR: case P_ARRAY_ENUMERATOR:
    case P_RANGE_ENUMERATOR: {
        rb_array *args; uint32_t i; rb_value size=RB_NIL;
        unsigned flags=site.selector==P_RECEIVER_ENUMERATOR ? RB_ENUM_RECEIVER_SIZE :
                       site.selector==P_FIXED_ENUMERATOR ? RB_ENUM_FIXED_SIZE :
                       site.selector==P_ARRAY_ENUMERATOR ? RB_ENUM_ARRAY_SIZE :
                       site.selector==P_RANGE_ENUMERATOR ? RB_ENUM_RANGE_SIZE : 0u;
        /* Read positional arguments from their authoritative cells, retaining
         * omitted versus explicit nil arguments. */
        if (count!=(unsigned)(flags==RB_ENUM_FIXED_SIZE) ||
            !r->method || r->argc>r->code->local_count) goto invalid;
        if (flags==RB_ENUM_ARRAY_SIZE && !rb_type(r->self,RB_T_ARRAY)) goto invalid;
        if (flags==RB_ENUM_RANGE_SIZE && (!rb_type(r->self,RB_T_RANGE) ||
            !rb_type(s->core[RB_CORE_RANGE_SIZE_CODE],RB_T_CODE))) goto invalid;
        if (count) size=f->values[base];
        if (r->argc) {
            args=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*args),RB_CORE_ARRAY);
            if (!args) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[destination],rb_heap_value(args));
            args->items=rb_mem(s,NULL,0,(size_t)r->argc*sizeof(*args->items));
            if (!args->items) return rb_builtin_fail(s,RB_OOM);
            args->capacity=r->argc;
            for (i=0;i<r->argc;++i) rb_gc_store(s,&args->h,&args->items[args->length++],rb_local_get(s,frame,i));
            value=rb_heap_value(args);
        }
        value=rb_enumerator_new(s,r->self,r->method->selector,value,size,flags);
        if (value==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        break;
    }
    case P_PACK: case P_YIELD_PACKET: {
        rb_array *packet;
        if (count!=(site.selector==P_PACK ? 1u : 2u) || !rb_type(f->values[base],RB_T_ARRAY)) goto invalid;
        packet=(rb_array *)rb_header_of(f->values[base]);
        if (site.selector==P_PACK) {
            value=packet->length>1 ? f->values[base] : packet->length ? packet->items[0] : RB_NIL;
            break;
        }
        if (!rb_type(r->block,RB_T_PROC))
            return rb_builtin_error(s,RB_CORE_LOCAL_JUMP_ERROR,"no block given");
        /* Packing a multi-value yield exposes the packet itself to Ruby.
         * A match callback can shrink it before the transform runs. */
        status=(packet->length>1 || f->values[base]==f->values[base+1]) ?
            rb_push_proc_blockarg(s,(rb_proc *)rb_header_of(r->block),base+1,destination) :
            rb_push_proc(s,(rb_proc *)rb_header_of(r->block),packet->length,base+1,destination);
        return status==RB_OK ? RB_STEP_DISPATCH : primitive_fail(s,status);
    }
    case P_SAME:
        if (count!=2) goto invalid;
        value=f->values[base]==f->values[base+1] ? RB_TRUE : RB_FALSE; break;
    case P_ARRAY_APPEND:
        if (count!=2 || !rb_type(f->values[base],RB_T_ARRAY)) goto invalid;
        status=rb_array_append(s,(rb_array *)rb_header_of(f->values[base]),f->values[base+1]);
        if (status!=RB_OK) return primitive_fail(s,status);
        break;
    case P_ARRAY_PART: {
        rb_array *array;
        rb_value index;
        if (count!=2 || !rb_type(f->values[base],RB_T_ARRAY)) goto invalid;
        array=(rb_array *)rb_header_of(f->values[base]); index=f->values[base+1];
        if (index==RB_NIL) value=rb_fixnum(array->length);
        else {
            int64_t at;
            if (!rb_is_fixnum(index)) goto invalid;
            at=rb_fixnum_get(index);
            if (at>=0 && (uint64_t)at<array->length) value=array->items[at];
        }
        break;
    }
    case P_INTEGER_ORDER:
        if (count!=2) goto invalid;
        value=rb_integer_order(f->values[base],f->values[base+1]);
        break;
    case P_INTEGER_ADD:
        if (count!=2) goto invalid;
        value=rb_integer_add(s,f->values[base],f->values[base+1],0);
        if (value==RB_UNDEF) return rb_builtin_fail(s,RB_EXCEPTION);
        break;
    case P_COMPARISON_ACTIVE:
        if (count!=1 || !r->code->local_count) goto invalid;
        value=RB_FALSE;
        for (uint32_t i=frame;i-- >0;) {
            rb_frame *outer=&f->frames[i];
            if (outer->code==r->code && outer->self==r->self && rb_local_get(s,i,0)==f->values[base]) {
                value=RB_TRUE;
                break;
            }
        }
        break;
    case P_ARGUMENT_COUNT:
        if (count) goto invalid;
        value=rb_fixnum(r->argc);
        break;
    case P_RANGE_PART: {
        rb_range *range;
        rb_value field;
        if (count!=2) goto invalid;
        if (!rb_type(f->values[base],RB_T_RANGE))
            return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Range required");
        range=(rb_range *)rb_header_of(f->values[base]); field=f->values[base+1];
        if (field==rb_fixnum(0)) value=range->first;
        else if (field==rb_fixnum(1)) value=range->last;
        else if (field==rb_fixnum(2)) value=range->exclusive ? RB_TRUE : RB_FALSE;
        else goto invalid;
        break;
    }
    case P_RANGE_COUNT:
        if (count!=1 || !rb_type(f->values[base],RB_T_RANGE)) goto invalid;
        value=range_count(s,(rb_range *)rb_header_of(f->values[base]));
        if (value==RB_UNDEF) return rb_builtin_fail(s,RB_EXCEPTION);
        break;
    case P_HASH_SIZE: {
        rb_table *table;
        if (count!=1 || !rb_type(f->values[base],RB_T_HASH)) goto invalid;
        table=((rb_hash *)rb_header_of(f->values[base]))->table;
        value=rb_fixnum(table ? table->live : 0);
        break;
    }
    case P_HASH_PAIRS:
        if (count!=1 || !(site.flags & 2u) || !rb_type(f->values[base],RB_T_HASH) ||
            !rb_type(f->values[base+1],RB_T_PROC)) goto invalid;
        rb_root_store(s,&f->request.receiver,f->values[base]);
        rb_root_store(s,&f->request.block,f->values[base+1]);
        f->request.selector=RB_NIL; f->request.keywords=RB_UNDEF;
        f->request.args_base=base; f->request.argc=0; f->request.destination=destination;
        f->request.call_flags=RB_CALL_HASH_PAIRS | (site.flags & RB_CALL_LITERAL); return RB_STEP_CALL;
    case P_REGISTER_COMPARE: case P_REGISTER_RANGE_SIZE: {
        rb_class *owner;
        rb_value method,selector=f->values[base];
        if (count!=1 || !(r->code->flags & C_CLASS) || !rb_is_symbol(selector) ||
            (!rb_type(r->self,RB_T_MODULE) && !rb_type(r->self,RB_T_CLASS))) goto invalid;
        owner=(rb_class *)rb_header_of(r->self);
        method=rb_table_get(owner->methods,selector);
        if (!rb_type(method,RB_T_METHOD) || !((rb_method *)rb_header_of(method))->code) goto invalid;
        rb_root_store(s,&s->core[site.selector==P_REGISTER_COMPARE ? RB_CORE_COMPARE_CODE : RB_CORE_RANGE_SIZE_CODE],
            rb_heap_value(((rb_method *)rb_header_of(method))->code));
        /* The comparison helper is absent from language lookup. The original
         * Range#size remains public and its compiled body is also used by each.size. */
        if (site.selector==P_REGISTER_COMPARE) {
            status=rb_method_mutate(s,owner,selector,RB_NIL,B_REMOVE_METHOD);
            if (status!=RB_OK) return primitive_fail(s,status);
        }
        break;
    }
    case P_COMPARISON_ORDER: {
        rb_target home={0,0};
        if (count!=3 || !rb_type(s->core[RB_CORE_COMPARE_CODE],RB_T_CODE)) goto invalid;
        status=rb_push_code(s,(rb_code *)rb_header_of(s->core[RB_CORE_COMPARE_CODE]),NULL,NULL,r->self,
                            home,count,base,destination);
        return status==RB_OK ? RB_STEP_DISPATCH : primitive_fail(s,status);
    }
    case P_SEND:
        if (count<2 || !rb_is_symbol(f->values[base+1])) goto invalid;
        rb_root_store(s,&f->request.receiver,f->values[base]);
        rb_root_store(s,&f->request.selector,f->values[base+1]);
        rb_root_store(s,&f->request.block,site.flags & 2u ? f->values[base+count] : RB_NIL);
        f->request.keywords = RB_UNDEF;
        f->request.args_base=base+2; f->request.argc=count-2; f->request.destination=destination;
        f->request.call_flags=4u | (site.flags & RB_CALL_LITERAL); return RB_STEP_CALL;
    case P_ALIAS: {
        rb_method *method;
        if (count!=2 || (!rb_type(r->self,RB_T_MODULE) && !rb_type(r->self,RB_T_CLASS)) ||
            !rb_is_symbol(f->values[base]) || !rb_is_symbol(f->values[base+1])) goto invalid;
        method=rb_lookup((rb_class *)rb_header_of(r->self),f->values[base+1]);
        if (!method || !method->code || method->flags || method->visibility) goto invalid;
        /* Native-library entry alias: immutable shared body, independently named
         * entry (detect's no-block Enumerator retains :detect). No forwarding. */
        status=rb_define(s,(rb_class *)rb_header_of(r->self),f->values[base],method->code,0);
        if (status!=RB_OK) return primitive_fail(s,status);
        break;
    }
    default: goto invalid;
    }
    rb_root_store(s,&f->values[destination],value); return RB_STEP_DISPATCH;
invalid:
    return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,"invalid prelude primitive");
}
