#include "rb_internal.h"

static rb_step enum_fail(rb_state *s, rb_status status) {
    if (status==RB_LIMIT) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"Enumerator resource limit exceeded");
    return rb_builtin_fail(s,status);
}
static rb_status enum_room(rb_state *s, rb_index frame, uint32_t extra) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; uint32_t need=r->argc+8, i; rb_status status;
    if (extra>UINT32_MAX-need || need+extra>UINT32_MAX-r->base) return RB_LIMIT;
    need+=extra;
    if (need<=r->nslot) return RB_OK;
    assert(frame+1==f->frame_count);
    status=rb_stack_reserve(s,r->base+need,f->frame_count,f->cont_count);
    if (status!=RB_OK) return status;
    r=&f->frames[frame];
    for (i=r->nslot;i<need;++i) f->values[r->base+i] = RB_NIL;
    f->value_count=r->base+need; r->nslot=need; return RB_OK;
}
static uint32_t enum_argc(rb_value arguments) {
    return arguments==RB_NIL ? 0 : ((rb_array *)rb_header_of(arguments))->length;
}
static rb_value enum_arguments(rb_state *s, rb_value old, uint32_t base, uint32_t count, rb_value keywords) {
    rb_fiber *f=s->current; rb_array *a; uint32_t n=enum_argc(old),i,total=count+(keywords!=RB_UNDEF);
    if (!total) return old;
    if (total<count || total>UINT32_MAX-n || sizeof(*a->items)>SIZE_MAX/(n+total)) return RB_UNDEF;
    a=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*a),RB_CORE_ARRAY);
    if (!a) return RB_UNDEF;
    a->items=rb_mem(s,NULL,0,(size_t)(n+total)*sizeof(*a->items));
    if (!a->items) return RB_UNDEF;
    a->capacity=n+total;
    for (i=0;i<n+total;++i) rb_gc_store(s,&a->h,&a->items[i],i<n ?
        ((rb_array *)rb_header_of(old))->items[i] : i==n+count ? keywords : f->values[base+i-n]);
    a->length=n+total; return rb_heap_value(a);
}
rb_value rb_enumerator_new(rb_state *s, rb_value receiver, rb_value method, rb_value arguments, rb_value size_proc, unsigned flags) {
    rb_enumerator *e=(rb_enumerator *)rb_object_new(s,RB_T_ENUMERATOR,sizeof(*e),RB_CORE_ENUMERATOR);
    if (!e) return RB_UNDEF;
    e->receiver=e->method=e->arguments=e->feed=e->result=e->size_proc=RB_NIL; e->peek=RB_UNDEF;
    rb_gc_store(s,&e->h,&e->receiver,receiver); rb_gc_store(s,&e->h,&e->method,method);
    rb_gc_store(s,&e->h,&e->arguments,arguments); rb_gc_store(s,&e->h,&e->size_proc,size_proc);
    e->flags=flags; return rb_heap_value(e);
}
static rb_value enum_proc(rb_state *s, rb_value self, unsigned code) {
    rb_proc *p=(rb_proc *)rb_object_new(s,RB_T_PROC,sizeof(*p),RB_CORE_PROC);
    if (!p) return RB_UNDEF;
    p->self=p->block=RB_NIL; rb_gc_store(s,&p->h,&p->self,self);
    p->code=(rb_code *)rb_header_of(s->core[code]); rb_gc_link(s,&p->h,&p->code->h);
    return rb_heap_value(p);
}
static rb_step enum_send(rb_state *s, rb_index frame, rb_value receiver, rb_value selector,
                          rb_value block, rb_value arguments, uint32_t stage, unsigned flags) {
    rb_fiber *f=s->current; uint32_t count=enum_argc(arguments),i,slot; rb_value keywords=RB_UNDEF;
    if (flags & RB_ENUM_KEYWORDS) keywords=((rb_array *)rb_header_of(arguments))->items[--count];
    rb_status status=enum_room(s,frame,count);
    if (status!=RB_OK) return enum_fail(s,status);
    slot=f->frames[frame].base+f->frames[frame].argc;
    for (i=0;i<count;++i) rb_root_store(s,&f->values[slot+1+i],((rb_array *)rb_header_of(arguments))->items[i]);
    rb_root_store(s,&f->request.receiver,receiver); rb_root_store(s,&f->request.selector,selector);
    rb_root_store(s,&f->request.block,block); rb_root_store(s,&f->request.keywords,keywords);
    f->request.args_base=slot+1; f->request.argc=count; f->request.destination=slot; f->request.call_flags=4;
    if (f->frames[frame].flags & RB_F_BUILTIN) f->continuations[f->frames[frame].continuation].stage=(uint16_t)stage;
    return RB_STEP_CALL;
}
/* These two generated instruction shims are ordinary Proc/code objects. The
 * producer invokes the current receiver method; its block preserves raw yield
 * arity and parks through the same switch commit as Fiber.yield. */
