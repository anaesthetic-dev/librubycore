#include "../src/rb_internal.h"
#include "../tools/test_align.h"
#include <stdio.h>

/* Hand-authored expectations from Ruby 3.4.1 Module#method_added documentation
 * and the G1 publication/reentry contract; no reference interpreter is run.
 * Singleton-class syntax is unavailable, so replacing Module#method_added
 * observes ordinary class owners, including Module's own hook definition.
 * A native guard supplies source to Binding#eval; recursive definitions and
 * hook invocations themselves run through ordinary indexed bytecode frames. */
static const char *mh_phase = "setup";
static size_t mh_fault;
#define MH_CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: method hook [%s, fault %zu]: %s\n", \
            __FILE__, __LINE__, mh_phase, mh_fault, #c); exit(1); \
} } while (0)

typedef union mh_allocation {
    rb_test_alignment alignment;
    struct { size_t bytes; } data;
} mh_allocation;
typedef struct mh_tracker {
    size_t bytes, blocks, attempts, denied, deny_at, moves[3];
    unsigned no_positive;
    rb_state *state;
} mh_tracker;

/* Allocate before freeing, so every resize moves; poison new and freed bytes.
 * Failure is persistent, while collection and frees must remain available. */
static void *mh_allocate(void *context, void *old, size_t before, size_t after) {
    mh_tracker *t = context;
    mh_allocation *a = old ? (mh_allocation *)old - 1 : NULL, *b;
    int vector = -1;
    MH_CHECK(a ? a->data.bytes == before : before == 0);
    if (!after) {
        if (a) {
            MH_CHECK(t->bytes >= before && t->blocks);
            t->bytes -= before; --t->blocks;
            memset(old, 0xa5, before); free(a);
        }
        return NULL;
    }
    MH_CHECK(!t->no_positive); ++t->attempts;
    if (t->deny_at && t->attempts >= t->deny_at) { ++t->denied; return NULL; }
    if (old && t->state) {
        rb_fiber *f = t->state->current;
        if (old == f->values) vector = 0;
        else if (old == f->frames) vector = 1;
        else if (old == f->continuations) vector = 2;
    }
    MH_CHECK(after <= SIZE_MAX - sizeof(*b));
    b = malloc(sizeof(*b) + after); MH_CHECK(b);
    b->data.bytes = after; memset(b + 1, 0xcd, after);
    if (a) {
        MH_CHECK((void *)(b + 1) != old);
        memcpy(b + 1, old, before < after ? before : after);
        memset(old, 0xa5, before); free(a);
    } else ++t->blocks;
    t->bytes = t->bytes - before + after;
    if (vector >= 0) ++t->moves[vector];
    return b + 1;
}
static rb_state *mh_open(mh_tracker *t, rb_handle_scope *scope) {
    rb_config config = {mh_allocate, t, 16u * 1024u * 1024u};
    rb_state *s;
    MH_CHECK(rb_open(&config, &s) == RB_OK);
    t->state = s; s->flags |= RB_STRESS;
    MH_CHECK(rb_scope_open(s, scope) == RB_OK);
    return s;
}
static void mh_idle(rb_handle_scope *scope, mh_tracker *t, uint32_t roots) {
    rb_state *s = scope->state;
    rb_fiber *f = s->current;
    MH_CHECK(f == s->main_fiber && s->api_depth == 0);
    MH_CHECK(!f->frame_count && !f->value_count && !f->cont_count && !f->open_upvalues);
    MH_CHECK(f->transfer.kind == RB_X_NONE && f->transfer.value == RB_NIL);
    MH_CHECK(f->request.receiver == RB_NIL && f->request.selector == RB_NIL && !f->request.argc);
    MH_CHECK(s->root_count == roots && s->scope_token == scope->token && s->scope_depth == scope->depth);
    MH_CHECK(s->handoff == RB_NIL && s->gc.allocated_bytes == t->bytes);
}
static void mh_collect(rb_state *s, mh_tracker *t) {
    size_t before = t->attempts;
    t->no_positive = 1; rb_collect(s); rb_collect(s); t->no_positive = 0;
    MH_CHECK(t->attempts == before && s->gc.allocated_bytes == t->bytes);
}
static void mh_close(mh_tracker *t, rb_handle_scope *scope) {
    rb_state *s = scope->state;
    mh_idle(scope, t, s->root_count);
    MH_CHECK(rb_scope_close(scope) == RB_OK);
    t->no_positive = 1; rb_close(s);
    MH_CHECK(!t->bytes && !t->blocks);
}
static rb_value mh_value(rb_handle_scope *scope, rb_handle h) {
    rb_value value;
    MH_CHECK(rb_handle_get(scope, h, &value) == RB_OK);
    return value;
}
static rb_handle mh_root(rb_handle_scope *scope, rb_value value) {
    rb_handle h;
    MH_CHECK(rb_handle_push(scope, value, &h) == RB_OK);
    return h;
}
static int mh_symbol(rb_state *s, rb_value value, const char *text) {
    uint32_t index;
    rb_name *name;
    if (!rb_is_symbol(value)) return 0;
    index = rb_symbol_index(value);
    MH_CHECK(index < s->symbol_count && s->symbols[index].name);
    MH_CHECK(s->symbols[index].generation == rb_symbol_generation(value));
    name = (rb_name *)s->symbols[index].name;
    return name->length == strlen(text) && !memcmp(name->bytes, text, name->length);
}
static rb_handle mh_eval(rb_handle_scope *scope, const char *text, const rb_handle *binding) {
    rb_handle result = {0};
    rb_status status = rb_eval(scope, text, strlen(text), binding, &result);
    if (status != RB_OK) {
        char message[160]; size_t length = 0;
        fprintf(stderr, "method hook source (%u): %s\n", (unsigned)status, text);
        if (result.state && rb_copy_string(scope, result, message, sizeof(message), &length) == RB_OK)
            fprintf(stderr, "method hook error: %.*s\n", (int)length, message);
    }
    MH_CHECK(status == RB_OK);
    return result;
}
static int64_t mh_integer(rb_handle_scope *scope, rb_handle h) {
    int64_t number;
    MH_CHECK(rb_get_integer(scope, h, &number) == RB_OK);
    return number;
}
static rb_class *mh_class(rb_state *s, const char *name) {
    rb_value symbol = rb_intern(s, name, strlen(name)), value;
    MH_CHECK(symbol != RB_UNDEF);
    value = rb_table_get(((rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]))->constants, symbol);
    MH_CHECK(rb_type(value, RB_T_CLASS));
    return (rb_class *)rb_header_of(value);
}
static rb_method *mh_method(rb_state *s, rb_class *owner, const char *name) {
    rb_value symbol = rb_intern(s, name, strlen(name)), value;
    MH_CHECK(symbol != RB_UNDEF);
    value = rb_table_get(owner->methods, symbol);
    MH_CHECK(rb_type(value, RB_T_METHOD));
    return (rb_method *)rb_header_of(value);
}
static void mh_exception(rb_handle_scope *scope, rb_handle h, unsigned klass, const char *message) {
    rb_value value = mh_value(scope, h);
    MH_CHECK(rb_type(value, RB_T_EXCEPTION));
    MH_CHECK(rb_header_of(value)->klass == (rb_class *)rb_header_of(scope->state->core[klass]));
    if (message) {
        char bytes[128]; size_t length;
        MH_CHECK(rb_copy_string(scope, h, bytes, sizeof(bytes), &length) == RB_OK);
        MH_CHECK(length == strlen(message) && !memcmp(bytes, message, length));
    }
}
static void mh_error(rb_handle_scope *scope, mh_tracker *t, const char *text, unsigned klass) {
    rb_handle result;
    uint32_t roots = scope->state->root_count;
    MH_CHECK(rb_eval(scope, text, strlen(text), NULL, &result) == RB_EXCEPTION);
    mh_exception(scope, result, klass, NULL);
    mh_idle(scope, t, roots + 1);
}

