#include "../src/rb_internal.h"
#include "../tools/test_align.h"
#include <stdio.h>

#define CT_CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); \
} } while (0)
#define CT_COUNT(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

typedef union ct_allocation {
    rb_test_alignment alignment;
    struct { size_t bytes; } data;
} ct_allocation;
typedef struct ct_tracker {
    size_t bytes, calls, moves, fail_at;
    int persistent, no_positive;
} ct_tracker;

static void *ct_allocate(void *context, void *old, size_t before, size_t after) {
    ct_tracker *t = context;
    ct_allocation *a = old ? (ct_allocation *)old - 1 : NULL, *b;
    CT_CHECK(a ? a->data.bytes == before : before == 0);
    if (!after) {
        if (a) { t->bytes -= before; memset(old, 0xa5, before); free(a); }
        return NULL;
    }
    CT_CHECK(!t->no_positive);
    ++t->calls;
    if (t->fail_at && (t->calls == t->fail_at || (t->persistent && t->calls > t->fail_at))) return NULL;
    CT_CHECK(after <= SIZE_MAX - sizeof(*b));
    b = malloc(sizeof(*b) + after); CT_CHECK(b);
    b->data.bytes = after; memset(b + 1, 0xcd, after);
    if (a) {
        memcpy(b + 1, old, before < after ? before : after);
        memset(old, 0xa5, before); free(a); ++t->moves;
    }
    t->bytes = t->bytes - before + after;
    return b + 1;
}
static rb_state *ct_open(ct_tracker *t, rb_handle_scope *scope) {
    rb_config config = {ct_allocate, t, 32u * 1024u * 1024u};
    rb_state *s;
    CT_CHECK(rb_open(&config, &s) == RB_OK);
    CT_CHECK(rb_scope_open(s, scope) == RB_OK);
    s->flags |= RB_STRESS;
    return s;
}
static void ct_idle(rb_state *s) {
    CT_CHECK(s->current == s->main_fiber && s->api_depth == 0);
    CT_CHECK(!s->current->frame_count && !s->current->value_count && !s->current->cont_count);
    CT_CHECK(!s->current->open_upvalues && s->current->transfer.kind == RB_X_NONE);
}
static void ct_close(ct_tracker *t, rb_handle_scope *scope) {
    rb_state *s = scope->state;
    ct_idle(s);
    CT_CHECK(s->gc.allocated_bytes == t->bytes);
    CT_CHECK(rb_scope_close(scope) == RB_OK);
    rb_close(s); CT_CHECK(t->bytes == 0);
}
static rb_handle ct_root(rb_handle_scope *scope, rb_value value) {
    rb_handle h;
    CT_CHECK(rb_handle_push(scope, value, &h) == RB_OK);
    return h;
}
static rb_value ct_value(rb_handle_scope *scope, rb_handle h) {
    rb_value value;
    CT_CHECK(rb_handle_get(scope, h, &value) == RB_OK);
    return value;
}
static rb_handle ct_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h;
    rb_status status = rb_eval(scope, source, strlen(source), binding, &h);
    if (status != RB_OK) {
        char text[256]; size_t length;
        fprintf(stderr, "control fixture status %u: %s\n", (unsigned)status, source);
        if (rb_copy_string(scope, h, text, sizeof(text), &length) == RB_OK)
            fprintf(stderr, "%.*s\n", (int)length, text);
    }
    CT_CHECK(status == RB_OK);
    return h;
}
static void ct_number(rb_value value, int64_t expected) {
    CT_CHECK(rb_is_fixnum(value) && rb_fixnum_get(value) == expected);
}
static rb_array *ct_array(rb_value value, uint32_t length) {
    rb_array *a;
    CT_CHECK(rb_type(value, RB_T_ARRAY)); a = (rb_array *)rb_header_of(value);
    CT_CHECK(a->length == length);
    return a;
}
static void ct_string(rb_value value, const char *expected) {
    rb_string *text;
    CT_CHECK(rb_type(value, RB_T_STRING)); text = (rb_string *)rb_header_of(value);
    CT_CHECK(text->length == strlen(expected) && !memcmp(text->bytes, expected, text->length));
}
static void ct_exception(rb_state *s, rb_value value, unsigned klass) {
    CT_CHECK(rb_type(value, RB_T_EXCEPTION));
    CT_CHECK(rb_header_of(value)->klass == (rb_class *)rb_header_of(s->core[klass]));
}
static void ct_error(rb_handle_scope *scope, const char *source,
                      const rb_handle *binding, unsigned klass) {
    rb_handle h;
    rb_status status = rb_eval(scope, source, strlen(source), binding, &h);
    if (status != RB_EXCEPTION) fprintf(stderr, "expected control error: %s (status %u)\n", source, (unsigned)status);
    CT_CHECK(status == RB_EXCEPTION);
    ct_exception(scope->state, ct_value(scope, h), klass); ct_idle(scope->state);
}

