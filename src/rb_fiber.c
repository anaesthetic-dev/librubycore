#include "rb_internal.h"

static rb_step fiber_transfer(rb_state *s, rb_target target, unsigned kind, rb_value value) {
    rb_transfer *t = &s->current->transfer;
    t->target = target; t->kind = kind; t->origin_pc = 0;
    rb_root_store(s, &t->value, value);
    return RB_STEP_TRANSFER;
}
static rb_step fiber_return(rb_state *s, rb_index frame, rb_value value) {
    rb_target target = {s->current->identity, s->current->frames[frame].invocation};
    return fiber_transfer(s, target, RB_X_RETURN, value);
}
static rb_step fiber_failed(rb_state *s, rb_status status) {
    rb_target none = {0, 0};
    if (status == RB_OOM) rb_root_store(s, &s->pending_error, s->core[RB_CORE_OOM]);
    else if (status == RB_LIMIT || s->pending_error == RB_NIL)
        rb_fail(s, RB_CORE_RANGE_ERROR, "fiber resource limit exceeded");
    rb_gc_store(s, &s->current->h, &s->current->exception, s->pending_error);
    return fiber_transfer(s, none, RB_X_RAISE, s->pending_error);
}
static rb_step fiber_error(rb_state *s, unsigned klass, const char *message) {
    return fiber_failed(s, rb_fail(s, klass, message));
}

rb_status rb_fibers_init(rb_state *s) {
    static const struct { uint8_t builtin; char name[8]; } methods[] = {
        {B_FIBER_NEW,"new"}, {B_FIBER_YIELD,"yield"}, {B_FIBER_CURRENT,"current"},
        {B_FIBER_RESUME,"resume"}, {B_FIBER_ALIVE,"alive?"}
    };
    rb_class *fiber = (rb_class *)rb_header_of(s->core[RB_CORE_FIBER]);
    rb_class *singleton;
    rb_value name;
    rb_status status;
    size_t i;
    status=rb_singleton_class(s,s->core[RB_CORE_FIBER],&singleton);
    if (status!=RB_OK) return status;
    status=rb_boot_constant(s,RB_CORE_FIBER,"Fiber",5);
    if (status != RB_OK) return status;
    for (i = 0; i < sizeof(methods) / sizeof(*methods); ++i) {
        name = rb_intern(s, methods[i].name, strlen(methods[i].name));
        if (name == RB_UNDEF) return RB_OOM;
        status = rb_define(s, i < 3 ? singleton : fiber, name, NULL, methods[i].builtin);
        if (status != RB_OK) return status;
    }
    return RB_OK;
}

/* Pack only suspension results. The first resume passes individual arguments
 * through a separate indexed window on the child before rb_push_proc binds them. */
static rb_status fiber_pack(rb_state *s, uint32_t base, uint32_t argc, uint32_t slot, int array, rb_value keywords) {
    rb_fiber *f = s->current;
    rb_array *a;
    uint32_t i,count=argc;
    if (rb_keyword_count(keywords)) { if (count==UINT32_MAX) return RB_LIMIT; ++count; }
    if (!array && count < 2) {
        rb_root_store(s, &f->values[slot], argc ? f->values[base] : count ? keywords : RB_NIL);
        return RB_OK;
    }
    if (count && sizeof(*a->items) > SIZE_MAX / count) return RB_LIMIT;
    a = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*a), RB_CORE_ARRAY);
    if (!a) return RB_OOM;
    rb_root_store(s, &f->values[slot], rb_heap_value(a));
    if (count) {
        a->items = rb_mem(s, NULL, 0, (size_t)count * sizeof(*a->items));
        if (!a->items) return RB_OOM;
    }
    for (i=0;i<count;++i) rb_gc_store(s,&a->h,&a->items[i],i==argc ? keywords : f->values[base+i]);
    a->capacity = a->length = count;
    return RB_OK;
}

