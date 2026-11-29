#include "../src/rb_internal.h"
#include <stdio.h>

#define FI_CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); \
} } while (0)

#include "../tools/test_align.h"
typedef union fi_allocation { rb_test_alignment align; struct { size_t bytes; } data; } fi_allocation;
typedef struct fi_tracker {
    size_t bytes, calls, moves, fail_at;
    int persistent, no_positive, watch_switch;
    rb_fiber *parent, *child;
} fi_tracker;

static void *fi_allocate(void *context, void *old, size_t before, size_t after) {
    fi_tracker *t = context;
    fi_allocation *a = old ? (fi_allocation *)old-1 : NULL, *b;
    if (a) FI_CHECK(a->data.bytes == before);
    else FI_CHECK(!before);
    if (t->watch_switch) {
        FI_CHECK(t->parent->status == RB_FIBER_RUNNING);
        if (t->child) FI_CHECK(t->child->status == RB_FIBER_NEW || t->child->status == RB_FIBER_SUSPENDED);
    }
    if (!after) {
        if (a) { t->bytes -= before; memset(old, 0xa5, before); free(a); }
        return NULL;
    }
    FI_CHECK(!t->no_positive); ++t->calls;
    if (t->fail_at && (t->calls == t->fail_at || (t->persistent && t->calls > t->fail_at))) return NULL;
    FI_CHECK(after <= SIZE_MAX-sizeof(*b));
    b = malloc(sizeof(*b)+after); FI_CHECK(b);
    b->data.bytes = after; memset(b+1, 0xcd, after);
    if (a) {
        memcpy(b+1, old, before < after ? before : after);
        memset(old, 0xa5, before); free(a); ++t->moves;
    }
    t->bytes = t->bytes-before+after;
    return b+1;
}
static rb_state *fi_open(fi_tracker *t, rb_handle_scope *scope) {
    rb_config config = {fi_allocate, t, 32u*1024u*1024u};
    rb_state *s;
    FI_CHECK(rb_open(&config, &s) == RB_OK);
    FI_CHECK(s->gc.allocated_bytes == t->bytes);
    FI_CHECK(rb_scope_open(s, scope) == RB_OK);
    s->flags |= RB_STRESS;
    return s;
}
static void fi_idle(rb_state *s) {
    FI_CHECK(s->current == s->main_fiber && s->current->status == RB_FIBER_RUNNING);
    FI_CHECK(!s->api_depth && !s->current->frame_count && !s->current->value_count && !s->current->cont_count);
    FI_CHECK(!s->current->open_upvalues && !s->current->resumer);
    FI_CHECK(s->current->transfer.kind == RB_X_NONE && !s->current->request.argc);
}
static void fi_close(rb_state *s, fi_tracker *t, rb_handle_scope *scope) {
    FI_CHECK(s->gc.allocated_bytes == t->bytes);
    FI_CHECK(rb_scope_close(scope) == RB_OK);
    rb_close(s); FI_CHECK(!t->bytes);
}
static rb_value fi_value(rb_handle_scope *scope, rb_handle handle) {
    rb_value value;
    FI_CHECK(rb_handle_get(scope, handle, &value) == RB_OK);
    return value;
}
static rb_handle fi_root(rb_handle_scope *scope, rb_value value) {
    rb_handle handle;
    FI_CHECK(rb_handle_push(scope, value, &handle) == RB_OK);
    return handle;
}
static rb_handle fi_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle out;
    rb_status status = rb_eval(scope, source, strlen(source), binding, &out);
    if (status != RB_OK) {
        char message[160]; size_t length = 0;
        fprintf(stderr, "fiber fixture status %u: %s\n", (unsigned)status, source);
        if (rb_copy_string(scope, out, message, sizeof(message), &length) == RB_OK)
            fprintf(stderr, "%.*s\n", (int)length, message);
    }
    FI_CHECK(status == RB_OK);
    return out;
}
static rb_handle fi_call(rb_handle_scope *scope, rb_handle receiver, const char *method,
                          uint32_t argc, const rb_handle *arguments) {
    rb_handle out;
    rb_status status = rb_call(scope, receiver, method, argc, arguments, &out);
    if (status != RB_OK) fprintf(stderr, "fiber call %s returned status %u\n", method, (unsigned)status);
    FI_CHECK(status == RB_OK);
    return out;
}
static rb_fiber *fi_fiber(rb_handle_scope *scope, rb_handle handle) {
    rb_value value = fi_value(scope, handle);
    FI_CHECK(rb_type(value, RB_T_FIBER));
    return (rb_fiber *)rb_header_of(value);
}
static rb_handle fi_item(rb_handle_scope *scope, rb_handle handle, uint32_t index) {
    rb_value value = fi_value(scope, handle);
    rb_array *a;
    FI_CHECK(rb_type(value, RB_T_ARRAY)); a = (rb_array *)rb_header_of(value);
    FI_CHECK(index < a->length);
    return fi_root(scope, a->items[index]);
}
static void fi_number(rb_handle_scope *scope, rb_handle handle, int64_t expected) {
    int64_t number;
    FI_CHECK(rb_get_integer(scope, handle, &number) == RB_OK && number == expected);
}
static void fi_string(rb_handle_scope *scope, rb_handle handle, const char *expected) {
    char bytes[128]; size_t length;
    FI_CHECK(rb_copy_string(scope, handle, bytes, sizeof(bytes), &length) == RB_OK);
    FI_CHECK(length == strlen(expected) && !memcmp(bytes, expected, length));
}
static void fi_error(rb_handle_scope *scope, rb_handle handle, unsigned klass) {
    rb_value value = fi_value(scope, handle);
    FI_CHECK(rb_type(value, RB_T_EXCEPTION));
    FI_CHECK(rb_header_of(value)->klass == (rb_class *)rb_header_of(scope->state->core[klass]));
}
static void fi_dead(rb_fiber *f) {
    FI_CHECK(f->status == RB_FIBER_DEAD && !f->frame_count && !f->value_count && !f->cont_count);
    FI_CHECK(!f->resumer && !f->open_upvalues && f->resumer_destination == RB_NO_INDEX);
    FI_CHECK(f->entry_proc == RB_NIL && f->transfer.kind == RB_X_NONE && f->transfer.value == RB_NIL);
    FI_CHECK(f->request.receiver == RB_NIL && f->request.block == RB_NIL && !f->request.argc);
}
static void fi_collect(rb_state *s, fi_tracker *t) {
    size_t calls = t->calls;
    t->no_positive = 1; rb_collect(s); rb_collect(s); t->no_positive = 0;
    FI_CHECK(t->calls == calls);
}
static void fi_relocate(rb_state *s, rb_fiber *f, fi_tracker *t) {
    rb_fiber *saved = s->current;
    rb_status status;
    size_t moves = t->moves;
    rb_publish(s, &f->h); s->current = f;
    status = rb_stack_reserve(s, f->value_capacity+1, f->frame_capacity+1, f->cont_capacity+1);
    rb_publish(s, &saved->h); s->current = saved;
    FI_CHECK(status == RB_OK && t->moves == moves+3);
}
static int fi_live(rb_state *s, uintptr_t address) {
    rb_header *h;
    for (h = s->gc.objects; h; h = h->alloc_next) if ((uintptr_t)h == address) return 1;
    for (h = s->gc.unswept; h; h = h->alloc_next) if ((uintptr_t)h == address) return 1;
    return 0;
}