/* Machine fixtures isolate target identity, destinations, and foreign fibers
 * independently of the source frontend. The records are owned C11 fixtures. */
static rb_code *ct_code(rb_handle_scope *scope, const uint32_t *words, uint32_t count,
                        uint32_t slots, unsigned flags) {
    rb_state *s = scope->state;
    rb_code *code = (rb_code *)rb_object_new(s, RB_T_CODE, sizeof(*code), RB_CORE_COUNT);
    CT_CHECK(code); (void)ct_root(scope, rb_heap_value(code));
    code->words = rb_mem(s, NULL, 0, (size_t)count * sizeof(*words)); CT_CHECK(code->words);
    memcpy(code->words, words, (size_t)count * sizeof(*words));
    code->word_count = count; code->register_count = slots; code->flags = flags;
    return code;
}
static void ct_constant(rb_state *s, rb_code *code, rb_value value) {
    code->constants = rb_mem(s, NULL, 0, sizeof(value)); CT_CHECK(code->constants);
    rb_gc_store(s, &code->h, &code->constants[0], value); code->constant_count = 1;
}
static rb_proc *ct_proc(rb_handle_scope *scope, rb_code *code) {
    rb_state *s = scope->state;
    rb_proc *p = (rb_proc *)rb_object_new(s, RB_T_PROC, sizeof(*p), RB_CORE_PROC);
    CT_CHECK(p); p->self = p->block = RB_NIL;
    rb_gc_link(s, &p->h, &code->h); p->code = code;
    rb_gc_store(s, &p->h, &p->self, s->core[RB_CORE_TOP_SELF]);
    (void)ct_root(scope, rb_heap_value(p)); return p;
}
static void ct_attached(rb_state *s, rb_proc *block) {
    rb_value selector = rb_intern(s, "control_machine_yield", 21);
    rb_fiber *f = s->current;
    CT_CHECK(selector != RB_UNDEF);
    rb_root_store(s, &f->request.receiver, s->core[RB_CORE_TOP_SELF]);
    rb_root_store(s, &f->request.selector, selector);
    rb_root_store(s, &f->request.block, rb_heap_value(block));
    rb_root_store(s, &f->request.keywords, RB_UNDEF);
    f->request.args_base = 0; f->request.argc = 0;
    f->request.destination = RB_NO_INDEX; f->request.call_flags = 1;
    CT_CHECK(rb_start_call(s) == RB_OK);
}
static void ct_machine(void) {
    static const uint32_t yield_words[] = {OP_YIELD,0,0,0, OP_CONST,1,0,0, OP_FINISH,1,0,0};
    static const uint32_t break_words[] = {OP_CONST,0,0,0, OP_BREAK,0,0,0, OP_FINISH,0,0,0};
    static const uint32_t finish_words[] = {OP_CONST,0,0,0, OP_FINISH,0,0,0};
    ct_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = ct_open(&t, &scope); rb_fiber *main = s->current, *foreign;
    rb_code *method = ct_code(&scope, yield_words, CT_COUNT(yield_words), 2, C_METHOD);
    rb_code *body = ct_code(&scope, break_words, CT_COUNT(break_words), 1, C_PROC | C_BLOCK);
    rb_code *explicit_body = ct_code(&scope, break_words, CT_COUNT(break_words), 1, C_PROC);
    rb_code *eval_body = ct_code(&scope, break_words, CT_COUNT(break_words), 1, 0);
    rb_code *lexical_body = ct_code(&scope, finish_words, CT_COUNT(finish_words), 1, C_PROC);
    rb_proc *block, *explicit_proc, *lexical;
    rb_binding *binding;
    rb_value result = RB_NIL, value;
    rb_target original, no_home = {0, 0};
    rb_site site = {UINT32_MAX, 0, 0, RB_META_YIELD};
    uint64_t invocation;
    ct_constant(s, method, rb_fixnum(99)); ct_constant(s, body, rb_fixnum(41));
    ct_constant(s, explicit_body, rb_fixnum(42)); ct_constant(s, eval_body, rb_fixnum(43));
    ct_constant(s, lexical_body, rb_fixnum(44));
    method->metadata = rb_mem(s, NULL, 0, sizeof(site)); CT_CHECK(method->metadata);
    memcpy(method->metadata, &site, sizeof(site)); method->metadata_bytes = sizeof(site);
    CT_CHECK(rb_define(s, (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]),
                       rb_intern(s, "control_machine_yield", 21), method, 0) == RB_OK);
    block = ct_proc(&scope, body); explicit_proc = ct_proc(&scope, explicit_body);
    lexical = ct_proc(&scope, lexical_body);
    rb_gc_store(s, &block->h, &block->block, rb_heap_value(lexical));
    ct_attached(s, block); original = block->break_home;
    CT_CHECK(original.fiber == main->identity && original.invocation == main->frames[0].invocation);
    CT_CHECK(rb_vm_step(s) == RB_STEP_DISPATCH && main->frame_count == 2);
    CT_CHECK(main->frames[1].block == rb_heap_value(lexical));
    CT_CHECK(main->frames[1].break_home.invocation == original.invocation);
    CT_CHECK(rb_bind_value(s, 1, &value) == RB_OK); (void)ct_root(&scope, value);
    binding = (rb_binding *)rb_header_of(value);
    CT_CHECK(binding->block == rb_heap_value(lexical) && binding->break_home.invocation == original.invocation);
    CT_CHECK(rb_run(s, 0, &result) == RB_OK); ct_number(result, 41); ct_idle(s);

    /* A forwarded escaped literal keeps its dead serial at the same frame index. */
    ct_attached(s, block);
    CT_CHECK(main->frames[0].invocation != original.invocation && block->break_home.invocation == original.invocation);
    CT_CHECK(rb_run(s, 0, &result) == RB_EXCEPTION);
    ct_exception(s, s->pending_error, RB_CORE_LOCAL_JUMP_ERROR); ct_idle(s);
    CT_CHECK(rb_push_code(s, eval_body, binding->env, binding, binding->self, binding->return_home,
                          0, 0, RB_NO_INDEX) == RB_OK);
    CT_CHECK(main->frames[0].block == binding->block && main->frames[0].break_home.invocation == original.invocation);
    CT_CHECK(rb_run(s, 0, &result) == RB_EXCEPTION);
    ct_exception(s, s->pending_error, RB_CORE_LOCAL_JUMP_ERROR); ct_idle(s);

    ct_attached(s, explicit_proc);
    CT_CHECK(!explicit_proc->break_home.invocation);
    CT_CHECK(rb_run(s, 0, &result) == RB_EXCEPTION);
    ct_exception(s, s->pending_error, RB_CORE_LOCAL_JUMP_ERROR); ct_idle(s);

    block = ct_proc(&scope, body); ct_attached(s, block); invocation = main->frames[0].invocation;
    foreign = (rb_fiber *)rb_object_new(s, RB_T_FIBER, sizeof(*foreign), RB_CORE_FIBER); CT_CHECK(foreign);
    foreign->identity = ++s->next_identity; foreign->status = RB_FIBER_RUNNING;
    foreign->exception = foreign->entry_proc = foreign->storage = foreign->transfer.value = RB_NIL;
    foreign->request.receiver = foreign->request.selector = foreign->request.block = RB_NIL;
    foreign->request.keywords = RB_UNDEF; foreign->resumer_destination = RB_NO_INDEX;
    (void)ct_root(&scope, rb_heap_value(foreign)); rb_publish(s, &foreign->h); s->current = foreign;
    CT_CHECK(rb_push_proc(s, block, 0, 0, RB_NO_INDEX) == RB_OK);
    CT_CHECK(rb_run(s, 0, &result) == RB_EXCEPTION);
    ct_exception(s, s->pending_error, RB_CORE_LOCAL_JUMP_ERROR);
    CT_CHECK(main->frame_count == 1 && main->frames[0].invocation == invocation);
    rb_publish(s, &main->h); s->current = main;
    CT_CHECK(rb_run(s, 0, &result) == RB_OK); ct_number(result, 41); ct_idle(s);

    /* Yield never reads the selector field, but rejects out-of-window arguments. */
    site.args = UINT32_MAX; memcpy(method->metadata, &site, sizeof(site));
    CT_CHECK(rb_push_code(s, method, NULL, NULL, s->core[RB_CORE_TOP_SELF], no_home,
                          0, 0, RB_NO_INDEX) == RB_OK);
    CT_CHECK(rb_run(s, 0, &result) == RB_EXCEPTION);
    ct_exception(s, s->pending_error, RB_CORE_RUNTIME_ERROR);
    main->transfer.kind = RB_X_BREAK; main->transfer.target = original;
    rb_root_store(s, &main->transfer.value, rb_fixnum(91));
    CT_CHECK(rb_run(s, 0, &result) == RB_EXCEPTION);
    ct_exception(s, s->pending_error, RB_CORE_LOCAL_JUMP_ERROR);
    ct_close(&t, &scope);
}