static void mh_default(void) {
    mh_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = mh_open(&t, &scope);
    rb_class *module = (rb_class *)rb_header_of(s->core[RB_CORE_MODULE]);
    rb_method *hook = mh_method(s, module, "method_added");
    rb_handle result;
    uint64_t epoch;
    mh_phase = "default registration / private dispatch";
    MH_CHECK(hook->owner == module && !hook->code && hook->builtin_id == B_METHOD_ADDED);
    MH_CHECK(hook->visibility == 1);
    MH_CHECK(rb_lookup((rb_class *)rb_header_of(s->core[RB_CORE_CLASS]), hook->selector) == hook);
    result = mh_eval(&scope, "class HookDefault; def value(); 17; end; end", NULL);
    MH_CHECK(mh_symbol(s, mh_value(&scope, result), "value"));
    result = mh_eval(&scope, "def hook_top(); 19; end", NULL);
    MH_CHECK(mh_symbol(s, mh_value(&scope, result), "hook_top"));
    MH_CHECK(mh_integer(&scope, mh_eval(&scope, "HookDefault.new.value+hook_top", NULL)) == 36);
    epoch = s->lookup_epoch;
    result = mh_eval(&scope, "class HookDefault; method_added(:value); end", NULL);
    MH_CHECK(mh_value(&scope, result) == RB_NIL);
    result = mh_eval(&scope, "class HookDefault; self.method_added(:value); end", NULL);
    MH_CHECK(mh_value(&scope, result) == RB_NIL && s->lookup_epoch == epoch);
    mh_error(&scope, &t, "HookDefault.method_added(:value)", RB_CORE_NO_METHOD_ERROR);
    mh_error(&scope, &t, "class HookDefault; copy=self; copy.method_added(:value); end", RB_CORE_NO_METHOD_ERROR);
    mh_error(&scope, &t, "class HookDefault; method_added; end", RB_CORE_ARGUMENT_ERROR);
    mh_error(&scope, &t, "class HookDefault; method_added(:value,:other); end", RB_CORE_ARGUMENT_ERROR);
    mh_collect(s, &t);
    MH_CHECK(mh_method(s, module, "method_added") == hook && hook->visibility == 1);
    mh_close(&t, &scope);
}

typedef struct mh_recursion {
    mh_tracker *tracker;
    rb_handle binding, instance, original, first;
    rb_class *owner;
    rb_method *hook;
    uint64_t epoch;
    unsigned active, issued, self_calls, enters, leaves, depth, reentries;
} mh_recursion;

/* Explicitly force all three owner vectors to move while bytecode, native,
 * eval, and ensure frames are live. No borrowed vector pointer survives. */