static void fi_values(void) {
    fi_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = fi_open(&t, &scope);
    rb_handle fiber, root, out, arguments[2]; rb_fiber *f;
    rb_class *klass = (rb_class *)rb_header_of(s->core[RB_CORE_FIBER]);
    FI_CHECK(klass->h.klass != (rb_class *)rb_header_of(s->core[RB_CORE_CLASS]));
    FI_CHECK(klass->h.klass->attached == s->core[RB_CORE_FIBER]);
    FI_CHECK(rb_lookup(klass->h.klass, rb_intern(s, "new", 3))->builtin_id == B_FIBER_NEW);
    root = fi_eval(&scope, "Fiber.current", NULL); FI_CHECK(fi_fiber(&scope, root) == s->main_fiber);
    out = fi_call(&scope, root, "alive?", 0, NULL); FI_CHECK(fi_value(&scope, out) == RB_TRUE);
    fiber = fi_eval(&scope, "factory=Fiber; factory.new { |a,b| first=Fiber.yield(a,b); "
                    "second=Fiber.yield(first); third=Fiber.yield(second); Fiber.yield(third); 'finished' }", NULL);
    f = fi_fiber(&scope, fiber);
    FI_CHECK(f->status == RB_FIBER_NEW && !f->frame_count && !f->value_count);
    out = fi_call(&scope, fiber, "alive?", 0, NULL); FI_CHECK(fi_value(&scope, out) == RB_TRUE);
    arguments[0] = fi_root(&scope, rb_fixnum(11)); arguments[1] = fi_root(&scope, rb_fixnum(22));
    out = fi_call(&scope, fiber, "resume", 2, arguments);
    fi_number(&scope, fi_item(&scope, out, 0), 11); fi_number(&scope, fi_item(&scope, out, 1), 22);
    FI_CHECK(f->status == RB_FIBER_SUSPENDED && !f->resumer);
    out = fi_call(&scope, fiber, "resume", 0, NULL); FI_CHECK(fi_value(&scope, out) == RB_NIL);
    arguments[0] = fi_eval(&scope, "'one value'", NULL);
    out = fi_call(&scope, fiber, "resume", 1, arguments);
    FI_CHECK(fi_value(&scope, out) == fi_value(&scope, arguments[0]));
    arguments[1] = fi_eval(&scope, "'second value'", NULL);
    out = fi_call(&scope, fiber, "resume", 2, arguments);
    fi_string(&scope, fi_item(&scope, out, 0), "one value");
    fi_string(&scope, fi_item(&scope, out, 1), "second value");
    fi_collect(s, &t);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_string(&scope, out, "finished");
    fi_dead(f); FI_CHECK(f->exception == RB_NIL);
    out = fi_call(&scope, fiber, "alive?", 0, NULL); FI_CHECK(fi_value(&scope, out) == RB_FALSE);
    FI_CHECK(rb_call(&scope, fiber, "resume", 0, NULL, &out) == RB_EXCEPTION);
    fi_error(&scope, out, RB_CORE_FIBER_ERROR);
    out = fi_eval(&scope, "f=Fiber.new { Fiber.yield; Fiber.yield(7); Fiber.yield(8,9); 10 }; "
                  "[f.resume,f.resume,f.resume,f.resume]", NULL);
    FI_CHECK(fi_value(&scope, fi_item(&scope, out, 0)) == RB_NIL);
    fi_number(&scope, fi_item(&scope, out, 1), 7);
    fi_number(&scope, fi_item(&scope, fi_item(&scope, out, 2), 0), 8);
    fi_number(&scope, fi_item(&scope, fi_item(&scope, out, 2), 1), 9);
    fi_number(&scope, fi_item(&scope, out, 3), 10);
    fiber = fi_eval(&scope, "Fiber.new { Fiber.yield(Fiber.current); Fiber.current }", NULL);
    out = fi_call(&scope, fiber, "resume", 0, NULL);
    FI_CHECK(fi_value(&scope, out) == fi_value(&scope, fiber));
    out = fi_call(&scope, fiber, "resume", 0, NULL);
    FI_CHECK(fi_value(&scope, out) == fi_value(&scope, fiber)); fi_dead(fi_fiber(&scope, fiber));
    fiber = fi_eval(&scope, "Fiber.new { |a,b| [a,b] }", NULL);
    out = fi_call(&scope, fiber, "resume", 0, NULL);
    FI_CHECK(fi_value(&scope, fi_item(&scope, out, 0)) == RB_NIL);
    FI_CHECK(fi_value(&scope, fi_item(&scope, out, 1)) == RB_NIL);
    fi_idle(s); fi_close(s, &t, &scope);
}