static void ct_source_values(void) {
    static const struct { const char *source; int64_t expected; } cases[] = {
        {"[1,2].each { break 17 }", 17},
        {"def ct_one(); yield(9); end; ct_one { |x| next x+1 }", 10},
        {"proc { next 7 }.call", 7},
        {"[1,2].each { begin; break 3; ensure; break 5; end }", 5},
        {"def ct_guard(); begin; yield; ensure; return 7; end; end; ct_guard { break 5 }", 7},
        {"def ct_guard(); yield; end; ct_guard { begin; next 3; ensure; break 8; end }", 8},
        {"ct_guard { begin; raise('lost'); ensure; break 8; end }", 8},
        {"def ct_return(); [1].each { return 23 }; 99; end; ct_return", 23},
        {"class CtNew; def initialize(); yield; 99; end; end; CtNew.new { break 73 }", 73}
    };
    ct_tracker t = {0}; rb_handle_scope scope; rb_state *s = ct_open(&t, &scope);
    rb_handle h, binding;
    rb_array *a, *b;
    uint32_t i;
    for (i = 0; i < CT_COUNT(cases); ++i) {
        h = ct_eval(&scope, cases[i].source, NULL); ct_number(ct_value(&scope, h), cases[i].expected);
    }
    h = ct_eval(&scope, "[1].each { break }", NULL); CT_CHECK(ct_value(&scope, h) == RB_NIL);
    h = ct_eval(&scope, "ct_one { next }", NULL); CT_CHECK(ct_value(&scope, h) == RB_NIL);
    h = ct_eval(&scope, "proc { next }.call", NULL); CT_CHECK(ct_value(&scope, h) == RB_NIL);
    h = ct_eval(&scope,
        "n=0; result=[1,2,3].each { |x| n=n+x; next 900; n=999 }; [result,n]", NULL);
    a = ct_array(ct_value(&scope, h), 2); b = ct_array(a->items[0], 3);
    ct_number(b->items[0], 1); ct_number(b->items[2], 3); ct_number(a->items[1], 6);
    h = ct_eval(&scope,
        "def ct_ensured(ctx); begin; yield(40); 99; ensure; ctx.eval('k=k+1'); end; end; "
        "n=0; m=0; k=0; v=ct_ensured(binding) { |x| begin; begin; break x+2; "
        "ensure; n=n+1; end; ensure; m=m+1; end }; [v,n,m,k]", NULL);
    a = ct_array(ct_value(&scope, h), 4); ct_number(a->items[0], 42);
    for (i = 1; i < 4; ++i) ct_number(a->items[i], 1);
    h = ct_eval(&scope,
        "def ct_twice(); a=yield(2); b=yield(3); [a,b]; end; n=0; "
        "v=ct_twice { |x| begin; begin; next x+1; ensure; n=n+1; end; ensure; n=n+10; end }; [v,n]", NULL);
    a = ct_array(ct_value(&scope, h), 2); b = ct_array(a->items[0], 2);
    ct_number(b->items[0], 3); ct_number(b->items[1], 4); ct_number(a->items[1], 22);
    h = ct_eval(&scope,
        "n=0; v=[1,2].each { begin; break 3; ensure; n=n+1; next 6; end }; [v,n]", NULL);
    a = ct_array(ct_value(&scope, h), 2); ct_number(a->items[0], 3); ct_number(a->items[1], 1);
    h = ct_eval(&scope,
        "seen=0; inner=0; result=[1,2,3].each { |x| inner=[4,5].each { |y| "
        "begin; break x+y; ensure; seen=seen+1; end }; seen=seen+10; break inner+20 }; [result,inner,seen]", NULL);
    a = ct_array(ct_value(&scope, h), 3);
    ct_number(a->items[0], 25); ct_number(a->items[1], 5); ct_number(a->items[2], 11);
    ct_error(&scope, "proc { break 42 }.call", NULL, RB_CORE_LOCAL_JUMP_ERROR);
    ct_error(&scope, "ct_guard { begin; raise('lost'); ensure; next 11; end }", NULL, RB_CORE_RUNTIME_ERROR);
    ct_error(&scope, "[1].each { proc { break 9 }.call }", NULL, RB_CORE_LOCAL_JUMP_ERROR);
    ct_error(&scope, "def ct_none(); yield; end; ct_none", NULL, RB_CORE_LOCAL_JUMP_ERROR);
    ct_error(&scope, "def ct_missing_block(); yield; end; ct_missing_block()", NULL, RB_CORE_LOCAL_JUMP_ERROR);
    ct_error(&scope, "[1].each { begin; break 5; ensure; raise('override'); end }", NULL, RB_CORE_RUNTIME_ERROR);
    binding = ct_eval(&scope, "[1].each { break binding }", NULL);
    rb_collect(s); rb_collect(s);
    ct_error(&scope, "[1].each { b=binding; b.eval('break 47'); 99 }", NULL, RB_CORE_SYNTAX_ERROR);
    ct_error(&scope, "break 19", &binding, RB_CORE_SYNTAX_ERROR);
    CT_CHECK(t.moves > 3 && s->collections > 0);
    ct_close(&t, &scope);
}