static void mh_relocate(rb_state *s, mh_tracker *t) {
    rb_fiber *f = s->current;
    size_t moves[3]; unsigned i;
    for (i = 0; i < 3; ++i) moves[i] = t->moves[i];
    MH_CHECK(rb_stack_reserve(s, f->value_capacity + 1, f->frame_capacity + 1,
                             f->cont_capacity + 1) == RB_OK);
    for (i = 0; i < 3; ++i) MH_CHECK(t->moves[i] == moves[i] + 1);
}
static rb_status mh_enter(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *context) {
    static const char *const names[] = {"value", "nested", "value"};
    mh_recursion *c = context;
    rb_state *s = scope->state;
    rb_fiber *f = s->current;
    rb_value name, installed;
    rb_method *method;
    rb_frame saved;
    rb_handle result;
    uint32_t index, i, hooks = 0, boundaries = 0;
    uint32_t frames = f->frame_count, values = f->value_count, conts = f->cont_count;
    uint32_t roots = s->root_count;
    unsigned event;
    MH_CHECK(argc == 1); name = mh_value(scope, args[0]);
    if (!c->active) {
        MH_CHECK(mh_symbol(s, name, "method_added") && mh_value(scope, receiver) == s->core[RB_CORE_MODULE]);
        ++c->self_calls; *out = receiver; return RB_OK;
    }
    event = c->enters++;
    MH_CHECK(event < 3 && mh_symbol(s, name, names[event]));
    MH_CHECK(mh_value(scope, receiver) == rb_heap_value(c->owner));
    installed = rb_table_get(c->owner->methods, name);
    MH_CHECK(rb_type(installed, RB_T_METHOD)); method = (rb_method *)rb_header_of(installed);
    MH_CHECK(method->owner == c->owner && method->selector == name && method->code && method->visibility == 0);
    MH_CHECK(s->lookup_epoch > c->epoch); c->epoch = s->lookup_epoch;
    if (!event) {
        MH_CHECK(installed != mh_value(scope, c->original));
        rb_root_store(s, &s->roots[c->first.index].value, installed);
    } else if (event == 2) MH_CHECK(installed != mh_value(scope, c->first));
    index = f->frames[frames - 1].previous; MH_CHECK(index < frames);
    saved = f->frames[index];
    MH_CHECK(saved.method == c->hook && saved.code == c->hook->code && saved.argc == 1);
    MH_CHECK((saved.flags & RB_F_BYTECODE) && !(saved.flags & (RB_F_BUILTIN | RB_F_API_BOUNDARY)));
    MH_CHECK(saved.self == rb_heap_value(c->owner) && rb_local_get(s, index, 0) == name);
    MH_CHECK(saved.block == RB_NIL && saved.keywords == RB_UNDEF && saved.handler != RB_NO_INDEX);
    for (i = 0; i < frames; ++i) {
        if (f->frames[i].method == c->hook) ++hooks;
        if (f->frames[i].flags & RB_F_API_BOUNDARY) ++boundaries;
    }
    ++c->depth;
    /* The sole foreign activation is this observer, even at recursive depth. */
    MH_CHECK(hooks == c->depth && c->depth == (event ? 2u : 1u));
    MH_CHECK(s->api_depth == 1 && boundaries == 1);
    mh_collect(s, c->tracker); mh_relocate(s, c->tracker);
    MH_CHECK(rb_call(scope, c->instance, "through", 0, NULL, &result) == RB_OK);
    MH_CHECK(mh_integer(scope, result) == (event == 2 ? 71 : 29));
    mh_collect(s, c->tracker);
    MH_CHECK(f == s->current && f->frame_count == frames && f->value_count == values && f->cont_count == conts);
    MH_CHECK(f->frames[index].invocation == saved.invocation && f->frames[index].pc == saved.pc);
    MH_CHECK(f->frames[index].method == saved.method && f->frames[index].code == saved.code);
    MH_CHECK(f->frames[index].self == saved.self && rb_local_get(s, index, 0) == name);
    MH_CHECK(rb_table_get(c->owner->methods, name) == installed && s->lookup_epoch == c->epoch);
    MH_CHECK(s->root_count == roots + 1 && s->scope_token == scope->token && s->scope_depth == scope->depth);
    MH_CHECK(s->api_depth == 1 && f->transfer.kind == RB_X_NONE);
    ++c->reentries; *out = receiver; return RB_OK;
}
static rb_status mh_binding(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *context) {
    mh_recursion *c = context;
    (void)scope; (void)receiver; (void)args; MH_CHECK(argc == 0);
    *out = c->binding; return RB_OK;
}
static rb_status mh_source(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *context) {
    mh_recursion *c = context;
    const char *text = "nil";
    rb_value source;
    (void)receiver; MH_CHECK(argc == 1);
    if (c->active && !c->issued) {
        MH_CHECK(c->depth == 1 && mh_symbol(scope->state, mh_value(scope, args[0]), "value"));
        c->issued = 1;
        text = "def nested(); 43; end; def value(); 71; end";
    }
    source = rb_string_new(scope->state, text, strlen(text));
    return source == RB_UNDEF ? RB_OOM : rb_handle_push(scope, source, out);
}
static rb_status mh_leave(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *context) {
    static const char *const names[] = {"nested", "value", "value"};
    mh_recursion *c = context;
    (void)receiver; MH_CHECK(argc == 1);
    if (c->active) {
        MH_CHECK(c->leaves < 3 && mh_symbol(scope->state, mh_value(scope, args[0]), names[c->leaves]));
        MH_CHECK(c->depth == (c->leaves == 2 ? 1u : 2u));
        MH_CHECK(scope->state->lookup_epoch == c->epoch);
        ++c->leaves; --c->depth;
    }
    *out = args[0]; return RB_OK;
}
static void mh_recursive_source(void) {
    static const char hook_source[] =
        "class Module; private; def method_added(name); begin; "
        "method_hook_enter(name); method_hook_binding.eval(method_hook_source(name)); "
        "method_hook_leave(name); ['ignored hook result',name]; ensure; name; end; end; end";
    mh_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = mh_open(&t, &scope);
    mh_recursion c = {0};
    rb_handle result;
    rb_method *through, *original, *first;
    uint32_t roots;
    mh_phase = "recursive source hook / moving native reentry";
    c.tracker = &t;
    c.binding = mh_eval(&scope, "class HookOwner; def value(); 17; end; def through(); value; end; binding; end", NULL);
    c.instance = mh_eval(&scope, "HookOwner.new", NULL); c.owner = mh_class(s, "HookOwner");
    original = mh_method(s, c.owner, "value"); through = mh_method(s, c.owner, "through");
    c.original = mh_root(&scope, rb_heap_value(original)); c.first = mh_root(&scope, RB_NIL);
    MH_CHECK(rb_call(&scope, c.instance, "through", 0, NULL, &result) == RB_OK && mh_integer(&scope, result) == 17);
    MH_CHECK(rb_define_native(s, "method_hook_enter", mh_enter, &c) == RB_OK);
    MH_CHECK(rb_define_native(s, "method_hook_binding", mh_binding, &c) == RB_OK);
    MH_CHECK(rb_define_native(s, "method_hook_source", mh_source, &c) == RB_OK);
    MH_CHECK(rb_define_native(s, "method_hook_leave", mh_leave, &c) == RB_OK);
    result = mh_eval(&scope, hook_source, NULL);
    MH_CHECK(c.self_calls == 1 && mh_symbol(s, mh_value(&scope, result), "method_added"));
    c.hook = mh_method(s, (rb_class *)rb_header_of(s->core[RB_CORE_MODULE]), "method_added");
    MH_CHECK(c.hook->code && c.hook->visibility == 1 && c.hook->code->unwind_reserve);
    mh_error(&scope, &t, "HookOwner.method_added(:value)", RB_CORE_NO_METHOD_ERROR);
    c.active = 1; c.epoch = s->lookup_epoch; roots = s->root_count;
    result = mh_eval(&scope, "begin; def value(); 29; end; ensure; 0; end", &c.binding);
    MH_CHECK(mh_symbol(s, mh_value(&scope, result), "value"));
    mh_idle(&scope, &t, roots + 1);
    MH_CHECK(c.issued == 1 && c.enters == 3 && c.leaves == 3 && !c.depth && c.reentries == 3);
    MH_CHECK(s->lookup_epoch == c.epoch && mh_method(s, c.owner, "through") == through);
    MH_CHECK(rb_call(&scope, c.instance, "through", 0, NULL, &result) == RB_OK && mh_integer(&scope, result) == 71);
    MH_CHECK(rb_call(&scope, c.instance, "nested", 0, NULL, &result) == RB_OK && mh_integer(&scope, result) == 43);
    mh_collect(s, &t);
    first = (rb_method *)rb_header_of(mh_value(&scope, c.first));
    MH_CHECK(first != original && first != mh_method(s, c.owner, "value"));
    MH_CHECK(first->owner == c.owner && first->code && first->visibility == 0);
    MH_CHECK(mh_value(&scope, c.original) == rb_heap_value(original) && original->code && original->visibility == 0);
    MH_CHECK(s->collections && t.moves[0] >= 3 && t.moves[1] >= 3 && t.moves[2] >= 3);
    mh_close(&t, &scope);
}