static void fi_errors_and_nesting(void) {
    static const struct { const char *source; unsigned error; } errors[] = {
        {"Fiber.yield(1)", RB_CORE_FIBER_ERROR}, {"Fiber.current.resume", RB_CORE_FIBER_ERROR},
        {"Fiber.new", RB_CORE_ARGUMENT_ERROR}, {"Fiber.new(1) { 0 }", RB_CORE_ARGUMENT_ERROR},
        {"Fiber.current(1)", RB_CORE_ARGUMENT_ERROR}, {"Fiber.current.alive?(1)", RB_CORE_ARGUMENT_ERROR}
    };
    static const char *const bad_children[] = {
        "Fiber.new { Fiber.current.resume }", "Fiber.new { break 7 }", "Fiber.new { return 8 }"
    };
    fi_tracker t = {0}, other_t = {0}; rb_handle_scope scope, other_scope;
    rb_state *s = fi_open(&t, &scope), *other;
    rb_handle fiber, inner, out, root; rb_fiber *f; size_t i;
    for (i = 0; i < sizeof(errors)/sizeof(*errors); ++i) {
        FI_CHECK(rb_eval(&scope, errors[i].source, strlen(errors[i].source), NULL, &out) == RB_EXCEPTION);
        fi_error(&scope, out, errors[i].error); fi_idle(s);
    }
    for (i = 0; i < sizeof(bad_children)/sizeof(*bad_children); ++i) {
        fiber = fi_eval(&scope, bad_children[i], NULL); f = fi_fiber(&scope, fiber);
        FI_CHECK(rb_call(&scope, fiber, "resume", 0, NULL, &out) == RB_EXCEPTION);
        fi_error(&scope, out, i ? RB_CORE_LOCAL_JUMP_ERROR : RB_CORE_FIBER_ERROR);
        FI_CHECK(f->exception == fi_value(&scope, out) && s->pending_error == f->exception);
        fi_dead(f); fi_idle(s);
    }
    root = fi_eval(&scope, "Fiber.current", NULL);
    fiber = fi_eval(&scope, "Fiber.new { |root| root.resume }", NULL);
    FI_CHECK(rb_call(&scope, fiber, "resume", 1, &root, &out) == RB_EXCEPTION);
    fi_error(&scope, out, RB_CORE_FIBER_ERROR); fi_dead(fi_fiber(&scope, fiber));
    fiber = fi_eval(&scope, "Fiber.new { outer=Fiber.current; inner=Fiber.new { outer.resume }; "
                    "Fiber.yield(inner); inner.resume }", NULL);
    inner = fi_call(&scope, fiber, "resume", 0, NULL);
    FI_CHECK(rb_call(&scope, fiber, "resume", 0, NULL, &out) == RB_EXCEPTION);
    fi_error(&scope, out, RB_CORE_FIBER_ERROR);
    fi_dead(fi_fiber(&scope, fiber)); fi_dead(fi_fiber(&scope, inner));
    FI_CHECK(fi_fiber(&scope, fiber)->exception == fi_fiber(&scope, inner)->exception);
    out = fi_eval(&scope, "outer=Fiber.new { inner=Fiber.new { |x| y=Fiber.yield(x+1); y+2 }; "
                  "a=inner.resume(10); b=Fiber.yield(a); inner.resume(b) }; [outer.resume,outer.resume(40)]", NULL);
    fi_number(&scope, fi_item(&scope, out, 0), 11); fi_number(&scope, fi_item(&scope, out, 1), 42);
    fiber = fi_eval(&scope, "Fiber.new { |a| answer=Fiber.yield(a); answer }", NULL);
    out = fi_call(&scope, fiber, "resume", 0, NULL); FI_CHECK(fi_value(&scope, out) == RB_NIL);
    inner = fi_eval(&scope, "Fiber.new { |other| other.resume(29) }", NULL);
    out = fi_call(&scope, inner, "resume", 1, &fiber); fi_number(&scope, out, 29);
    fi_dead(fi_fiber(&scope, fiber)); fi_dead(fi_fiber(&scope, inner));
    other = fi_open(&other_t, &other_scope);
    fiber = fi_eval(&other_scope, "Fiber.new { 1 }", NULL);
    FI_CHECK(rb_call(&scope, fiber, "resume", 0, NULL, &out) == RB_BAD_HANDLE);
    FI_CHECK(fi_fiber(&other_scope, fiber)->status == RB_FIBER_NEW);
    fi_idle(s); fi_idle(other); fi_close(other, &other_t, &other_scope); fi_close(s, &t, &scope);
}