static void ct_yield_context(void) {
    ct_tracker t = {0}; rb_handle_scope scope, scratch;
    rb_state *s = ct_open(&t, &scope);
    rb_handle h, escaped, argument, binding;
    rb_array *a;
    h = ct_eval(&scope, "def ct_arity(); yield(1,2,3); end; ct_arity { |a,b| [a,b] }", NULL);
    a = ct_array(ct_value(&scope, h), 2); ct_number(a->items[0], 1); ct_number(a->items[1], 2);
    h = ct_eval(&scope, "def ct_zero(); yield; end; ct_zero { |a,b| [a,b] }", NULL);
    a = ct_array(ct_value(&scope, h), 2); CT_CHECK(a->items[0] == RB_NIL && a->items[1] == RB_NIL);
    h = ct_eval(&scope, "def ct_pair(); yield([4,5]); end; ct_pair { |a,b| [a,b] }", NULL);
    a = ct_array(ct_value(&scope, h), 2); ct_number(a->items[0], 4); ct_number(a->items[1], 5);
    h = ct_eval(&scope, "ct_pair { |a| a }", NULL);
    a = ct_array(ct_value(&scope, h), 2); ct_number(a->items[0], 4); ct_number(a->items[1], 5);
    h = ct_eval(&scope, "def ct_order(); n=0; yield(n=n+1,n=n+1,n=n+1); end; ct_order { |a,b,c| [a,b,c] }", NULL);
    a = ct_array(ct_value(&scope, h), 3); ct_number(a->items[0], 1); ct_number(a->items[1], 2); ct_number(a->items[2], 3);
    h = ct_eval(&scope,
        "class CtLexical; def marker(); 41; end; def maker(); proc { yield(marker) }; end; end; "
        "p=CtLexical.new.maker { |x| x+1 }; p.call { 99 }", NULL);
    ct_number(ct_value(&scope, h), 42);
    h = ct_eval(&scope,
        "def ct_nested(); [1].each { |x| return yield(x) }; end; ct_nested { |x| x+3 }", NULL);
    ct_number(ct_value(&scope, h), 4);
    escaped = ct_root(&scope, RB_NIL);
    CT_CHECK(rb_scope_open(s, &scratch) == RB_OK);
    h = ct_eval(&scratch,
        "def ct_escape(); proc { proc { |x| yield(x) } }; end; ct_escape { |x| x+2 }.call", NULL);
    rb_root_store(s, &s->roots[escaped.index].value, ct_value(&scratch, h));
    CT_CHECK(rb_scope_close(&scratch) == RB_OK);
    /* The escaped Proc's lexical block edge is the only owner of that block. */
    rb_collect(s); rb_collect(s);
    argument = ct_root(&scope, rb_fixnum(40));
    CT_CHECK(rb_call(&scope, escaped, "call", 1, &argument, &h) == RB_OK); ct_number(ct_value(&scope, h), 42);
    binding = ct_eval(&scope, "def ct_binding(); binding; end; ct_binding { |x| x+1 }", NULL);
    rb_collect(s); rb_collect(s);
    h = ct_eval(&scope, "yield(40)", &binding); ct_number(ct_value(&scope, h), 41);
    ct_error(&scope,
        "def ct_dead(); proc { yield }; end; p=ct_dead { break 17 }; p.call", NULL, RB_CORE_LOCAL_JUMP_ERROR);
    ct_error(&scope,
        "def ct_no_lexical(); proc { yield }; end; ct_no_lexical.call { 42 }", NULL, RB_CORE_LOCAL_JUMP_ERROR);

    h = ct_eval(&scope,
        "class Proc; def call(); 99; end; end; def ct_direct(); yield(40); end; "
        "n=0; [1,2].each { |x| n=n+x }; [ct_direct { |x| next x+2 },n,proc { 7 }.call]", NULL);
    a = ct_array(ct_value(&scope, h), 3); ct_number(a->items[0], 42); ct_number(a->items[1], 3); ct_number(a->items[2], 99);
    ct_close(&t, &scope);
}