typedef struct mh_raising {
    mh_tracker *tracker;
    rb_class *owner;
    rb_handle escaped, installed;
    uint64_t epoch;
    unsigned active, enters, afters, ensures, captured;
} mh_raising;
static rb_status mh_escape(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *context) {
    mh_raising *c = context;
    rb_value value;
    rb_proc *p;
    (void)receiver; MH_CHECK(argc == 1); value = mh_value(scope, args[0]);
    MH_CHECK(rb_type(value, RB_T_PROC)); p = (rb_proc *)rb_header_of(value);
    MH_CHECK(p->env->nlocal == 1 && p->env->cells[0]->state == RB_UV_OPEN);
    MH_CHECK(p->env->cells[0]->owner == scope->state->current);
    rb_root_store(scope->state, &scope->state->roots[c->escaped.index].value, value);
    ++c->captured; *out = args[0]; return RB_OK;
}
static rb_status mh_raise_source(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                 const rb_handle *args, rb_handle *out, void *context) {
    mh_raising *c = context;
    const char *text = c->active ? "raise('method hook boom')" : "nil";
    rb_value value;
    (void)receiver; (void)args; MH_CHECK(argc == 0);
    value = rb_string_new(scope->state, text, strlen(text));
    return value == RB_UNDEF ? RB_OOM : rb_handle_push(scope, value, out);
}
static rb_status mh_raise_probe(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *context) {
    mh_raising *c = context;
    rb_state *s = scope->state;
    rb_fiber *f = s->current;
    int64_t stage;
    MH_CHECK(argc == 2); stage = mh_integer(scope, args[0]);
    if (c->active) {
        rb_value name = mh_value(scope, args[1]);
        MH_CHECK(mh_symbol(s, name, "committed") && mh_value(scope, receiver) == rb_heap_value(c->owner));
        if (stage == 0) {
            rb_value method = rb_table_get(c->owner->methods, name);
            MH_CHECK(rb_type(method, RB_T_METHOD) && ((rb_method *)rb_header_of(method))->code);
            MH_CHECK(((rb_method *)rb_header_of(method))->owner == c->owner && s->lookup_epoch > c->epoch);
            c->epoch = s->lookup_epoch;
            rb_root_store(s, &s->roots[c->installed.index].value, method); ++c->enters;
        } else if (stage == 1) ++c->afters;
        else {
            uint32_t hook = f->frames[f->frame_count - 1].previous;
            uint32_t continuation = f->frames[hook].unwind_base;
            uint32_t frames = f->frame_count, values = f->value_count, conts = f->cont_count;
            uint64_t invocation = f->frames[hook].invocation;
            rb_value error = f->continuations[continuation].pending.value;
            rb_handle result;
            MH_CHECK(stage == 2 && f->continuations[continuation].pending.kind == RB_X_RAISE);
            MH_CHECK(rb_type(error, RB_T_EXCEPTION) && f->transfer.kind == RB_X_NONE);
            mh_relocate(s, c->tracker);
            MH_CHECK(rb_call(scope, c->escaped, "call", 0, NULL, &result) == RB_OK);
            MH_CHECK(mh_integer(scope, result) == 0 && s->pending_error == RB_NIL);
            mh_collect(s, c->tracker);
            MH_CHECK(f == s->current && f->frame_count == frames && f->value_count == values && f->cont_count == conts);
            MH_CHECK(f->frames[hook].invocation == invocation && f->continuations[continuation].pending.value == error);
            MH_CHECK(f->continuations[continuation].pending.kind == RB_X_RAISE && s->lookup_epoch == c->epoch);
            ++c->ensures;
        }
    }
    *out = receiver; return RB_OK;
}
static void mh_raises_committed(void) {
    static const char hook_source[] =
        "class Module; private; def method_added(name); begin; method_hook_raise_probe(0,name); "
        "eval(method_hook_raise_source()); method_hook_raise_probe(1,name); "
        "ensure; method_hook_raise_probe(2,name); end; end; end";
    static const char source[] =
        "class HookRaise; n=0; method_hook_escape(proc { n }); begin; "
        "def committed(); 59; end; n=100; ensure; n=n+1; end; end";
    mh_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = mh_open(&t, &scope);
    mh_raising c = {0}; rb_handle result, error;
    rb_proc *p; uint32_t roots;
    mh_phase = "raising hook / committed entry / saved ensure transfer";
    c.tracker = &t; c.escaped = mh_root(&scope, RB_NIL); c.installed = mh_root(&scope, RB_NIL);
    mh_eval(&scope, "class HookRaise; end", NULL); c.owner = mh_class(s, "HookRaise");
    MH_CHECK(rb_define_native(s, "method_hook_escape", mh_escape, &c) == RB_OK);
    MH_CHECK(rb_define_native(s, "method_hook_raise_source", mh_raise_source, &c) == RB_OK);
    MH_CHECK(rb_define_native(s, "method_hook_raise_probe", mh_raise_probe, &c) == RB_OK);
    mh_eval(&scope, hook_source, NULL);
    c.active = 1; c.epoch = s->lookup_epoch; roots = s->root_count;
    MH_CHECK(rb_eval(&scope, source, sizeof(source) - 1, NULL, &error) == RB_EXCEPTION);
    mh_exception(&scope, error, RB_CORE_RUNTIME_ERROR, "method hook boom");
    mh_idle(&scope, &t, roots + 1);
    MH_CHECK(c.enters == 1 && !c.afters && c.ensures == 1 && c.captured == 1);
    MH_CHECK(s->lookup_epoch == c.epoch);
    MH_CHECK(rb_heap_value(mh_method(s, c.owner, "committed")) == mh_value(&scope, c.installed));
    p = (rb_proc *)rb_header_of(mh_value(&scope, c.escaped));
    MH_CHECK(p->env->cells[0]->state == RB_UV_CLOSED && !p->env->cells[0]->owner && !p->env->cells[0]->open_next);
    MH_CHECK(p->env->cells[0]->closed == rb_fixnum(1));
    mh_collect(s, &t);
    MH_CHECK(rb_call(&scope, c.escaped, "call", 0, NULL, &result) == RB_OK && mh_integer(&scope, result) == 1);
    MH_CHECK(mh_integer(&scope, mh_eval(&scope, "HookRaise.new.committed", NULL)) == 59);
    c.active = 0;
    result = mh_eval(&scope, "class HookRaise; def recovered(); 61; end; end", NULL);
    MH_CHECK(mh_symbol(s, mh_value(&scope, result), "recovered"));
    MH_CHECK(mh_integer(&scope, mh_eval(&scope, "HookRaise.new.recovered", NULL)) == 61);
    mh_collect(s, &t); mh_exception(&scope, error, RB_CORE_RUNTIME_ERROR, "method hook boom");
    mh_close(&t, &scope);
}