static uint32_t fiber_parked(rb_fiber *f, unsigned builtin) {
    rb_frame *r;
    if (!f->frame_count) return RB_NO_INDEX;
    r = &f->frames[f->frame_count-1];
    if (builtin==B_FIBER_YIELD && r->code && (r->code->flags & C_RAW_ARGS) && r->pc==4 && r->base<f->value_count)
        return r->base;
    if (!(r->flags & RB_F_BUILTIN) || !r->method || r->method->builtin_id != builtin ||
        r->continuation >= f->cont_count || f->continuations[r->continuation].stage != 1 ||
        r->argc >= r->nslot || r->base >= f->value_count || r->argc >= f->value_count-r->base)
        return RB_NO_INDEX;
    return r->base + r->argc;
}

static rb_status fiber_start(rb_state *s, rb_fiber *child, uint32_t base, uint32_t argc, rb_value keywords) {
    rb_fiber *parent = s->current;
    rb_proc *proc = (rb_proc *)rb_header_of(child->entry_proc);
    rb_handle_scope roots;
    rb_handle keep;
    rb_status status;
    uint32_t i;
    assert(!child->frame_count && !child->value_count && !child->cont_count);
    if (argc > UINT32_MAX-proc->code->register_count || s->next_identity == UINT64_MAX)
        return RB_LIMIT;
    status = rb_scope_open(s, &roots);
    if (status != RB_OK) return status;
    status = rb_handle_push(&roots, rb_heap_value(parent), &keep);
    if (status == RB_OK) {
        /* The parent handle and current child root cover both complete graphs.
         * Reserve/push do not poll GC or permit allocator reentry. No scheduler
         * state or resumer link changes until all preparation has succeeded. */
        rb_publish(s, &child->h); s->current = child;
        status = rb_stack_reserve(s, argc + proc->code->register_count, 1, proc->code->unwind_reserve);
        if (status == RB_OK) {
            for (i = 0; i < argc; ++i) rb_root_store(s, &child->values[i], parent->values[base+i]);
            child->value_count = argc;
            status=rb_push_proc_keywords(s,proc,argc,0,RB_NO_INDEX,keywords);
            for (i = 0; i < argc; ++i) child->values[i] = RB_NIL;
            if (status != RB_OK) {
                assert(!child->frame_count && !child->cont_count);
                child->value_count = 0;
            }
        }
        rb_publish(s, &parent->h); s->current = parent;
    }
    rb_scope_close(&roots);
    return status;
}

/* Callers check identity exhaustion before allocating the entry Proc. */
rb_value rb_fiber_new(rb_state *s, rb_value entry) {
    rb_fiber *child;
    assert(s->next_identity<UINT64_MAX);
    child=(rb_fiber *)rb_object_new(s,RB_T_FIBER,sizeof(*child),RB_CORE_FIBER);
    if (!child) return RB_UNDEF;
    child->exception=child->entry_proc=child->storage=child->transfer.value=child->handled_exception=RB_NIL;
    child->request.receiver=child->request.selector=child->request.block=RB_NIL;
    child->request.keywords=RB_UNDEF; child->request.destination=child->resumer_destination=RB_NO_INDEX;
    child->identity=++s->next_identity; child->status=RB_FIBER_NEW;
    child->owner_thread = s->active_thread ? s->active_thread->thread_id : 1u;
    rb_gc_store(s,&child->h,&child->entry_proc,entry); return rb_heap_value(child);
}
rb_step rb_fiber_yield_values(rb_state *s, uint32_t base, uint32_t argc, uint32_t slot, int array) {
    rb_fiber *f=s->current, *parent=f->resumer; rb_frame *r;
    uint32_t destination; rb_status status;
    if (s->api_depth) return fiber_error(s,RB_CORE_FIBER_ERROR,"cannot switch fibers across a synchronous native callback");
    if (f==s->main_fiber || !parent) return fiber_error(s,RB_CORE_FIBER_ERROR,"attempt to yield on a not resumed fiber");
    destination=fiber_parked(parent,B_FIBER_RESUME);
    assert(parent->status==RB_FIBER_SUSPENDED && destination!=RB_NO_INDEX && destination==f->resumer_destination);
    status=fiber_pack(s,base,argc,slot,array || (f->flags & RB_FIBER_ENUMERATOR),RB_UNDEF);
    if (status!=RB_OK) return fiber_failed(s,status);
    rb_root_store(s,&parent->values[destination],f->values[slot]);
    f->values[slot] = RB_NIL;
    r=&f->frames[f->frame_count-1];
    if (r->flags & RB_F_BUILTIN) f->continuations[r->continuation].stage=1;
    rb_gc_store(s,&f->h,&f->exception,s->pending_error);
    f->resumer=NULL; f->resumer_destination=RB_NO_INDEX;
    f->status=RB_FIBER_SUSPENDED; parent->status=RB_FIBER_RUNNING;
    rb_root_store(s,&s->pending_error,parent->exception); rb_publish(s,&parent->h); s->current=parent;
    return RB_STEP_SWITCH;
}