typedef struct ct_native_context { unsigned calls, ignore; } ct_native_context;
static rb_status ct_native_break(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                 const rb_handle *arguments, rb_handle *out, void *context) {
    ct_native_context *c = context;
    rb_state *s = scope->state; rb_fiber *f = s->current;
    rb_handle block, scratch, blocked;
    rb_value value = f->frames[f->frame_count-1].block;
    uint32_t frames = f->frame_count, values = f->value_count, conts = f->cont_count, roots;
    uint64_t invocation = f->frames[frames-1].invocation;
    rb_status status;
    char source[4096]; size_t used = 0; unsigned i;
    (void)receiver; (void)arguments;
    CT_CHECK(argc == 0 && rb_type(value, RB_T_PROC)); ++c->calls;
    block = ct_root(scope, value);
    for (i = 0; i < 20; ++i) {
        int n = snprintf(source+used, sizeof(source)-used,
            "def ct_deep%u(); begin; ct_deep%u(); ensure; 0; end; end; ", i, i+1);
        CT_CHECK(n > 0 && (size_t)n < sizeof(source)-used); used += (size_t)n;
    }
    {
        const char tail[] = "def ct_deep20(); 42; end; ct_deep0()";
        CT_CHECK(sizeof(tail) <= sizeof(source)-used); memcpy(source+used, tail, sizeof(tail));
    }
    scratch = ct_eval(scope, source, NULL); ct_number(ct_value(scope, scratch), 42);
    CT_CHECK(f->frame_count == frames && f->value_count == values && f->cont_count == conts);
    status = rb_call(scope, block, "call", 0, NULL, out);
    CT_CHECK(status == RB_TRANSFER && f->transfer.kind == RB_X_BREAK);
    CT_CHECK(f->transfer.target.fiber == f->identity && f->transfer.target.invocation == invocation);
    CT_CHECK(f->frame_count == frames && f->value_count == values && f->cont_count == conts);
    ct_string(ct_array(ct_value(scope, *out), 1)->items[0], "native kept");
    blocked = *out; roots = s->root_count;
    CT_CHECK(rb_eval(scope, "99", 2, NULL, &blocked) == RB_TRANSFER);
    CT_CHECK(rb_call(scope, block, "call", 0, NULL, &blocked) == RB_TRANSFER);
    CT_CHECK(s->root_count == roots && blocked.index == out->index && blocked.serial == out->serial);
    rb_collect(s); rb_collect(s);
    ct_string(ct_array(f->transfer.value, 1)->items[0], "native kept");
    if (c->ignore) memset(out, 0, sizeof(*out));
    return c->ignore ? RB_OK : status;
}
static void ct_native_boundaries(void) {
    ct_tracker t = {0}; rb_handle_scope scope; rb_state *s = ct_open(&t, &scope);
    ct_native_context c = {0}; rb_handle h; unsigned mode;
    CT_CHECK(rb_define_native(s, "ct_native_break", ct_native_break, &c) == RB_OK);
    for (mode = 0; mode < 2; ++mode) {
        rb_array *a; uint32_t roots = s->root_count;
        c.ignore = mode;
        h = ct_eval(&scope,
            "n=0; m=0; begin; v=ct_native_break { begin; break ['native kept']; "
            "ensure; n=n+1; end }; ensure; m=m+1; end; [v,n,m]", NULL);
        a = ct_array(ct_value(&scope, h), 3);
        ct_string(ct_array(a->items[0], 1)->items[0], "native kept");
        ct_number(a->items[1], 1); ct_number(a->items[2], 1);
        CT_CHECK(s->root_count == roots+1 && s->scope_token == scope.token && s->scope_depth == scope.depth);
        ct_idle(s);
    }
    CT_CHECK(c.calls == 2 && s->stack_growths > 6);
    ct_close(&t, &scope);
}