static void fi_iterator_ensure(void) {
    fi_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = fi_open(&t, &scope);
    rb_handle tuple, fiber, binding, out; rb_fiber *f; unsigned i, each_frames = 0;
    static const int64_t sums[] = {1, 3, 6};
    tuple = fi_eval(&scope, "n=0; exits=0; ctx=binding; f=Fiber.new { begin; "
                    "[1,2,3].each { |x| n=n+x; Fiber.yield(n) }; ensure; exits=exits+1; end; n }; [f,ctx]", NULL);
    fiber = fi_item(&scope, tuple, 0); binding = fi_item(&scope, tuple, 1); f = fi_fiber(&scope, fiber);
    for (i = 0; i < 3; ++i) {
        uint32_t j, frames, conts;
        out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, sums[i]);
        FI_CHECK(f->status == RB_FIBER_SUSPENDED && f->frames[0].handler != RB_NO_INDEX);
        for (j = 0; j < f->frame_count; ++j)
            if (f->frames[j].method && f->frames[j].method->builtin_id == B_EACH) ++each_frames;
        frames = f->frame_count; conts = f->cont_count;
        fi_collect(s, &t); fi_relocate(s, f, &t); fi_relocate(s, s->main_fiber, &t);
        FI_CHECK(f->frame_count == frames && f->cont_count == conts);
        out = fi_eval(&scope, "exits", &binding); fi_number(&scope, out, 0);
    }
    FI_CHECK(each_frames == 3);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, 6); fi_dead(f);
    out = fi_eval(&scope, "exits", &binding); fi_number(&scope, out, 1);
    tuple = fi_eval(&scope, "exits=0; ctx=binding; f=Fiber.new { begin; [1,2].each { |x| "
                    "Fiber.yield(x); raise('each failure') }; ensure; exits=exits+1; end }; [f,ctx]", NULL);
    fiber = fi_item(&scope, tuple, 0); binding = fi_item(&scope, tuple, 1); f = fi_fiber(&scope, fiber);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, 1);
    out = fi_eval(&scope, "exits", &binding); fi_number(&scope, out, 0); fi_collect(s, &t);
    FI_CHECK(rb_call(&scope, fiber, "resume", 0, NULL, &out) == RB_EXCEPTION);
    fi_string(&scope, out, "each failure"); fi_dead(f); FI_CHECK(f->exception == fi_value(&scope, out));
    out = fi_eval(&scope, "exits", &binding); fi_number(&scope, out, 1);
    tuple = fi_eval(&scope, "exits=0; ctx=binding; f=Fiber.new { begin; raise('pending failure'); "
                    "ensure; Fiber.yield('ensure paused'); exits=exits+1; end }; [f,ctx]", NULL);
    fiber = fi_item(&scope, tuple, 0); binding = fi_item(&scope, tuple, 1); f = fi_fiber(&scope, fiber);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_string(&scope, out, "ensure paused");
    FI_CHECK(rb_type(f->exception, RB_T_EXCEPTION) && s->pending_error == RB_NIL);
    FI_CHECK(f->continuations[f->frames[0].unwind_base].pending.kind == RB_X_RAISE);
    out = fi_eval(&scope, "exits", &binding); fi_number(&scope, out, 0);
    fi_collect(s, &t); fi_relocate(s, f, &t);
    FI_CHECK(rb_call(&scope, fiber, "resume", 0, NULL, &out) == RB_EXCEPTION);
    fi_string(&scope, out, "pending failure"); fi_dead(f);
    out = fi_eval(&scope, "exits", &binding); fi_number(&scope, out, 1);
    fiber = fi_eval(&scope, "def fi_saved_return(); begin; return 'kept'; "
                    "ensure; Fiber.yield('paused return'); end; end; Fiber.new { fi_saved_return() }", NULL);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_string(&scope, out, "paused return");
    fi_collect(s, &t);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_string(&scope, out, "kept");
    {
        const char source[] = "f=Fiber.new { Fiber.yield(3); 4 }; begin; raise('outer failure'); "
                              "ensure; f.resume; f.resume; end";
        FI_CHECK(rb_eval(&scope, source, sizeof(source)-1, NULL, &out) == RB_EXCEPTION);
        fi_string(&scope, out, "outer failure");
    }
    fi_idle(s); fi_close(s, &t, &scope);
}