rb_step rb_enumerator_drive(rb_state *s, rb_index frame) {
    rb_fiber *f=s->current; rb_value self=f->frames[frame].self,block; rb_enumerator *e;
    if (!rb_type(self,RB_T_ENUMERATOR)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Enumerator required");
    e=(rb_enumerator *)rb_header_of(self); block=enum_proc(s,self,RB_CORE_ENUM_SINK);
    if (block==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
    rb_root_store(s,&f->values[f->frames[frame].base],block);
    return enum_send(s,frame,e->receiver,e->method,block,e->arguments,0,e->flags);
}
void rb_enumerator_resumed(rb_fiber *producer) {
    rb_enumerator *e=(rb_enumerator *)rb_header_of(producer->storage);
    if (e->producer!=producer) return;
    e->flags&=~RB_ENUM_FEED; e->feed = RB_NIL;
}
void rb_enumerator_complete(rb_state *s, rb_fiber *producer, rb_value result, rb_status status) {
    rb_enumerator *e=(rb_enumerator *)rb_header_of(producer->storage);
    if (e->producer!=producer) return;
    e->producer=NULL; e->flags&=RB_ENUM_SIZE_MASK;
    if (status==RB_OK) e->flags|=RB_ENUM_DONE;
    rb_gc_store(s,&e->h,&e->result,status==RB_OK ? result : RB_NIL);
    e->peek = RB_UNDEF; e->feed = RB_NIL;
}
static rb_step enum_stop(rb_state *s, rb_enumerator *e) {
    rb_status status;
    if (e->peek==RB_UNDEF) {
        status=rb_fail(s,RB_CORE_STOP_ITERATION,"iteration reached an end");
        if (status!=RB_EXCEPTION) return enum_fail(s,status);
        rb_gc_store(s,&((rb_exception *)rb_header_of(s->pending_error))->h,
            &((rb_exception *)rb_header_of(s->pending_error))->result,e->result);
        rb_gc_store(s,&e->h,&e->peek,s->pending_error);
    } else rb_root_store(s,&s->pending_error,e->peek);
    return enum_fail(s,RB_EXCEPTION);
}
static rb_step enum_read(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    rb_enumerator *e=(rb_enumerator *)rb_header_of(r->self); uint32_t slot=r->base+r->argc;
    int peek=id==B_ENUM_PEEK || id==B_ENUM_PEEK_VALUES, values=id==B_ENUM_NEXT_VALUES || id==B_ENUM_PEEK_VALUES;
    rb_value value; rb_array *a;
    if (e->flags & RB_ENUM_DONE) return enum_stop(s,e);
    if (c->stage) {
        value=f->values[slot];
        if (!rb_type(value,RB_T_ARRAY)) return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,"invalid Enumerator yield packet");
        rb_gc_store(s,&e->h,&e->peek,value); e->flags|=RB_ENUM_HAVE;
    }
    if (!(e->flags & RB_ENUM_HAVE)) {
        if (!e->producer) {
            if (s->next_identity==UINT64_MAX) return enum_fail(s,RB_LIMIT);
            value=enum_proc(s,r->self,RB_CORE_ENUM_DRIVER);
            if (value==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[slot+2],value); value=rb_fiber_new(s,value);
            if (value==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            rb_gc_link(s,&e->h,rb_header_of(value)); e->producer=(rb_fiber *)rb_header_of(value);
            e->producer->flags|=RB_FIBER_ENUMERATOR;
            rb_gc_store(s,&e->producer->h,&e->producer->storage,r->self);
        }
        rb_root_store(s,&f->values[slot+1],e->feed);
        rb_root_store(s,&f->request.receiver,rb_heap_value(e->producer)); f->request.selector = RB_NIL;
        f->request.block = RB_NIL; f->request.keywords = RB_UNDEF;
        f->request.args_base=slot+1; f->request.argc=e->producer->status==RB_FIBER_SUSPENDED ? 1u : 0u;
        f->request.destination=slot; f->request.call_flags=4u|RB_CALL_ENUM_RESUME;
        c->stage=1; return RB_STEP_CALL;
    }
    a=(rb_array *)rb_header_of(e->peek);
    value=values || a->length>1 ? e->peek : a->length ? a->items[0] : RB_NIL;
    if (peek && (values || a->length>1)) {
        rb_array *copy=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*copy),RB_CORE_ARRAY); uint32_t i;
        if (!copy) return rb_builtin_fail(s,RB_OOM);
        rb_root_store(s,&f->values[slot+2],rb_heap_value(copy));
        if (a->length) {
            copy->items=rb_mem(s,NULL,0,(size_t)a->length*sizeof(*copy->items));
            if (!copy->items) return rb_builtin_fail(s,RB_OOM);
            copy->capacity=a->length;
            for (i=0;i<a->length;++i) rb_gc_store(s,&copy->h,&copy->items[i],a->items[i]);
            copy->length=a->length;
        }
        value=rb_heap_value(copy);
    }
    if (!peek) { e->flags&=~RB_ENUM_HAVE; e->peek = RB_UNDEF; }
    return rb_builtin_return(s,value);
}
rb_step rb_enumerator_step(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_cont *c=&f->continuations[r->continuation];
    uint32_t base=r->base, argc=r->argc, slot=base+argc; rb_enumerator *e; rb_value value,arguments; rb_status status;
    if (id==B_TO_ENUM) {
        rb_value selector=argc ? f->values[base] : rb_intern(s,"each",4);
        if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        if (rb_type(selector,RB_T_STRING)) {
            rb_string *text=(rb_string *)rb_header_of(selector);
            selector=rb_intern(s,(const char *)text->bytes,text->length);
            if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        } else if (!rb_is_symbol(selector)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"method name must be Symbol or String");
        rb_root_store(s,&f->values[slot],selector);
        arguments=enum_arguments(s,RB_NIL,base+1,argc ? argc-1 : 0,rb_keyword_count(r->keywords) ? r->keywords : RB_UNDEF);
        if (arguments==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        rb_root_store(s,&f->values[slot+2],arguments);
        value=rb_enumerator_new(s,r->self,selector,arguments,r->block,rb_keyword_count(r->keywords) ? RB_ENUM_KEYWORDS : 0);
        return value==RB_UNDEF ? rb_builtin_fail(s,RB_OOM) : rb_builtin_return(s,value);
    }
    if ((id==B_ENUM_FEED ? argc!=1 : id!=B_ENUM_EACH && argc))
        return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"wrong number of arguments");
    if (id==B_STOP_RESULT) {
        if (!rb_type(r->self,RB_T_EXCEPTION)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Exception required");
        return rb_builtin_return(s,((rb_exception *)rb_header_of(r->self))->result);
    }
    if (!rb_type(r->self,RB_T_ENUMERATOR)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Enumerator required");
    e=(rb_enumerator *)rb_header_of(r->self);
    if (id>=B_ENUM_NEXT && id<=B_ENUM_PEEK_VALUES) return enum_read(s,frame,id);
    if (id==B_ENUM_FEED) {
        if (e->flags & RB_ENUM_FEED) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"feed value already set");
        rb_gc_store(s,&e->h,&e->feed,f->values[base]); e->flags|=RB_ENUM_FEED; return rb_builtin_return(s,RB_NIL);
    }
    if (id==B_ENUM_EACH) {
        unsigned flags=e->flags & RB_ENUM_SIZE_MASK;
        if (c->stage) return rb_builtin_return(s,f->values[slot]);
        if (argc) flags&=~RB_ENUM_KEYWORDS;
        arguments=enum_arguments(s,e->arguments,base,argc,RB_UNDEF);
        if (arguments==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        rb_root_store(s,&f->values[slot+2],arguments);
        if (r->block==RB_NIL) {
            if (!argc) return rb_builtin_return(s,r->self);
            value=rb_enumerator_new(s,e->receiver,e->method,arguments,RB_NIL,0);
            return value==RB_UNDEF ? rb_builtin_fail(s,RB_OOM) : rb_builtin_return(s,value);
        }
        return enum_send(s,frame,e->receiver,e->method,r->block,arguments,1,flags);
    }
    if (id==B_ENUM_SIZE) {
        uint32_t count=enum_argc(e->arguments),i; rb_value keywords=RB_UNDEF;
        if (e->flags & RB_ENUM_FIXED_SIZE) return rb_builtin_return(s,e->size_proc);
        if (e->flags & RB_ENUM_RECEIVER_SIZE) {
            if (c->stage!=RB_INDEX_RESULT && c->stage!=RB_INDEX_SPECULATIVE) {
                rb_step step=rb_checked_send(s,frame,e->receiver,"size");
                if (step!=RB_STEP_DISPATCH) return step;
            }
            value=f->values[slot];
            return rb_builtin_return(s,value==RB_UNDEF ? RB_NIL : value);
        }
        if (c->stage) return rb_builtin_return(s,f->values[slot]);
        if (e->flags & RB_ENUM_RANGE_SIZE) {
            rb_root_store(s,&f->request.receiver,e->receiver);
            f->request.selector=RB_NIL; f->request.block=RB_NIL; f->request.keywords=RB_UNDEF;
            f->request.args_base=slot; f->request.argc=0; f->request.destination=slot;
            f->request.call_flags=RB_CALL_RANGE_SIZE; c->stage=1;
            return RB_STEP_CALL;
        }
        if (!rb_type(e->size_proc,RB_T_PROC)) {
            if (e->flags & RB_ENUM_HASH_SIZE)
                return rb_builtin_return(s,rb_fixnum(rb_hash_live((const rb_hash *)rb_header_of(e->receiver))));
            return rb_builtin_return(s,e->flags & RB_ENUM_ARRAY_SIZE ? rb_fixnum(((rb_array *)rb_header_of(e->receiver))->length) : RB_NIL);
        }
        if (e->flags & RB_ENUM_KEYWORDS) keywords=((rb_array *)rb_header_of(e->arguments))->items[--count];
        status=enum_room(s,frame,count); if (status!=RB_OK) return enum_fail(s,status);
        for (i=0;i<count;++i) rb_root_store(s,&f->values[slot+1+i],((rb_array *)rb_header_of(e->arguments))->items[i]);
        c=&f->continuations[f->frames[frame].continuation]; c->stage=1;
        status=rb_push_proc_keywords(s,(rb_proc *)rb_header_of(e->size_proc),count,slot+1,slot,keywords);
        return status==RB_OK ? RB_STEP_DISPATCH : enum_fail(s,status);
    }
    if (id==B_ENUM_REWIND) {
        if (e->producer && e->producer->status==RB_FIBER_RUNNING)
            return rb_builtin_error(s,RB_CORE_FIBER_ERROR,"cannot rewind a running Enumerator");
        if (!c->stage) {
            rb_value selector=rb_intern(s,"rewind",6);
            if (selector==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            if (rb_lookup(rb_lookup_class(s,e->receiver),selector)) return enum_send(s,frame,e->receiver,selector,RB_NIL,RB_NIL,1,0);
        }
        e->producer=NULL; e->flags&=RB_ENUM_SIZE_MASK;
        e->feed = RB_NIL; e->peek = RB_UNDEF; e->result = RB_NIL;
        return rb_builtin_return(s,r->self);
    }
    return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,"unknown Enumerator builtin");
}
static rb_status enum_code(rb_state *s, unsigned core, unsigned op, unsigned flags) {
    rb_code *code=(rb_code *)rb_object_new(s,RB_T_CODE,sizeof(*code),RB_CORE_COUNT);
    uint32_t words[]={op,0,0,0,OP_FINISH,0,0,0};
    if (!code) return RB_OOM;
    rb_root_store(s,&s->core[core],rb_heap_value(code));
    code->words=rb_mem(s,NULL,0,sizeof(words)); if (!code->words) return RB_OOM;
    memcpy(code->words,words,sizeof(words)); code->word_count=8; code->register_count=1; code->flags=C_PROC|flags;
    return rb_code_seal(s,code,core==RB_CORE_ENUM_DRIVER ? RB_SEAL_ENUM_DRIVER : RB_SEAL_ENUM_SINK);
}
rb_status rb_enumerators_init(rb_state *s) {
    rb_value selector; rb_method *resume; rb_status status=rb_install_methods(s,RB_BOOT_ENUM);
    if (status!=RB_OK) return status;
    status=enum_code(s,RB_CORE_ENUM_DRIVER,OP_ENUM_DRIVE,0);
    if (status==RB_OK) status=enum_code(s,RB_CORE_ENUM_SINK,OP_ENUM_YIELD,C_RAW_ARGS);
    if (status!=RB_OK) return status;
    selector=rb_intern(s,"resume",6); if (selector==RB_UNDEF) return RB_OOM;
    resume=rb_lookup((rb_class *)rb_header_of(s->core[RB_CORE_FIBER]),selector);
    assert(resume && resume->builtin_id==B_FIBER_RESUME);
    rb_root_store(s,&s->core[RB_CORE_ENUM_RESUME],rb_heap_value(resume));
    selector=rb_intern(s,"size",4); if (selector==RB_UNDEF) return RB_OOM;
    resume=rb_lookup((rb_class *)rb_header_of(s->core[RB_CORE_RANGE]),selector);
    assert(resume && resume->builtin_id==B_RANGE_SIZE);
    rb_root_store(s,&s->core[RB_CORE_RANGE_SIZE],rb_heap_value(resume)); return RB_OK;
}