typedef struct ct_oom_context {
    ct_tracker *tracker;
    rb_handle binding;
    size_t armed_calls;
    unsigned calls, fail;
} ct_oom_context;
static rb_status ct_arm(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                        const rb_handle *arguments, rb_handle *out, void *context) {
    ct_oom_context *c = context; rb_state *s = scope->state;
    (void)receiver;
    CT_CHECK(argc == 1); ++c->calls;
    rb_root_store(s, &s->roots[c->binding.index].value, ct_value(scope, arguments[0]));
    *out = arguments[0];
    if (c->fail) {
        c->tracker->fail_at = c->tracker->calls+1; c->tracker->persistent = 1;
        CT_CHECK(rb_string_new(s, "denied", 6) == RB_UNDEF);
        CT_CHECK(s->pending_error == s->core[RB_CORE_OOM]);
    }
    c->armed_calls = c->tracker->calls; c->tracker->no_positive = 1;
    return c->fail ? RB_OOM : RB_OK;
}
static void ct_allocation_free_ensures(void) {
    static const char break_source[] =
        "def ct_guard(); n=0; m=0; ctx=binding; begin; begin; yield(ctx); "
        "ensure; n=n+1; ct_collect(); end; ensure; m=m+1; end; end; "
        "ct_guard { |ctx| v=['break kept']; ct_arm(ctx); break v }";
    static const char next_source[] =
        "def ct_guard(); n=0; m=0; ctx=binding; begin; begin; yield(ctx); "
        "ensure; n=n+1; ct_collect(); end; ensure; m=m+1; end; end; "
        "ct_guard { |ctx| v=['next kept']; ct_arm(ctx); next v }";
    static const char oom_source[] =
        "def ct_guard(); n=0; m=0; ctx=binding; begin; begin; yield; "
        "ensure; n=n+1; ct_arm(ctx); end; ensure; m=m+1; end; end; "
        "ct_guard { break ['replaced'] }";
    const char *sources[] = {break_source, next_source, oom_source};
    unsigned mode;
    for (mode = 0; mode < CT_COUNT(sources); ++mode) {
        ct_tracker t = {0}; rb_handle_scope scope; rb_state *s = ct_open(&t, &scope);
        ct_oom_context c = {0}; rb_handle h; rb_status status;
        c.tracker = &t; c.fail = mode == 2; c.binding = ct_root(&scope, RB_NIL);
        CT_CHECK(rb_define_native(s, "ct_arm", ct_arm, &c) == RB_OK);
        CT_CHECK(rb_define(s, (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]),
                           rb_intern(s, "ct_collect", 10), NULL, B_GC) == RB_OK);
        CT_CHECK(rb_stack_reserve(s, 512, 32, 32) == RB_OK);
        status = rb_eval(&scope, sources[mode], strlen(sources[mode]), NULL, &h);
        CT_CHECK(status == (c.fail ? RB_OOM : RB_OK));
        CT_CHECK(c.calls == 1 && t.calls == c.armed_calls);
        if (c.fail) ct_exception(s, ct_value(&scope, h), RB_CORE_NO_MEMORY_ERROR);
        else ct_string(ct_array(ct_value(&scope, h), 1)->items[0], mode ? "next kept" : "break kept");
        ct_idle(s); rb_collect(s); rb_collect(s); CT_CHECK(t.calls == c.armed_calls);
        t.no_positive = 0; t.fail_at = 0;
        h = ct_eval(&scope, "n+m", &c.binding); ct_number(ct_value(&scope, h), 2);
        ct_close(&t, &scope);
    }
}