static void fi_shared_binding(void) {
    fi_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = fi_open(&t, &scope);
    rb_handle fiber, tuple, reader, writer, reflect, binding, argument, out;
    rb_fiber *f; rb_env *env; rb_upvalue *cell; uintptr_t address;
    fiber = fi_eval(&scope, "Fiber.new { n=1; reader=proc { n }; writer=proc { |x| n=x }; "
                    "reflect=proc { binding }; Fiber.yield([reader,writer,reflect]); "
                    "n=n+1; Fiber.yield(reader.call); n }", NULL);
    f = fi_fiber(&scope, fiber); address = (uintptr_t)f;
    tuple = fi_call(&scope, fiber, "resume", 0, NULL);
    reader = fi_item(&scope, tuple, 0); writer = fi_item(&scope, tuple, 1); reflect = fi_item(&scope, tuple, 2);
    env = ((rb_proc *)rb_header_of(fi_value(&scope, reader)))->env;
    FI_CHECK(env == ((rb_proc *)rb_header_of(fi_value(&scope, writer)))->env);
    cell = env->cells[0]; FI_CHECK(cell && cell->state == RB_UV_OPEN && cell->owner == f);
    rb_root_store(s, &s->roots[fiber.index].value, RB_NIL);
    fi_collect(s, &t); FI_CHECK(fi_live(s, address) && cell->owner == f);
    rb_root_store(s, &s->roots[fiber.index].value, rb_heap_value(f));
    fi_relocate(s, f, &t); fi_relocate(s, s->main_fiber, &t);
    argument = fi_root(&scope, rb_fixnum(40));
    out = fi_call(&scope, writer, "call", 1, &argument); fi_number(&scope, out, 40);
    FI_CHECK(cell->state == RB_UV_OPEN && f->values[cell->slot] == rb_fixnum(40));
    out = fi_call(&scope, reader, "call", 0, NULL); fi_number(&scope, out, 40);
    binding = fi_call(&scope, reflect, "call", 0, NULL);
    FI_CHECK(cell->state == RB_UV_CLOSED && !cell->owner && !f->open_upvalues);
    FI_CHECK(f->values[cell->slot] == RB_NIL && cell->closed == rb_fixnum(40));
    out = fi_eval(&scope, "n=70; added=9; added", &binding); fi_number(&scope, out, 9);
    out = fi_call(&scope, reader, "call", 0, NULL); fi_number(&scope, out, 70);
    argument = fi_root(&scope, rb_fixnum(80));
    out = fi_call(&scope, writer, "call", 1, &argument); fi_number(&scope, out, 80);
    fi_collect(s, &t); fi_relocate(s, f, &t);
    out = fi_eval(&scope, "n", &binding); fi_number(&scope, out, 80);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, 81);
    FI_CHECK(env->cells[0] == cell && cell->closed == rb_fixnum(81));
    fi_collect(s, &t);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, 81); fi_dead(f);
    rb_root_store(s, &s->roots[fiber.index].value, RB_NIL);
    fi_collect(s, &t); FI_CHECK(!fi_live(s, address));
    out = fi_call(&scope, reader, "call", 0, NULL); fi_number(&scope, out, 81);
    out = fi_eval(&scope, "added", &binding); fi_number(&scope, out, 9);
    fi_idle(s); fi_close(s, &t, &scope);
}