rb_step rb_fiber_builtin(rb_state *s, rb_index frame, unsigned builtin) {
    rb_fiber *f = s->current, *child;
    rb_frame *r = &f->frames[frame];
    uint32_t base = r->base, argc = r->argc, slot = base+argc, destination;
    uint32_t continuation = r->continuation;
    rb_status status;
    rb_value self = r->self;
    switch (builtin) {
    case B_FIBER_NEW:
        if (argc) goto arity;
        if (self != s->core[RB_CORE_FIBER])
            return fiber_error(s, RB_CORE_TYPE_ERROR, "fiber subclass constructor not available in this slice");
        if (!rb_type(r->block, RB_T_PROC))
            return fiber_error(s, RB_CORE_ARGUMENT_ERROR, "tried to create Proc object without a block");
        if (s->next_identity == UINT64_MAX) return fiber_failed(s, RB_LIMIT);
        self=rb_fiber_new(s,r->block);
        return self==RB_UNDEF ? fiber_failed(s,RB_OOM) : fiber_return(s,frame,self);
    case B_FIBER_CURRENT:
        if (argc) goto arity;
        return fiber_return(s, frame, rb_heap_value(f));
    case B_FIBER_ALIVE:
        if (argc) goto arity;
        if (!rb_type(self, RB_T_FIBER)) goto receiver;
        child = (rb_fiber *)rb_header_of(self);
        return fiber_return(s, frame, child->status == RB_FIBER_DEAD ? RB_FALSE : RB_TRUE);
    case B_FIBER_RESUME:
        if (f->continuations[continuation].stage) return fiber_return(s, frame, f->values[slot]);
        if (s->api_depth) goto foreign;
        if (!rb_type(self, RB_T_FIBER)) goto receiver;
        child = (rb_fiber *)rb_header_of(self);
        if (child->owner_thread != (s->active_thread ? s->active_thread->thread_id : 1u))
            return fiber_error(s, RB_CORE_FIBER_ERROR, "fiber called across threads");
        if (child->status == RB_FIBER_DEAD)
            return fiber_error(s, RB_CORE_FIBER_ERROR, "dead fiber called");
        if (child == f || child == s->main_fiber || child->resumer ||
            (child->status != RB_FIBER_NEW && child->status != RB_FIBER_SUSPENDED))
            return fiber_error(s, RB_CORE_FIBER_ERROR, "attempt to resume a resumed fiber");
        if (child->status == RB_FIBER_NEW) {
            if (!rb_type(child->entry_proc, RB_T_PROC))
                return fiber_error(s, RB_CORE_FIBER_ERROR, "uninitialized fiber");
            status=fiber_start(s,child,base,argc,r->keywords);
            if (status != RB_OK) return fiber_failed(s, status);
        } else {
            destination = fiber_parked(child, B_FIBER_YIELD);
            if (destination == RB_NO_INDEX)
                return fiber_error(s, RB_CORE_FIBER_ERROR, "attempt to resume a resumed fiber");
            status=fiber_pack(s,base,argc,slot,0,r->keywords);
            if (status != RB_OK) return fiber_failed(s, status);
            rb_root_store(s, &child->values[destination], f->values[slot]);
            if (child->flags & RB_FIBER_ENUMERATOR) rb_enumerator_resumed(child);
        }
        /* Allocation-free switch commit. Only indexed continuation state remains
         * live when the trampoline next dispatches. */
        f->values[slot] = RB_NIL;
        f->continuations[continuation].stage = 1;
        rb_gc_store(s, &f->h, &f->exception, s->pending_error);
        rb_gc_link(s, &child->h, &f->h); child->resumer = f;
        child->resumer_destination = slot;
        f->status = RB_FIBER_SUSPENDED; child->status = RB_FIBER_RUNNING;
        rb_root_store(s, &s->pending_error, child->exception);
        rb_publish(s, &child->h); s->current = child;
        return RB_STEP_SWITCH;
    case B_FIBER_YIELD:
        if (f->continuations[continuation].stage) return fiber_return(s, frame, f->values[slot]);
        return rb_fiber_yield_values(s,base,argc,slot,0);
    default:
        return fiber_error(s, RB_CORE_RUNTIME_ERROR, "unknown fiber builtin");
    }
arity:
    return fiber_error(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
receiver:
    return fiber_error(s, RB_CORE_TYPE_ERROR, "Fiber required");
foreign:
    return fiber_error(s, RB_CORE_FIBER_ERROR, "cannot switch fibers across a synchronous native callback");
}

rb_step rb_fiber_complete(rb_state *s, rb_value value, rb_status status) {
    rb_fiber *child = s->current, *parent = child->resumer;
    rb_target none = {0, 0};
    uint32_t i, destination = child->resumer_destination;
    assert(child != s->main_fiber && !child->frame_count && !child->open_upvalues && parent);
    assert(parent->status == RB_FIBER_SUSPENDED && destination != RB_NO_INDEX &&
           destination == fiber_parked(parent, B_FIBER_RESUME));
    assert(status == RB_OK || status == RB_EXCEPTION || status == RB_OOM);
    if (status == RB_OOM) value = s->core[RB_CORE_OOM];
    if (child->flags & RB_FIBER_ENUMERATOR) rb_enumerator_complete(s,child,value,status);
    /* Publish before deleting any child's roots, including its last argument
     * window. An exception remains inspectable through the dead child as well. */
    if (status == RB_OK) rb_root_store(s, &parent->values[destination], value);
    else {
        rb_gc_store(s, &parent->h, &parent->exception, value);
        rb_root_store(s, &parent->transfer.value, value);
        parent->transfer.target = none; parent->transfer.kind = RB_X_RAISE;
        parent->transfer.origin_pc = 0;
    }
    rb_gc_store(s, &child->h, &child->exception, status == RB_OK ? RB_NIL : value);
    for (i = 0; i < child->value_count; ++i) child->values[i] = RB_NIL;
    child->value_count = child->cont_count = 0;
    child->entry_proc = RB_NIL;
    child->transfer.kind = RB_X_NONE; child->transfer.target = none; child->transfer.origin_pc = 0;
    child->transfer.value = RB_NIL;
    rb_request_clear(s);
    child->request.args_base = 0; child->request.destination = RB_NO_INDEX;
    child->request.call_flags = 0; child->request.caller = none;
    child->resumer = NULL; child->resumer_destination = RB_NO_INDEX;
    child->status = RB_FIBER_DEAD; parent->status = RB_FIBER_RUNNING;
    rb_stack_trim(s,child);
    rb_root_store(s, &s->pending_error, parent->exception);
    rb_publish(s, &parent->h); s->current = parent;
    return status == RB_OK ? RB_STEP_DISPATCH : RB_STEP_TRANSFER;
}