static size_t ct_push_failures(void) {
    static const uint32_t words[] = {OP_CONST,0,0,0, OP_NEXT,0,0,0, OP_FINISH,0,0,0};
    size_t points = 0, point;
    unsigned persistent;
    for (persistent = 0; persistent < 2; ++persistent) {
        for (point = 0; point == 0 || point <= points; ++point) {
            ct_tracker t = {0}; rb_handle_scope scope; rb_state *s = ct_open(&t, &scope);
            rb_code *code = ct_code(&scope, words, CT_COUNT(words), 64, C_PROC);
            rb_proc *p; rb_status status; rb_value result = RB_NIL;
            uint64_t identity; size_t before;
            code->unwind_reserve = 2; ct_constant(s, code, rb_fixnum(42)); p = ct_proc(&scope, code);
            identity = s->next_identity; before = t.calls;
            if (point) { t.fail_at = before+point; t.persistent = (int)persistent; }
            status = rb_push_proc(s, p, 0, 0, RB_NO_INDEX);
            if (!point) {
                /* The three vector reserves remain; ENV is now deferred. */
                CT_CHECK(status == RB_OK); points = t.calls-before; CT_CHECK(points >= 3);
                CT_CHECK(s->current->value_capacity >= 64 && s->current->frame_capacity >= 1 &&
                         s->current->cont_capacity >= 2);
                CT_CHECK(rb_run(s, 0, &result) == RB_OK); ct_number(result, 42);
            } else {
                CT_CHECK(status == RB_OOM && s->next_identity == identity);
                ct_idle(s); CT_CHECK(s->pending_error == s->core[RB_CORE_OOM]);
                t.no_positive = 1; rb_collect(s); rb_collect(s); t.no_positive = 0;
                t.fail_at = 0;
                CT_CHECK(rb_push_proc(s, p, 0, 0, RB_NO_INDEX) == RB_OK);
                CT_CHECK(rb_run(s, 0, &result) == RB_OK); ct_number(result, 42);
            }
            ct_close(&t, &scope);
        }
    }
    return points * 2;
}

#include "loop_cases.inc"