static rb_upvalue *mh_cell(rb_state *s, rb_binding *binding, const char *name) {
    rb_env *env; uint32_t i;
    for (env = binding->env; env; env = env->outer)
        for (i = 0; i < env->nlocal; ++i) if (mh_symbol(s, env->code->local_names[i], name)) {
            MH_CHECK(env->cells && env->cells[i] && env->cells[i]->state == RB_UV_CLOSED);
            return env->cells[i];
        }
    MH_CHECK(0); return NULL;
}

enum mh_limit_kind {
    MH_LIMIT_DEFAULT, MH_LIMIT_SOURCE, MH_LIMIT_SCOPE, MH_LIMIT_HANDLE,
    MH_LIMIT_PROC, MH_LIMIT_EVAL, MH_LIMIT_YIELD, MH_LIMIT_EACH, MH_LIMIT_COUNT
};
typedef struct mh_limit_context {
    mh_tracker *tracker;
    rb_class *owner;
    rb_value name, previous;
    rb_handle original, getter;
    uint64_t epoch, armed_epoch, saved_identity, saved_scope, saved_handle;
    unsigned kind, active, before_calls, hook_calls, captures, armed;
} mh_limit_context;

static rb_upvalue *mh_hook_cell(rb_state *s, rb_proc *p) {
    uint32_t i;
    for (i = 0; i < p->env->nlocal; ++i)
        if (mh_symbol(s, p->env->code->local_names[i], "hook_done")) {
            MH_CHECK(p->env->cells && p->env->cells[i]);
            return p->env->cells[i];
        }
    MH_CHECK(0); return NULL;
}
static rb_status mh_limit_save(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                               const rb_handle *args, rb_handle *out, void *context) {
    mh_limit_context *c = context;
    (void)receiver; MH_CHECK(argc == 1);
    if (c->active) {
        rb_value value = mh_value(scope, args[0]);
        rb_upvalue *cell;
        MH_CHECK(c->kind >= MH_LIMIT_PROC && rb_type(value, RB_T_PROC));
        cell = mh_hook_cell(scope->state, (rb_proc *)rb_header_of(value));
        MH_CHECK(cell->state == RB_UV_OPEN && cell->owner == scope->state->current);
        rb_root_store(scope->state, &scope->state->roots[c->getter.index].value, value);
        ++c->captures;
    }
    *out = args[0]; return RB_OK;
}
static rb_status mh_limit_arm(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *context) {
    mh_limit_context *c = context;
    rb_state *s = scope->state;
    rb_fiber *f = s->current;
    int64_t location;
    uint32_t i, pending = 0;
    rb_value error = s->pending_error;
    MH_CHECK(argc == 1); location = mh_integer(scope, args[0]);
    *out = receiver;
    if (!c->active) return RB_OK;
    MH_CHECK(rb_type(error, RB_T_EXCEPTION));
    MH_CHECK(rb_header_of(error)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_RUNTIME_ERROR]));
    MH_CHECK(f->transfer.kind == RB_X_NONE);
    for (i = 0; i < f->cont_count; ++i)
        if (f->continuations[i].pending.kind == RB_X_RAISE && f->continuations[i].pending.value == error)
            ++pending;
    MH_CHECK(pending != 0);
    if (!location) {
        MH_CHECK(rb_table_get(c->owner->methods, c->name) == c->previous && s->lookup_epoch == c->epoch);
        rb_root_store(s, &s->roots[c->original.index].value, error); ++c->before_calls;
    } else {
        rb_value installed = rb_table_get(c->owner->methods, c->name);
        MH_CHECK(location == 1 && c->kind >= MH_LIMIT_PROC && c->captures == 1);
        MH_CHECK(rb_type(installed, RB_T_METHOD) && installed != c->previous);
        MH_CHECK(((rb_method *)rb_header_of(installed))->owner == c->owner && s->lookup_epoch > c->epoch);
        MH_CHECK(error == mh_value(scope, c->original)); ++c->hook_calls;
    }
    if ((c->kind >= MH_LIMIT_PROC) != (location == 1)) return RB_OK;
    MH_CHECK(!c->armed); ++c->armed; c->armed_epoch = s->lookup_epoch;
    mh_collect(s, c->tracker); mh_relocate(s, c->tracker);
    c->saved_identity = s->next_identity;
    c->saved_scope = s->next_scope_token;
    c->saved_handle = s->next_handle_serial;
    if (c->kind == MH_LIMIT_SCOPE) s->next_scope_token = UINT64_MAX;
    else if (c->kind == MH_LIMIT_HANDLE) s->next_handle_serial = UINT64_MAX;
    else {
        /* Proc#call, eval, and each get their builtin invocation, then fail
         * inside the builtin's direct rb_push_proc/rb_push_code operation.
         * Direct yield and the method_added dispatch get no further identity. */
        unsigned allowance = c->kind == MH_LIMIT_PROC || c->kind == MH_LIMIT_EVAL || c->kind == MH_LIMIT_EACH;
        s->next_identity = UINT64_MAX - allowance;
    }
    /* Return an existing handle: no API scope/handle creation after injection. */
    return RB_OK;
}

