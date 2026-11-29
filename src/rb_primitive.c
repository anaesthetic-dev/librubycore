#include "rb_internal.h"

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
    case P_ENUMERATOR: {
        rb_array *args; uint32_t i;
        /* Installation bodies use optional positional parameters. Read their
         * authoritative cells, retaining omitted versus explicit nil arguments. */
        if (count || !r->method || r->argc>r->code->local_count) goto invalid;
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
        value=rb_enumerator_new(s,r->self,r->method->selector,value,RB_NIL,0);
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
        status=packet->length>1 ? rb_push_proc_blockarg(s,(rb_proc *)rb_header_of(r->block),base+1,destination) :
            rb_push_proc(s,(rb_proc *)rb_header_of(r->block),packet->length,base+1,destination);
        return status==RB_OK ? RB_STEP_DISPATCH : primitive_fail(s,status);
    }
    case P_SAME:
        if (count!=2) goto invalid;
        value=f->values[base]==f->values[base+1] ? RB_TRUE : RB_FALSE; break;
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