static rb_status cv_bridge(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *ctx) {
    rb_state *s=scope->state; rb_fiber *f=s->current; ct_tracker *t=ctx; size_t moves=t->moves;
    static const char text[]="x=['changed']; 41"; (void)self; CT_CHECK(argc==1);
    CT_CHECK(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK && t->moves==moves+3);
    rb_collect(s); return rb_eval(scope,text,sizeof(text)-1,args,out);
}
static void cv_cases(void) {
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_handle graph,park,h;
    rb_array *a; char wide[2400]; size_t used; unsigned i;
#define CV(label,src) lp_true(&scope,src,NULL);
#include "control_value_cases.inc"
#undef CV
    CT_CHECK(rb_define_native(s,"cv_bridge",cv_bridge,&t)==RB_OK);
    lp_true(&scope,"def cv_call(); x=['held']; return x,cv_bridge(binding),x; end; cv_call==[['held'],41,['changed']]",NULL);
    graph=ct_eval(&scope,"f=Fiber.new {x=['saved']; begin; v=while true; begin; break x,Fiber.yield(binding),x; ensure; Fiber.yield(:cleanup); end; end; v; end}; binding",NULL);
    park=ct_eval(&scope,"f.resume",&graph); rb_collect(s); (void)ct_eval(&scope,"x=['resumed']",&park);
    lp_true(&scope,"f.resume(42)==:cleanup",&graph); rb_collect(s); rb_collect(s);
    lp_true(&scope,"f.resume==[['saved'],42,['resumed']] && f.alive?==false",&graph);
    used=(size_t)snprintf(wide,sizeof(wide),"def cv_wide(); return ");
    for (i=0;i<257;++i) { int n=snprintf(wide+used,sizeof(wide)-used,"%s%u",i?",":"",i); CT_CHECK(n>0 && (size_t)n<sizeof(wide)-used); used+=(size_t)n; }
    { static const char end[]="; end; cv_wide"; CT_CHECK(sizeof(end)<=sizeof(wide)-used); memcpy(wide+used,end,sizeof(end)); }
    h=ct_eval(&scope,wide,NULL); rb_collect(s); a=ct_array(ct_value(&scope,h),257);
    for (i=0;i<257;++i) ct_number(a->items[i],i);
    h=ct_eval(&scope,"class Array; def <<(x); raise('append'); end; def []=(i,x); raise('store'); end; def to_a(); raise('convert'); end; "
        "def self.new(); raise('new'); end; end; -> {next 1,[2]}.call",NULL);
    a=ct_array(ct_value(&scope,h),2); ct_number(a->items[0],1); ct_number(ct_array(a->items[1],1)->items[0],2);
    ct_close(&t,&scope);
}
/* With a pre-sized log and ready frames, only the result Array and its items
 * allocate. Either denial must run cleanup after both operand side effects. */
static void cv_pack_denials(void) {
    unsigned point,persistent,i;
    for (point=1;point<=2;++point) for (persistent=0;persistent<2;++persistent) {
        ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_fiber *f=s->current;
        rb_code *method=lp_method(&scope,"def cv_den(t); begin; return (t<<1;11),(t<<2;22); ensure; t<<3; end; end");
        rb_handle h=ct_eval(&scope,"[0,0,0,0,0,0]",NULL); rb_value log=ct_value(&scope,h),v=RB_NIL; rb_array *a=ct_array(log,6);
        rb_target home={0,0}; size_t before; a->length=0;
        CT_CHECK(rb_stack_reserve(s,256,16,16)==RB_OK); rb_root_store(s,&f->values[0],log); f->value_count=1;
        CT_CHECK(rb_push_code(s,method,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,1,0,RB_NO_INDEX)==RB_OK);
        t.fail_at=t.calls+point; t.persistent=(int)persistent;
        CT_CHECK(rb_run(s,0,&v)==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]);
        CT_CHECK(!f->frame_count && !f->cont_count && f->value_count==1 && f->transfer.kind==RB_X_NONE && a->length==3);
        t.no_positive=1; rb_collect(s); t.no_positive=0; t.fail_at=0; rb_root_store(s,&s->pending_error,RB_NIL);
        CT_CHECK(rb_push_code(s,method,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,1,0,RB_NO_INDEX)==RB_OK);
        before=t.calls; CT_CHECK(rb_run(s,0,&v)==RB_OK && t.calls-before==2 && a->length==6);
        for (i=0;i<6;++i) ct_number(a->items[i],1+i%3);
        a=ct_array(v,2); ct_number(a->items[0],11); ct_number(a->items[1],22);
        f->value_count=0; ct_close(&t,&scope);
    }
    puts("Control value lists: ordered packing, destinations, retained/native reentry and 4 result allocation denials passed");
}

#include "control_splat_cases.inc"
#include "control_hash_cases.inc"

void rb_test_control(void) {
    size_t failures;
    ct_machine(); failures = ct_push_failures();
    ct_source_values(); ct_yield_context(); ct_native_boundaries(); ct_allocation_free_ensures();
    (void)lp_tests();
    cv_cases(); cv_pack_denials(); cs_tests(); ch_tests();
    printf("break/next/yield, lexical blocks, native boundaries, GC, allocation-free ensures, and %zu failure points: passed\n",
           failures);
}