typedef struct fi_foreign { unsigned mode, calls; } fi_foreign;
static rb_status fi_foreign_call(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                 const rb_handle *arguments, rb_handle *out, void *context) {
    fi_foreign *c = context;
    rb_state *s = scope->state; rb_fiber *f = s->current;
    uint32_t frames = f->frame_count, values = f->value_count, conts = f->cont_count;
    rb_handle current;
    rb_status status;
    (void)receiver; ++c->calls; FI_CHECK(s->api_depth > 0);
    FI_CHECK(rb_eval(scope, "Fiber.current", 13, NULL, &current) == RB_OK);
    FI_CHECK(fi_fiber(scope, current) == f);
    if (!c->mode) {
        FI_CHECK(argc == 1);
        status = rb_call(scope, arguments[0], "resume", 0, NULL, out);
    } else status = rb_eval(scope, "Fiber.yield('blocked')", 22, NULL, out);
    FI_CHECK(status == RB_EXCEPTION); fi_error(scope, *out, RB_CORE_FIBER_ERROR);
    FI_CHECK(s->current == f && f->status == RB_FIBER_RUNNING);
    FI_CHECK(f->frame_count == frames && f->value_count == values && f->cont_count == conts);
    if (c->mode == 2) return rb_eval(scope, "17", 2, NULL, out);
    return status;
}
static void fi_foreign_boundaries(void) {
    fi_tracker t = {0}; fi_foreign c = {0}; rb_handle_scope scope;
    rb_state *s = fi_open(&t, &scope);
    rb_handle fiber, out, top = fi_root(&scope, s->core[RB_CORE_TOP_SELF]); rb_fiber *f;
    FI_CHECK(rb_define_native(s, "fi_foreign", fi_foreign_call, &c) == RB_OK);
    fiber = fi_eval(&scope, "Fiber.new { Fiber.yield(5); 6 }", NULL); f = fi_fiber(&scope, fiber);
    FI_CHECK(rb_call(&scope, top, "fi_foreign", 1, &fiber, &out) == RB_EXCEPTION);
    fi_error(&scope, out, RB_CORE_FIBER_ERROR); FI_CHECK(f->status == RB_FIBER_NEW && !f->frame_count);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, 5);
    FI_CHECK(rb_call(&scope, top, "fi_foreign", 1, &fiber, &out) == RB_EXCEPTION);
    FI_CHECK(f->status == RB_FIBER_SUSPENDED && !f->resumer);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, 6); fi_dead(f);
    c.mode = 1;
    fiber = fi_eval(&scope, "Fiber.new { fi_foreign(); 99 }", NULL); f = fi_fiber(&scope, fiber);
    FI_CHECK(rb_call(&scope, fiber, "resume", 0, NULL, &out) == RB_EXCEPTION);
    fi_error(&scope, out, RB_CORE_FIBER_ERROR); fi_dead(f);
    FI_CHECK(f->exception == fi_value(&scope, out));
    c.mode = 2;
    fiber = fi_eval(&scope, "Fiber.new { fi_foreign(); Fiber.yield(5); 6 }", NULL);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, 5);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, 6);
    FI_CHECK(c.calls == 4); fi_idle(s); fi_close(s, &t, &scope);
}

static void fi_replaceable(void) {
    fi_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = fi_open(&t, &scope);
    rb_class *klass = (rb_class *)rb_header_of(s->core[RB_CORE_FIBER]);
    rb_handle site, replacement, previous, fiber, out;
    rb_method *method; rb_code *code; uint64_t epoch;
    site = fi_eval(&scope, "proc { Fiber.current }", NULL);
    fiber = fi_eval(&scope, "Fiber.new { 1 }", NULL);
    out = fi_call(&scope, site, "call", 0, NULL); FI_CHECK(fi_fiber(&scope, out) == s->main_fiber);
    replacement = fi_eval(&scope, "proc { 42 }", NULL);
    code = ((rb_proc *)rb_header_of(fi_value(&scope, replacement)))->code;
    method = rb_lookup(klass->h.klass, rb_intern(s, "current", 7));
    previous = fi_root(&scope, rb_heap_value(method)); epoch = s->lookup_epoch;
    FI_CHECK(rb_define(s, klass->h.klass, rb_intern(s, "current", 7), code, 0) == RB_OK);
    FI_CHECK(s->lookup_epoch != epoch);
    fi_collect(s, &t);
    out = fi_call(&scope, site, "call", 0, NULL); fi_number(&scope, out, 42);
    FI_CHECK(((rb_method *)rb_header_of(fi_value(&scope, previous)))->builtin_id == B_FIBER_CURRENT);
    out = fi_eval(&scope, "class Fiber; def alive?(); 71; end; def resume(); 88; end; end", NULL);
    out = fi_call(&scope, fiber, "alive?", 0, NULL); fi_number(&scope, out, 71);
    out = fi_call(&scope, fiber, "resume", 0, NULL); fi_number(&scope, out, 88);
    FI_CHECK(fi_fiber(&scope, fiber)->status == RB_FIBER_NEW);
    FI_CHECK(rb_define(s, klass->h.klass, rb_intern(s, "new", 3), code, 0) == RB_OK);
    FI_CHECK(rb_define(s, klass->h.klass, rb_intern(s, "yield", 5), code, 0) == RB_OK);
    out = fi_eval(&scope, "Fiber.new", NULL); fi_number(&scope, out, 42);
    out = fi_eval(&scope, "Fiber.yield", NULL); fi_number(&scope, out, 42);
    fi_idle(s); fi_close(s, &t, &scope);
}