/* Synthetic serial exhaustion is distinct from the allocator-failure sweep.
 * Restore only the injected counter after the protected evaluation has unwound.
 * Its result slot predates injection; no live scope/handle is renumbered. */
static void mh_limit_trial(unsigned kind, unsigned replace) {
    static const char *const labels[] = {
        "default hook invocation identity", "source hook invocation identity",
        "method installation scope serial", "method installation handle serial",
        "source hook Proc#call body identity", "source hook eval body identity",
        "source hook direct yield identity", "source hook each block identity"
    };
    static const char *const operations[] = {
        "method_hook_limit_arm(1); work.call",
        "method_hook_limit_arm(1); eval('99')",
        "limit_yield { 99 }",
        "method_hook_limit_arm(1); [1].each { 99 }"
    };
    static const char source[] =
        "begin; begin; raise('original'); ensure; entered=1; begin; "
        "method_hook_limit_arm(0); def committed(); 67; end; after=1; "
        "ensure; inner=1; end; end; ensure; outer=1; end";
    mh_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = mh_open(&t, &scope);
    mh_limit_context c = {0};
    rb_handle context, error, result, old_root;
    rb_binding *binding;
    rb_table *table;
    rb_code *old_code = NULL;
    rb_value installed, original;
    rb_status status;
    uint64_t mutation, failed_epoch;
    uint32_t roots;
    unsigned committed = kind != MH_LIMIT_SCOPE && kind != MH_LIMIT_HANDLE;
    MH_CHECK(kind < MH_LIMIT_COUNT && replace < 2);
    mh_phase = labels[kind]; mh_fault = 0;
    c.tracker = &t; c.kind = kind;
    c.original = mh_root(&scope, RB_NIL); c.getter = mh_root(&scope, RB_NIL);
    MH_CHECK(rb_define_native(s, "method_hook_limit_arm", mh_limit_arm, &c) == RB_OK);
    MH_CHECK(rb_define_native(s, "method_hook_limit_save", mh_limit_save, &c) == RB_OK);
    if (kind == MH_LIMIT_SOURCE)
        mh_eval(&scope, "class Module; private; def method_added(name); [name,'ignored']; end; end", NULL);
    else if (kind >= MH_LIMIT_PROC) {
        char hook[1024];
        int length = snprintf(hook, sizeof(hook),
            "class Module; private; %s def method_added(name); hook_done=0; "
            "method_hook_limit_save(proc { hook_done }); %s begin; %s; "
            "ensure; hook_done=1; end; end; end",
            kind == MH_LIMIT_YIELD ? "def limit_yield(); method_hook_limit_arm(1); yield; end;" : "",
            kind == MH_LIMIT_PROC ? "work=proc { 99 };" : "", operations[kind - MH_LIMIT_PROC]);
        MH_CHECK(length > 0 && (size_t)length < sizeof(hook));
        mh_eval(&scope, hook, NULL);
    }
    context = mh_eval(&scope, "class HookLimit; entered=0; inner=0; outer=0; after=0; binding; end", NULL);
    binding = (rb_binding *)rb_header_of(mh_value(&scope, context)); c.owner = mh_class(s, "HookLimit");
    if (replace) mh_eval(&scope, "def committed(); 17; end", &context);
    c.name = rb_intern(s, "committed", 9); MH_CHECK(c.name != RB_UNDEF); (void)mh_root(&scope, c.name);
    c.previous = rb_table_get(c.owner->methods, c.name);
    old_root = mh_root(&scope, c.previous == RB_UNDEF ? RB_NIL : c.previous);
    if (replace) {
        MH_CHECK(rb_type(c.previous, RB_T_METHOD)); old_code = ((rb_method *)rb_header_of(c.previous))->code;
    } else MH_CHECK(c.previous == RB_UNDEF);
    table = c.owner->methods; mutation = table ? table->mutation : 0;
    c.active = 1; c.epoch = s->lookup_epoch; roots = s->root_count;
    status = rb_eval(&scope, source, sizeof(source) - 1, &context, &error);
    MH_CHECK(c.armed == 1 && c.before_calls == 1);
    if (kind == MH_LIMIT_SCOPE) {
        MH_CHECK(s->next_scope_token == UINT64_MAX); s->next_scope_token = c.saved_scope;
    } else if (kind == MH_LIMIT_HANDLE) {
        MH_CHECK(s->next_handle_serial == UINT64_MAX); s->next_handle_serial = c.saved_handle;
    } else {
        MH_CHECK(s->next_identity == UINT64_MAX); s->next_identity = c.saved_identity;
    }
    c.active = 0;
    MH_CHECK(status == RB_EXCEPTION); mh_idle(&scope, &t, roots + 1);
    original = mh_value(&scope, c.original);
    if (mh_value(&scope, error) == original)
        fprintf(stderr, "method hook resource limit (%s, %s) incorrectly preserved RuntimeError('original')\n",
                labels[kind], replace ? "replacement" : "new entry");
    mh_exception(&scope, error, RB_CORE_RANGE_ERROR, NULL);
    MH_CHECK(mh_value(&scope, error) != original && s->pending_error == mh_value(&scope, error));
    mh_exception(&scope, c.original, RB_CORE_RUNTIME_ERROR, "original");
    MH_CHECK(mh_cell(s, binding, "entered")->closed == rb_fixnum(1));
    MH_CHECK(mh_cell(s, binding, "inner")->closed == rb_fixnum(1) && mh_cell(s, binding, "outer")->closed == rb_fixnum(1));
    MH_CHECK(mh_cell(s, binding, "after")->closed == rb_fixnum(0));
    installed = rb_table_get(c.owner->methods, c.name); failed_epoch = s->lookup_epoch;
    if (committed) {
        MH_CHECK(rb_type(installed, RB_T_METHOD) && installed != c.previous);
        MH_CHECK(((rb_method *)rb_header_of(installed))->owner == c.owner && ((rb_method *)rb_header_of(installed))->code);
        MH_CHECK(failed_epoch > c.epoch);
    } else {
        MH_CHECK(installed == c.previous && failed_epoch == c.epoch && c.owner->methods == table);
        MH_CHECK(!table || table->mutation == mutation);
    }
    if (kind >= MH_LIMIT_PROC) {
        rb_value getter = mh_value(&scope, c.getter);
        rb_upvalue *cell;
        MH_CHECK(c.hook_calls == 1 && c.captures == 1 && failed_epoch == c.armed_epoch);
        MH_CHECK(rb_type(getter, RB_T_PROC)); cell = mh_hook_cell(s, (rb_proc *)rb_header_of(getter));
        MH_CHECK(cell->state == RB_UV_CLOSED && !cell->owner && !cell->open_next && cell->closed == rb_fixnum(1));
        MH_CHECK(rb_call(&scope, c.getter, "call", 0, NULL, &result) == RB_OK && mh_integer(&scope, result) == 1);
    } else MH_CHECK(!c.hook_calls && !c.captures && mh_value(&scope, c.getter) == RB_NIL);
    mh_collect(s, &t);
    if (replace) {
        MH_CHECK(mh_value(&scope, old_root) == c.previous && ((rb_method *)rb_header_of(c.previous))->code == old_code);
        MH_CHECK(((rb_method *)rb_header_of(c.previous))->visibility == 0);
    }
    if (installed != RB_UNDEF)
        MH_CHECK(mh_integer(&scope, mh_eval(&scope, "HookLimit.new.committed", NULL)) == (committed ? 67 : 17));
    result = mh_eval(&scope, "def committed(); 79; end", &context);
    MH_CHECK(mh_symbol(s, mh_value(&scope, result), "committed") && s->lookup_epoch > failed_epoch);
    MH_CHECK(mh_integer(&scope, mh_eval(&scope, "HookLimit.new.committed", NULL)) == 79);
    mh_collect(s, &t); mh_exception(&scope, error, RB_CORE_RANGE_ERROR, NULL);
    mh_exception(&scope, c.original, RB_CORE_RUNTIME_ERROR, "original");
    mh_close(&t, &scope);
}
static void mh_resource_limits(void) {
    unsigned kind, replace;
    for (kind = 0; kind < MH_LIMIT_COUNT; ++kind)
        for (replace = 0; replace < 2; ++replace) mh_limit_trial(kind, replace);
    puts("method_added serial/resource limits: 16 cases (12 post-commit, 4 pre-publication), RangeError replacement and recovery: passed");
}