/* Isolate the allocation-bearing preparation from bytecode execution. The
 * failed invocation is discarded exactly as an outer protected unwind would;
 * the same child must subsequently run through the real public driver. */
static void fi_prepare_call(rb_handle_scope *scope, rb_value receiver, const char *method,
                            rb_value block, uint32_t argc, const rb_handle *arguments) {
    rb_state *s = scope->state; rb_fiber *f = s->current; uint32_t i;
    rb_value name = rb_intern(s, method, strlen(method));
    fi_idle(s); FI_CHECK(name != RB_UNDEF);
    FI_CHECK(rb_stack_reserve(s, argc, 0, 0) == RB_OK);
    for (i = 0; i < argc; ++i) rb_root_store(s, &f->values[i], fi_value(scope, arguments[i]));
    f->value_count = argc;
    rb_root_store(s, &f->request.receiver, receiver); rb_root_store(s, &f->request.selector, name);
    rb_root_store(s, &f->request.block, block); rb_root_store(s, &f->request.keywords, RB_UNDEF);
    f->request.args_base = 0; f->request.argc = argc; f->request.destination = RB_NO_INDEX;
    f->request.call_flags = 0;
    FI_CHECK(rb_start_call(s) == RB_OK && f->frame_count == 1);
}
static void fi_discard_call(rb_state *s) {
    rb_fiber *f = s->current; uint32_t i;
    FI_CHECK(f == s->main_fiber && f->frame_count == 1);
    rb_close_upvalues(s, 0);
    for (i = 0; i < f->value_count; ++i) rb_root_store(s, &f->values[i], RB_NIL);
    f->value_count = f->frame_count = f->cont_count = 0;
    f->transfer.kind = RB_X_NONE; rb_root_store(s, &f->transfer.value, RB_NIL);
    rb_gc_store(s, &f->h, &f->exception, RB_NIL); rb_root_store(s, &s->pending_error, RB_NIL);
    rb_request_clear(s);
}
static size_t fi_preparation_failures(void) {
    unsigned phase, persistent; size_t total = 0;
    for (phase = 0; phase < 3; ++phase) {
        size_t point, count = 0;
        for (persistent = 0; persistent < 2; ++persistent)
            for (point = persistent ? 1 : 0; !point || point <= count; ++point) {
                fi_tracker t = {0}; rb_handle_scope scope; rb_state *s = fi_open(&t, &scope);
                rb_handle fiber = {0}, proc = {0}, out, arguments[3]; rb_fiber *child = NULL, *parent = s->current;
                uint32_t frames = 0, values = 0, conts = 0; uint64_t invocation = 0;
                size_t before; rb_step step; unsigned i;
                arguments[0] = fi_eval(&scope, "'first argument'", NULL);
                arguments[1] = fi_eval(&scope, "'second argument'", NULL);
                arguments[2] = fi_eval(&scope, "'third argument'", NULL);
                if (!phase) {
                    proc = fi_eval(&scope, "proc { |x| x }", NULL);
                    fi_prepare_call(&scope, s->core[RB_CORE_FIBER], "new", fi_value(&scope, proc), 0, NULL);
                } else {
                    fiber = fi_eval(&scope, phase == 1 ?
                        "Fiber.new { |a,b,c| begin; [a,b,c]; ensure; 0; end }" :
                        "Fiber.new { |first| answer=Fiber.yield(first); answer }", NULL);
                    child = fi_fiber(&scope, fiber);
                    if (phase == 2) {
                        out = fi_call(&scope, fiber, "resume", 1, arguments); fi_string(&scope, out, "first argument");
                    }
                    frames = child->frame_count; values = child->value_count; conts = child->cont_count;
                    if (frames) invocation = child->frames[frames-1].invocation;
                    fi_prepare_call(&scope, fi_value(&scope, fiber), "resume", RB_NIL, 3, arguments);
                    if (phase == 1) while (s->root_count < s->root_capacity) (void)fi_root(&scope, RB_NIL);
                }
                before = t.calls;
                if (point) { t.fail_at = before+point; t.persistent = (int)persistent; }
                t.parent = parent; t.child = child; t.watch_switch = 1;
                step = rb_fiber_builtin(s, 0, phase ? B_FIBER_RESUME : B_FIBER_NEW);
                t.watch_switch = 0;
                if (!point) {
                    count = t.calls-before;
                    /* Initial entry prepares a parent handle and all three
                     * child vectors; noncapturing own ENV is deferred. */
                    FI_CHECK(count >= (phase == 1 ? 4u : (phase == 2 ? 2u : 1u)));
                    if (phase == 1) FI_CHECK(child->value_capacity && child->frame_capacity && child->cont_capacity);
                    FI_CHECK(step == (phase ? RB_STEP_SWITCH : RB_STEP_TRANSFER));
                    if (phase) {
                        FI_CHECK(s->current == child && child->status == RB_FIBER_RUNNING && child->resumer == parent);
                        FI_CHECK(parent->status == RB_FIBER_SUSPENDED);
                    } else FI_CHECK(parent->transfer.kind == RB_X_RETURN && rb_type(parent->transfer.value, RB_T_FIBER));
                } else {
                    FI_CHECK(step == RB_STEP_TRANSFER && s->current == parent && parent->status == RB_FIBER_RUNNING);
                    FI_CHECK(parent->transfer.kind == RB_X_RAISE && parent->transfer.value == s->core[RB_CORE_OOM]);
                    FI_CHECK(s->pending_error == s->core[RB_CORE_OOM] && !parent->continuations[0].stage);
                    if (phase) {
                        FI_CHECK(child->status == (unsigned)(phase == 1 ? RB_FIBER_NEW : RB_FIBER_SUSPENDED));
                        FI_CHECK(!child->resumer && child->frame_count == frames && child->value_count == values && child->cont_count == conts);
                        FI_CHECK(child->exception == RB_NIL && rb_type(child->entry_proc, RB_T_PROC));
                        if (frames) FI_CHECK(child->frames[frames-1].invocation == invocation);
                    }
                    s->gc.overflow = 1; fi_collect(s, &t);
                    t.fail_at = 0;
                    if (!phase) {
                        parent->transfer.kind = RB_X_NONE; rb_root_store(s, &parent->transfer.value, RB_NIL);
                        rb_root_store(s, &s->pending_error, RB_NIL);
                        FI_CHECK(rb_fiber_builtin(s, 0, B_FIBER_NEW) == RB_STEP_TRANSFER);
                        FI_CHECK(parent->transfer.kind == RB_X_RETURN);
                        fiber = fi_root(&scope, parent->transfer.value); child = fi_fiber(&scope, fiber);
                    }
                    fi_discard_call(s);
                    out = fi_call(&scope, fiber, "resume", phase ? 3 : 1, arguments);
                    if (!phase) fi_string(&scope, out, "first argument");
                    else for (i = 0; i < 3; ++i)
                        FI_CHECK(fi_value(&scope, fi_item(&scope, out, i)) == fi_value(&scope, arguments[i]));
                    fi_dead(child); fi_idle(s); ++total;
                }
                fi_close(s, &t, &scope);
            }
    }
    return total;
}