static rb_code *mh_compile(rb_handle_scope *scope, const char *text, rb_binding *binding) {
    rb_value source = rb_string_new(scope->state, text, strlen(text));
    rb_code *code;
    MH_CHECK(source != RB_UNDEF); (void)mh_root(scope, source);
    MH_CHECK(rb_compile_text(scope->state, source, binding, &code) == RB_OK);
    (void)mh_root(scope, rb_heap_value(code));
    return code;
}
static rb_status mh_execute(rb_state *s, rb_code *code, rb_binding *binding, rb_value *out) {
    rb_status status;
    rb_root_store(s, &s->pending_error, RB_NIL);
    status = rb_push_code(s, code, binding->env, binding, binding->self, binding->return_home,
                          0, 0, RB_NO_INDEX);
    if (status == RB_OK) status = rb_run(s, 0, out);
    rb_request_clear(s);
    return status;
}
static size_t mh_failure_trial(size_t fault, unsigned replace, size_t *committed_failures) {
    static const char source[] =
        "started=1; begin; begin; def committed(); 67; end; after=1; "
        "ensure; inner=1; end; ensure; outer=1; end";
    mh_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = mh_open(&t, &scope);
    rb_handle context, old_root;
    rb_binding *binding;
    rb_class *owner;
    rb_code *code, *body = NULL, *old_code = NULL;
    rb_value name, installed, old = RB_UNDEF, result = RB_NIL;
    rb_status status; uint32_t roots, pc;
    size_t before, points; uint64_t epoch;
    mh_fault = fault; mh_phase = replace ? "replacement allocation sweep" : "new entry allocation sweep";
    mh_eval(&scope,
        "class Module; private; def method_added(name); begin; [name,'ignored']; ensure; name; end; end; end", NULL);
    if (replace) mh_eval(&scope, "class HookFault; def committed(); 17; end; end", NULL);
    context = mh_eval(&scope, "class HookFault; started=0; after=0; inner=0; outer=0; binding; end", NULL);
    binding = (rb_binding *)rb_header_of(mh_value(&scope, context)); owner = mh_class(s, "HookFault");
    name = rb_intern(s, "committed", 9); MH_CHECK(name != RB_UNDEF); (void)mh_root(&scope, name);
    if (replace) {
        old = rb_table_get(owner->methods, name); MH_CHECK(rb_type(old, RB_T_METHOD));
        old_code = ((rb_method *)rb_header_of(old))->code;
    }
    old_root = mh_root(&scope, old == RB_UNDEF ? RB_NIL : old);
    code = mh_compile(&scope, source, binding);
    for (pc = 0; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == OP_DEF) {
        MH_CHECK(!body && rb_code_word(code,pc + 3) < code->constant_count);
        body = (rb_code *)rb_header_of(code->constants[rb_code_word(code,pc + 3)]);
    }
    MH_CHECK(body && body->h.type == RB_T_CODE);
    mh_collect(s, &t); before = t.attempts; roots = s->root_count; epoch = s->lookup_epoch;
    if (fault) t.deny_at = before + fault;
    status = mh_execute(s, code, binding, &result); points = t.attempts - before;
    installed = rb_table_get(owner->methods, name);
    mh_idle(&scope, &t, roots);
    if (fault) {
        MH_CHECK(status == RB_OOM && s->pending_error == s->core[RB_CORE_OOM]);
        MH_CHECK(t.denied == 1 && t.attempts == t.deny_at && points == fault);
        MH_CHECK(mh_cell(s, binding, "after")->closed == rb_fixnum(0));
        if (installed != old) {
            MH_CHECK(rb_type(installed, RB_T_METHOD) && ((rb_method *)rb_header_of(installed))->code == body);
            MH_CHECK(((rb_method *)rb_header_of(installed))->owner == owner && s->lookup_epoch > epoch);
            ++*committed_failures;
        }
    } else {
        MH_CHECK(status == RB_OK && result == rb_fixnum(1) && points > 0);
        MH_CHECK(mh_cell(s, binding, "started")->closed == rb_fixnum(1));
        MH_CHECK(mh_cell(s, binding, "after")->closed == rb_fixnum(1));
        MH_CHECK(rb_type(installed, RB_T_METHOD) && ((rb_method *)rb_header_of(installed))->code == body);
        MH_CHECK(s->lookup_epoch > epoch);
    }
    /* Sentinel stores in both ensure regions allocate nothing under persistent
     * OOM. A failed frame preparation never enters either protected region. */
    MH_CHECK(mh_cell(s, binding, "inner")->closed == mh_cell(s, binding, "started")->closed);
    MH_CHECK(mh_cell(s, binding, "outer")->closed == mh_cell(s, binding, "started")->closed);
    mh_collect(s, &t); t.deny_at = 0;
    if (replace) {
        MH_CHECK(mh_value(&scope, old_root) == old && ((rb_method *)rb_header_of(old))->code == old_code);
        MH_CHECK(((rb_method *)rb_header_of(old))->visibility == 0);
    }
    if (fault) {
        if (installed != RB_UNDEF)
            MH_CHECK(mh_integer(&scope, mh_eval(&scope, "HookFault.new.committed", NULL)) == (installed == old ? 17 : 67));
        mh_eval(&scope, "started=0; after=0; inner=0; outer=0", &context);
        roots = s->root_count; epoch = s->lookup_epoch;
        MH_CHECK(mh_execute(s, code, binding, &result) == RB_OK && result == rb_fixnum(1));
        mh_idle(&scope, &t, roots);
        MH_CHECK(s->lookup_epoch > epoch && mh_cell(s, binding, "after")->closed == rb_fixnum(1));
        MH_CHECK(mh_cell(s, binding, "inner")->closed == rb_fixnum(1) && mh_cell(s, binding, "outer")->closed == rb_fixnum(1));
        MH_CHECK(mh_method(s, owner, "committed")->code == body);
    }
    MH_CHECK(mh_integer(&scope, mh_eval(&scope, "HookFault.new.committed", NULL)) == 67);
    mh_collect(s, &t); mh_close(&t, &scope);
    return points;
}
static void mh_failures(void) {
    size_t total = 0, committed = 0, points, point;
    unsigned replace;
    for (replace = 0; replace < 2; ++replace) {
        size_t before = committed;
        points = mh_failure_trial(0, replace, &committed);
        for (point = 1; point <= points; ++point) (void)mh_failure_trial(point, replace, &committed);
        MH_CHECK(committed > before && committed - before < points);
        total += points;
    }
    mh_fault = 0;
    printf("method_added allocation-failure sweeps: %zu points (%zu post-commit), recovery and no leaks: passed\n", total, committed);
}

void rb_test_method_hook(void) {
    mh_default();
    mh_recursive_source();
    mh_raises_committed();
    mh_resource_limits();
    mh_failures();
    puts("method_added publication, private dispatch, Symbol results, recursive VM hooks, GC/reentry, and unwind: passed");
}