typedef struct fi_oom_context { fi_tracker *tracker; size_t calls; } fi_oom_context;
static rb_status fi_arm_oom(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                             const rb_handle *arguments, rb_handle *out, void *context) {
    fi_oom_context *c = context;
    (void)scope; (void)receiver; (void)argc; (void)arguments; (void)out;
    c->calls = c->tracker->calls; c->tracker->no_positive = 1;
    return RB_OOM;
}
static void fi_oom_completion(void) {
    fi_tracker t = {0}; fi_oom_context c = {&t, 0}; rb_handle_scope scope;
    rb_state *s = fi_open(&t, &scope);
    rb_handle tuple, fiber, binding, out; rb_fiber *f;
    FI_CHECK(rb_define_native(s, "fi_arm_oom", fi_arm_oom, &c) == RB_OK);
    tuple = fi_eval(&scope, "exits=0; ctx=binding; f=Fiber.new { begin; fi_arm_oom(); "
                    "ensure; exits=7; end }; [f,ctx]", NULL);
    fiber = fi_item(&scope, tuple, 0); binding = fi_item(&scope, tuple, 1); f = fi_fiber(&scope, fiber);
    FI_CHECK(rb_call(&scope, fiber, "resume", 0, NULL, &out) == RB_OOM);
    FI_CHECK(c.calls && t.calls == c.calls && f->exception == s->core[RB_CORE_OOM]);
    fi_dead(f); fi_error(&scope, out, RB_CORE_NO_MEMORY_ERROR); fi_idle(s);
    fi_collect(s, &t); FI_CHECK(t.calls == c.calls);
    t.no_positive = 0;
    out = fi_eval(&scope, "exits", &binding); fi_number(&scope, out, 7);
    fi_close(s, &t, &scope);
}

void rb_test_fiber(void) {
    size_t failures;
    fi_values(); fi_errors_and_nesting(); fi_iterator_ensure(); fi_shared_binding();
    fi_foreign_boundaries(); fi_replaceable(); failures = fi_preparation_failures(); fi_oom_completion();
    printf("stackless fibers, iterator suspension, Binding/GC relocation, native boundaries, and %zu failure points: passed\n", failures);
}
