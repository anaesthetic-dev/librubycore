#include "../src/rb_internal.h"
#include "../tools/test_align.h"
#include <stdarg.h>
#include <stdio.h>

/* One session graph, replayed with a persistent failure at each allocation in
 * its late transaction. See docs/ARCHITECTURE.md for the machine contract.
 * Expectations are hand-authored from the machine contract and Ruby 3.4.1
 * documentation. No reference interpreter or foreign implementation is used. */
static const char *g1_phase = "setup";
static size_t g1_fault_point;
#define G1_CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: G1 [%s, fault %zu]: %s\n", \
            __FILE__, __LINE__, g1_phase, g1_fault_point, #c); exit(1); \
} } while (0)

typedef union g1_allocation {
    rb_test_alignment alignment;
    struct { size_t bytes; uint64_t magic; } data;
} g1_allocation;
typedef struct g1_tracker {
    size_t bytes, blocks, attempts, denied, deny_at;
    size_t moves[3], partial_stack_moves;
    size_t stage_attempts[5];
    unsigned stage, no_positive;
    rb_state *state;
} g1_tracker;
typedef struct g1_fixture {
    g1_tracker tracker;
    rb_state *state;
    rb_handle_scope scope;
    rb_handle graph, subject, outsider, writer, reader, receive, argument;
    rb_handle stream, fiber, transaction, invoke, old_secret, marker, fault_name;
    uintptr_t env_address, cell_address, invoke_code, old_secret_code;
    uint64_t home;
    uint32_t secret_pc;
    unsigned open_seen, closed_seen, active_seen, reentries, scans;
    unsigned bridge_kind, bridge_seen[3], transaction_entries;
    size_t failure_offset, window_start;
} g1_fixture;

/* Allocate before freeing: every resize really moves. Both denied attempts and
 * live blocks are counted; zero-size frees remain available under persistent OOM. */
static void *g1_allocate(void *context, void *old, size_t before, size_t after) {
    g1_tracker *t = context;
    g1_allocation *a = old ? (g1_allocation *)old - 1 : NULL, *b;
    int vector = -1, partial = 0;
    G1_CHECK(a ? a->data.bytes == before && a->data.magic == UINT64_C(0x4731414c4c4f4341) : before == 0);
    if (!after) {
        if (a) {
            G1_CHECK(t->bytes >= before && t->blocks);
            t->bytes -= before; --t->blocks;
            memset(old, 0xa5, before); a->data.magic = 0; free(a);
        }
        return NULL;
    }
    G1_CHECK(!t->no_positive);
    ++t->attempts;
    if (t->stage) { G1_CHECK(t->stage < 5); ++t->stage_attempts[t->stage]; }
    if (t->deny_at && t->attempts >= t->deny_at) { ++t->denied; return NULL; }
    if (old && t->state) {
        rb_fiber *f = t->state->current;
        if (old == f->values) vector = 0;
        else if (old == f->frames) vector = 1;
        else if (old == f->continuations) vector = 2;
        partial = vector >= 0 && t->state->gc.active == &f->h;
    }
    G1_CHECK(after <= SIZE_MAX - sizeof(*b));
    b = malloc(sizeof(*b) + after); G1_CHECK(b);
    b->data.bytes = after; b->data.magic = UINT64_C(0x4731414c4c4f4341);
    memset(b + 1, 0xcd, after);
    if (a) {
        G1_CHECK((void *)(b + 1) != old);
        memcpy(b + 1, old, before < after ? before : after);
        memset(old, 0xa5, before); a->data.magic = 0; free(a);
    } else ++t->blocks;
    t->bytes = t->bytes - before + after;
    if (vector >= 0) ++t->moves[vector];
    if (partial) ++t->partial_stack_moves;
    return b + 1;
}

static rb_value g1_value(rb_handle_scope *scope, rb_handle handle) {
    rb_value value;
    G1_CHECK(rb_handle_get(scope, handle, &value) == RB_OK);
    return value;
}
static int64_t g1_integer(rb_handle_scope *scope, rb_handle handle) {
    int64_t value;
    G1_CHECK(rb_get_integer(scope, handle, &value) == RB_OK);
    return value;
}
static rb_handle g1_root(rb_handle_scope *scope, rb_value value) {
    rb_handle handle;
    G1_CHECK(rb_handle_push(scope, value, &handle) == RB_OK);
    return handle;
}
static void g1_message(rb_handle_scope *scope, rb_handle handle, const char *expected) {
    char bytes[128]; size_t size = 0;
    G1_CHECK(rb_copy_string(scope, handle, bytes, sizeof(bytes), &size) == RB_OK);
    G1_CHECK(size == strlen(expected) && !memcmp(bytes, expected, size));
}
static void g1_exception(rb_handle_scope *scope, rb_handle handle, unsigned klass) {
    rb_value value = g1_value(scope, handle);
    G1_CHECK(rb_type(value, RB_T_EXCEPTION));
    G1_CHECK(rb_header_of(value)->klass == (rb_class *)rb_header_of(scope->state->core[klass]));
}
static rb_handle g1_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle result = {0};
    rb_status status = rb_eval(scope, source, strlen(source), binding, &result);
    if (status != RB_OK) {
        char message[160]; size_t length = 0;
        fprintf(stderr, "G1 source (%u): %s\n", (unsigned)status, source);
        if (result.state && rb_copy_string(scope, result, message, sizeof(message), &length) == RB_OK)
            fprintf(stderr, "G1 error: %.*s\n", (int)length, message);
    }
    G1_CHECK(status == RB_OK);
    return result;
}
static void g1_number(g1_fixture *c, const char *source, int64_t expected) {
    rb_handle_scope scratch;
    rb_handle result;
    G1_CHECK(rb_scope_open(c->state, &scratch) == RB_OK);
    result = g1_eval(&scratch, source, &c->graph);
    G1_CHECK(g1_integer(&scratch, result) == expected);
    G1_CHECK(rb_scope_close(&scratch) == RB_OK);
}
static int g1_symbol(rb_state *s, rb_value symbol, const char *name) {
    uint32_t index; rb_name *text;
    if (!rb_is_symbol(symbol)) return 0;
    index = rb_symbol_index(symbol);
    G1_CHECK(index < s->symbol_count && s->symbols[index].name);
    G1_CHECK(s->symbols[index].generation == rb_symbol_generation(symbol));
    text = (rb_name *)s->symbols[index].name;
    return text->length == strlen(name) && !memcmp(text->bytes, name, text->length);
}
static uint32_t g1_local(rb_state *s, rb_env *env, const char *name) {
    uint32_t i;
    for (i = 0; i < env->nlocal; ++i)
        if (g1_symbol(s, env->code->local_names[i], name)) return i;
    G1_CHECK(0); return 0;
}
static rb_upvalue *g1_named_cell(rb_state *s, rb_binding *binding, const char *name) {
    rb_env *env; uint32_t i;
    rb_table *table = binding->dynamic_locals;
    if (table) for (i = 0; i < table->used; ++i)
        if (g1_symbol(s, table->pairs[i].key, name)) {
            G1_CHECK(rb_type(table->pairs[i].value, RB_T_UPVALUE));
            return (rb_upvalue *)rb_header_of(table->pairs[i].value);
        }
    for (env = binding->env; env; env = env->outer) for (i = 0; i < env->nlocal; ++i)
        if (g1_symbol(s, env->code->local_names[i], name)) {
            G1_CHECK(env->cells && env->cells[i]); return env->cells[i];
        }
    G1_CHECK(0); return NULL;
}
static rb_value g1_closed(rb_handle_scope *scope, rb_handle graph, const char *name) {
    rb_value value = g1_value(scope, graph);
    rb_upvalue *cell;
    G1_CHECK(rb_type(value, RB_T_BINDING));
    cell = g1_named_cell(scope->state, (rb_binding *)rb_header_of(value), name);
    G1_CHECK(cell->state == RB_UV_CLOSED && !cell->owner && !cell->open_next);
    return cell->closed;
}
static void g1_idle(g1_fixture *c, uint32_t roots) {
    rb_state *s = c->state;
    G1_CHECK(s->root_count == roots && s->scope_token == c->scope.token && s->scope_depth == c->scope.depth);
    G1_CHECK(s->api_depth == 0 && s->current == s->main_fiber);
    G1_CHECK(!s->current->frame_count && !s->current->value_count && !s->current->cont_count);
    G1_CHECK(!s->current->open_upvalues && s->current->transfer.kind == RB_X_NONE);
    G1_CHECK(s->handoff == RB_NIL && s->gc.allocated_bytes == c->tracker.bytes);
}
static void g1_collect(g1_fixture *c) {
    size_t before = c->tracker.attempts;
    unsigned saved = c->tracker.no_positive;
    c->tracker.no_positive = 1;
    rb_collect(c->state); rb_collect(c->state);
    c->tracker.no_positive = saved;
    G1_CHECK(c->tracker.attempts == before && c->state->gc.allocated_bytes == c->tracker.bytes);
}
static void g1_step(g1_fixture *c) {
    size_t before = c->tracker.attempts;
    c->tracker.no_positive = 1; rb_gc_step(c->state, 1); c->tracker.no_positive = 0;
    G1_CHECK(c->tracker.attempts == before);
}
static void g1_scan_until(g1_fixture *c, rb_header *owner, uint64_t prefix) {
    unsigned steps = 0;
    g1_collect(c);
    c->state->gc.debt = 4096;
    do {
        G1_CHECK(++steps < 1000000);
        g1_step(c);
        G1_CHECK(rb_gc_marking(c->state));
    } while (c->state->gc.active != owner || c->state->gc.scan_cursor < prefix);
}

/* All pointers in this inspection have a live handle/frame owner. The test
 * retains only integer identities between callbacks, never vector addresses. */
static void g1_sharing(g1_fixture *c, rb_handle_scope *scope, rb_handle writer,
                       rb_handle reader, const rb_handle *binding, int64_t n, unsigned closed) {
    rb_value wv = g1_value(scope, writer), rv = g1_value(scope, reader);
    rb_proc *w, *r; rb_upvalue *cell; uint32_t local, i;
    rb_fiber *f = scope->state->current;
    G1_CHECK(rb_type(wv, RB_T_PROC) && rb_type(rv, RB_T_PROC));
    w = (rb_proc *)rb_header_of(wv); r = (rb_proc *)rb_header_of(rv);
    G1_CHECK(w != r && w->env == r->env && w->env->cells);
    local = g1_local(scope->state, w->env, "n"); cell = w->env->cells[local];
    G1_CHECK(cell && (uintptr_t)cell == c->cell_address && (uintptr_t)w->env == c->env_address);
    G1_CHECK(cell->state == (unsigned)(closed ? RB_UV_CLOSED : RB_UV_OPEN));
    if (closed) G1_CHECK(!cell->owner && !cell->open_next && cell->closed == rb_fixnum(n));
    else G1_CHECK(cell->owner == f && cell->invocation == c->home && f->values[cell->slot] == rb_fixnum(n));
    for (i = 0; i < f->frame_count; ++i) if (!(f->frames[i].flags & RB_F_LAZY_ENV) && f->frames[i].env == w->env) {
        G1_CHECK(f->frames[i].invocation == c->home);
        G1_CHECK(rb_local_get(scope->state, i, local) == rb_fixnum(n));
        if (closed) G1_CHECK(f->values[f->frames[i].base + local] == RB_NIL);
    }
    if (binding) {
        rb_value bv = g1_value(scope, *binding);
        G1_CHECK(rb_type(bv, RB_T_BINDING) && ((rb_binding *)rb_header_of(bv))->env == w->env);
        for (i = 0; i < w->env->nlocal; ++i)
            G1_CHECK(w->env->cells[i] && w->env->cells[i]->state == RB_UV_CLOSED);
    }
}
static rb_status g1_open_observer(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                  const rb_handle *args, rb_handle *out, void *context) {
    g1_fixture *c = context;
    rb_proc *writer; rb_upvalue *cell;
    G1_CHECK(argc == 2 && !c->open_seen);
    G1_CHECK(rb_type(g1_value(scope, args[0]), RB_T_PROC));
    writer = (rb_proc *)rb_header_of(g1_value(scope, args[0]));
    cell = writer->env->cells[g1_local(scope->state, writer->env, "n")];
    c->env_address = (uintptr_t)writer->env; c->cell_address = (uintptr_t)cell; c->home = cell->invocation;
    G1_CHECK(c->home != 0);
    g1_sharing(c, scope, args[0], args[1], NULL, 1, 0);
    ++c->open_seen; *out = receiver; return RB_OK;
}
static rb_status g1_closed_observer(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                    const rb_handle *args, rb_handle *out, void *context) {
    g1_fixture *c = context;
    G1_CHECK(argc == 3 && c->open_seen == 1 && !c->closed_seen);
    g1_sharing(c, scope, args[1], args[2], &args[0], 1, 1);
    ++c->closed_seen; *out = receiver; return RB_OK;
}
static rb_status g1_active_observer(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                    const rb_handle *args, rb_handle *out, void *context) {
    g1_fixture *c = context;
    G1_CHECK(argc == 4 && g1_integer(scope, args[3]) == 13);
    g1_sharing(c, scope, args[1], args[2], &args[0], 13, 1);
    ++c->active_seen; *out = receiver; return RB_OK;
}
static rb_status g1_scan_observer(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                  const rb_handle *args, rb_handle *out, void *context) {
    g1_fixture *c = context;
    (void)args; G1_CHECK(argc == 0 && scope->state == c->state);
    g1_scan_until(c, &scope->state->current->h, 14);
    ++c->scans; *out = receiver; return RB_OK;
}
static rb_status g1_reentry(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *context) {
    g1_fixture *c = context;
    rb_fiber *f = scope->state->current;
    uint32_t frames = f->frame_count, values = f->value_count, conts = f->cont_count;
    size_t moves[3], partial = c->tracker.partial_stack_moves; unsigned i;
    rb_status status;
    (void)receiver; G1_CHECK(argc == 3 && scope->state->api_depth > 0);
    g1_sharing(c, scope, args[1], args[2], &args[0], 7, 1);
    for (i = 0; i < 3; ++i) moves[i] = c->tracker.moves[i];
    status = rb_eval(scope, "g1_active_entry(ctx)", strlen("g1_active_entry(ctx)"), &args[0], out);
    G1_CHECK(status == RB_OK && g1_integer(scope, *out) == 7);
    for (i = 0; i < 3; ++i) G1_CHECK(c->tracker.moves[i] > moves[i]);
    G1_CHECK(c->tracker.partial_stack_moves > partial);
    G1_CHECK(f == scope->state->current && frames == f->frame_count && values == f->value_count && conts == f->cont_count);
    status = rb_eval(scope, "n=n+5", strlen("n=n+5"), &args[0], out);
    G1_CHECK(status == RB_OK && g1_integer(scope, *out) == 12);
    g1_collect(c);
    g1_sharing(c, scope, args[1], args[2], &args[0], 12, 1);
    ++c->reentries; return status;
}

static rb_status g1_arm(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                        const rb_handle *args, rb_handle *out, void *context) {
    g1_fixture *c = context;
    (void)scope; (void)args; G1_CHECK(argc == 0);
    ++c->transaction_entries;
    c->window_start = c->tracker.attempts; c->tracker.stage = 1;
    if (c->failure_offset) c->tracker.deny_at = c->tracker.attempts + c->failure_offset;
    *out = receiver; return RB_OK;
}
static rb_status g1_stage(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *context) {
    g1_fixture *c = context;
    int64_t stage;
    G1_CHECK(argc == 1); stage = g1_integer(scope, args[0]);
    G1_CHECK(stage >= 2 && stage <= 4); c->tracker.stage = (unsigned)stage;
    *out = receiver; return RB_OK;
}
static rb_status g1_pressure(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *context) {
    g1_fixture *c = context;
    rb_fiber *f = scope->state->current;
    uint32_t frames = f->frame_count, values = f->value_count, conts = f->cont_count;
    rb_status status;
    G1_CHECK(argc == 1 && c->tracker.stage == 3);
    status = rb_call(scope, receiver, "g1_deep0", 1, args, out);
    G1_CHECK(f == scope->state->current && frames == f->frame_count && values == f->value_count && conts == f->cont_count);
    G1_CHECK(status == RB_OK || status == RB_OOM);
    return status;
}

/* The attached block is not in the public callback ABI yet. Extract it once
 * from an indexed native frame, immediately root it, then use public rb_call.
 * In particular this helper never synthesizes a break/return target. */
static rb_status g1_bridge(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *context) {
    g1_fixture *c = context;
    rb_fiber *f = scope->state->current;
    uint32_t index = f->frame_count - 1, frames = f->frame_count, roots;
    uint64_t invocation = f->frames[index].invocation;
    rb_handle block, blocked;
    rb_status status;
    (void)receiver; G1_CHECK(argc == 1 && c->bridge_kind < 3);
    G1_CHECK(rb_type(f->frames[index].block, RB_T_PROC));
    block = g1_root(scope, f->frames[index].block);
    status = rb_call(scope, block, "call", 0, NULL, out);
    G1_CHECK(scope->state->current == f && f->frame_count == frames && f->frames[index].invocation == invocation);
    if (c->bridge_kind < 2) {
        unsigned kind = c->bridge_kind == 0 ? RB_X_BREAK : RB_X_RETURN;
        G1_CHECK(status == RB_TRANSFER && f->transfer.kind == kind);
        G1_CHECK(f->transfer.target.fiber == f->identity && f->transfer.target.invocation != 0);
        if (kind == RB_X_BREAK) G1_CHECK(f->transfer.target.invocation == invocation);
        else G1_CHECK(f->transfer.target.invocation != invocation);
        G1_CHECK(g1_value(scope, *out) == g1_closed(scope, args[0], "n"));
        blocked = *out; roots = scope->state->root_count;
        G1_CHECK(rb_eval(scope, "99", 2, NULL, &blocked) == RB_TRANSFER);
        G1_CHECK(blocked.index == out->index && blocked.serial == out->serial && scope->state->root_count == roots);
    } else {
        G1_CHECK(status == RB_EXCEPTION && f->transfer.kind == RB_X_NONE);
        g1_exception(scope, *out, RB_CORE_RUNTIME_ERROR); g1_message(scope, *out, "g1 bridge raise");
    }
    G1_CHECK(g1_closed(scope, args[0], c->bridge_kind == 0 ? "break_inner" :
             c->bridge_kind == 1 ? "return_inner" : "raise_inner") == rb_fixnum(1));
    G1_CHECK(g1_closed(scope, args[0], c->bridge_kind == 0 ? "break_outer" :
             c->bridge_kind == 1 ? "return_outer" : "raise_outer") == rb_fixnum(0));
    g1_collect(c);
    if (c->bridge_kind < 2) G1_CHECK(g1_value(scope, *out) == f->transfer.value);
    else g1_message(scope, *out, "g1 bridge raise");
    ++c->bridge_seen[c->bridge_kind]; return status;
}

static const char g1_session_source[] =
    "class G1Session; "
    "def invoke(receive,argument); receive.call.secret(argument.call); end; "
    "def introduced(); 70; end; "
    "def emit(value); yield(value); end; "
    "def pause(value,ctx); begin; Fiber.yield(value); "
        "ensure; ctx.eval('pause_ensures=pause_ensures+1'); end; end; "
    "def boundary_break(ctx); begin; "
        "answer=g1_bridge(ctx) { begin; break ctx.eval('n'); "
            "ensure; ctx.eval('break_inner=break_inner+1'); end }; "
        "ctx.eval('break_after=break_after+1'); answer; "
        "ensure; ctx.eval('break_outer=break_outer+1'); end; end; "
    "def boundary_return(ctx); begin; "
        "g1_bridge(ctx) { begin; [1,2].each { |item| return ctx.eval('n') }; "
            "ensure; ctx.eval('return_inner=return_inner+1'); end }; -1; "
        "ensure; ctx.eval('return_outer=return_outer+1'); end; end; "
    "def boundary_raise(ctx); begin; "
        "g1_bridge(ctx) { begin; [1,2].each { |item| raise('g1 bridge raise') }; "
            "ensure; ctx.eval('raise_inner=raise_inner+1'); end }; -1; "
        "ensure; ctx.eval('raise_outer=raise_outer+1'); end; end; "
    "def prepare(); "
        "n=1; receiver_hits=0; argument_hits=0; maker_ensures=0; "
        "pause_ensures=0; iteration_ensures=0; fiber_ensures=0; resume_total=0; "
        "break_inner=0; break_outer=0; break_after=0; return_inner=0; return_outer=0; "
        "raise_inner=0; raise_outer=0; fault_ensures=0; direct_ensures=0; "
        "committed=false; saved_tx=nil; last_fiber=nil; ctx=nil; "
        "stamp=:g1_retained_metadata; stream=[1,2]; subject=self; outsider=G1Session.new; "
        "writer=proc { |delta| n=n+delta }; reader=proc { n }; old_name=proc { introduced }; "
        "receive=proc { receiver_hits=receiver_hits+1; subject }; "
        "argument=proc { argument_hits=argument_hits+1; n }; "
        "g1_open_observer(writer,reader); ctx=binding; g1_closed_observer(ctx,writer,reader); "
        "n=n+2; writer.call(4); g1_reentry(ctx,writer,reader); n=n+1; "
        "g1_active_observer(ctx,writer,reader,n); "
        "begin; ctx; ensure; maker_ensures=maker_ensures+1; end; end; end; "
    "class G1Subject < G1Session; def secret(value); value+7; end; protected(:secret); end";

static void g1_append(char *buffer, size_t capacity, size_t *used, const char *format, ...) {
    va_list args; int n;
    G1_CHECK(*used < capacity);
    va_start(args, format); n = vsnprintf(buffer + *used, capacity - *used, format, args); va_end(args);
    G1_CHECK(n >= 0 && (size_t)n < capacity - *used); *used += (size_t)n;
}
static void g1_define_pressure(g1_fixture *c) {
    char source[32768]; size_t used = 0; unsigned i, j;
    rb_handle_scope scratch;
    g1_append(source, sizeof(source), &used, "class G1Session; ");
    for (i = 0; i < 80; ++i) {
        g1_append(source, sizeof(source), &used, "def g1_deep%u(ctx); begin; ", i);
        for (j = 0; j < 12; ++j) g1_append(source, sizeof(source), &used, "a%u=%u; ", j, j);
        g1_append(source, sizeof(source), &used, "g1_deep%u(ctx); ensure; 0; end; end; ", i + 1);
    }
    g1_append(source, sizeof(source), &used, "def g1_deep80(ctx); ctx.eval('n'); end; def g1_wide(ctx); ");
    for (i = 0; i < 640; ++i) g1_append(source, sizeof(source), &used, "0; ");
    g1_append(source, sizeof(source), &used,
        "g1_deep60(ctx); end; def g1_active_entry(ctx); g1_scan_observer(); g1_wide(ctx); end; end");
    G1_CHECK(rb_scope_open(c->state, &scratch) == RB_OK);
    (void)g1_eval(&scratch, source, NULL);
    G1_CHECK(rb_scope_close(&scratch) == RB_OK);
}

static rb_handle g1_method(g1_fixture *c, rb_handle receiver, const char *name) {
    rb_class *klass = rb_class_of(c->state, g1_value(&c->scope, receiver));
    rb_value selector = rb_intern(c->state, name, strlen(name));
    rb_method *method;
    G1_CHECK(selector != RB_UNDEF); method = rb_lookup(klass, selector); G1_CHECK(method);
    return g1_root(&c->scope, rb_heap_value(method));
}
static void g1_same_site(g1_fixture *c) {
    rb_method *method = (rb_method *)rb_header_of(g1_value(&c->scope, c->invoke));
    rb_method *old = (rb_method *)rb_header_of(g1_value(&c->scope, c->old_secret));
    rb_class *klass = rb_class_of(c->state, g1_value(&c->scope, c->subject));
    rb_code *code = method->code;
    G1_CHECK(rb_lookup(klass, method->selector) == method && (uintptr_t)code == c->invoke_code);
    G1_CHECK(c->secret_pc + 4 <= code->word_count && rb_code_word(code,c->secret_pc) == OP_SEND);
    G1_CHECK((uintptr_t)old->code == c->old_secret_code && old->visibility == 2);
    G1_CHECK(g1_closed(&c->scope, c->graph, "subject") == g1_value(&c->scope, c->subject));
}
static void g1_invoke(g1_fixture *c, rb_handle caller, int allowed, int64_t expected, unsigned count) {
    rb_handle_scope scratch; rb_handle result, args[2]; rb_status status;
    uint64_t epoch = c->state->lookup_epoch;
    args[0] = c->receive; args[1] = c->argument;
    G1_CHECK(rb_scope_open(c->state, &scratch) == RB_OK);
    status = rb_call(&scratch, caller, "invoke", 2, args, &result);
    if (allowed) G1_CHECK(status == RB_OK && g1_integer(&scratch, result) == expected);
    else { G1_CHECK(status == RB_EXCEPTION); g1_exception(&scratch, result, RB_CORE_NO_METHOD_ERROR); }
    G1_CHECK(rb_scope_close(&scratch) == RB_OK);
    G1_CHECK(c->state->lookup_epoch == epoch);
    g1_number(c, "receiver_hits", count); g1_number(c, "argument_hits", count);
    g1_number(c, "reader.call", 22); g1_same_site(c);
}
static void g1_top_eval(g1_fixture *c, const char *source) {
    rb_handle_scope scratch;
    G1_CHECK(rb_scope_open(c->state, &scratch) == RB_OK);
    (void)g1_eval(&scratch, source, NULL);
    G1_CHECK(rb_scope_close(&scratch) == RB_OK);
}

static void g1_phase_active(g1_fixture *c) {
    rb_method *invoke; rb_code *code; uint32_t pc, sites = 0;
    uint32_t roots = c->state->root_count;
    g1_phase = "A active sharing / B protected moving reentry";
    c->graph = g1_eval(&c->scope, "G1Subject.new.prepare", NULL);
    g1_idle(c, roots + 1);
    G1_CHECK(c->open_seen == 1 && c->closed_seen == 1 && c->active_seen == 1 && c->reentries == 1 && c->scans == 1);
    c->subject = g1_eval(&c->scope, "subject", &c->graph);
    c->outsider = g1_eval(&c->scope, "outsider", &c->graph);
    c->writer = g1_eval(&c->scope, "writer", &c->graph);
    c->reader = g1_eval(&c->scope, "reader", &c->graph);
    c->receive = g1_eval(&c->scope, "receive", &c->graph);
    c->argument = g1_eval(&c->scope, "argument", &c->graph);
    c->stream = g1_eval(&c->scope, "stream", &c->graph);
    c->marker = g1_eval(&c->scope, "stamp", &c->graph);
    c->fault_name = g1_eval(&c->scope, ":fault_name", &c->graph);
    c->invoke = g1_method(c, c->subject, "invoke"); c->old_secret = g1_method(c, c->subject, "secret");
    c->old_secret_code = (uintptr_t)((rb_method *)rb_header_of(g1_value(&c->scope, c->old_secret)))->code;
    invoke = (rb_method *)rb_header_of(g1_value(&c->scope, c->invoke)); code = invoke->code;
    for (pc = 0; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == OP_SEND) {
        rb_site site;
        G1_CHECK(rb_code_word(code,pc + 3) <= code->metadata_bytes && sizeof(site) <= code->metadata_bytes - rb_code_word(code,pc + 3));
        memcpy(&site, code->metadata + rb_code_word(code,pc + 3), sizeof(site));
        G1_CHECK(site.selector < code->constant_count);
        if (g1_symbol(c->state, code->constants[site.selector], "secret")) {
            G1_CHECK(site.argc == 1); c->secret_pc = pc; ++sites;
        }
    }
    G1_CHECK(sites == 1); c->invoke_code = (uintptr_t)code;
    g1_collect(c);
    g1_sharing(c, &c->scope, c->writer, c->reader, &c->graph, 13, 1);
    g1_number(c, "maker_ensures", 1); g1_number(c, "reader.call", 13);
    g1_idle(c, c->state->root_count);
}
static void g1_phase_escape_dispatch(g1_fixture *c) {
    uint64_t epoch;
    g1_phase = "C escaped Binding names / D same-site protected mutation";
    g1_number(c, "ctx.eval('n=n+7; introduced=77'); writer.call(2)", 22);
    g1_number(c, "introduced", 77); g1_number(c, "old_name.call", 70);
    g1_collect(c); g1_sharing(c, &c->scope, c->writer, c->reader, &c->graph, 22, 1);
    g1_invoke(c, c->subject, 1, 29, 1); g1_invoke(c, c->subject, 1, 29, 2);
    g1_invoke(c, c->outsider, 0, 0, 3); g1_invoke(c, c->subject, 1, 29, 4);
    epoch = c->state->lookup_epoch;
    /* Kernel eval is deliberately in the top-level lexical context: this
     * replaces ::G1Subject, rather than defining G1Session::G1Subject. */
    g1_top_eval(c, "eval('class G1Subject; def secret(value); value+70; end; protected(:secret); end')");
    G1_CHECK(c->state->lookup_epoch != epoch);
    G1_CHECK(((rb_method *)rb_header_of(g1_value(&c->scope, c->old_secret)))->visibility == 2);
    {
        rb_method *old = (rb_method *)rb_header_of(g1_value(&c->scope, c->old_secret));
        rb_class *klass = rb_class_of(c->state, g1_value(&c->scope, c->subject));
        G1_CHECK(rb_lookup(klass, old->selector) != old);
    }
    g1_invoke(c, c->outsider, 0, 0, 5); g1_invoke(c, c->subject, 1, 92, 6);
    g1_top_eval(c, "eval('class G1Subject; public(:secret); end')");
    g1_invoke(c, c->outsider, 1, 92, 7);
    g1_top_eval(c, "eval('class G1Subject; private(:secret); end')");
    g1_invoke(c, c->subject, 0, 0, 8);
    g1_top_eval(c, "eval('class G1Subject; protected(:secret); end')");
    g1_invoke(c, c->subject, 1, 92, 9); g1_invoke(c, c->outsider, 0, 0, 10);
}

static void g1_suspended(g1_fixture *c, uint64_t cursor, unsigned completed) {
    rb_value value = g1_value(&c->scope, c->fiber);
    rb_fiber *f; uint32_t i, iterators = 0, handlers = 0;
    G1_CHECK(rb_type(value, RB_T_FIBER)); f = (rb_fiber *)rb_header_of(value);
    G1_CHECK(f != c->state->main_fiber && f->status == RB_FIBER_SUSPENDED && f->identity != 0);
    G1_CHECK(c->state->current == c->state->main_fiber && c->state->api_depth == 0);
    G1_CHECK(f->frame_count && f->value_count && f->cont_count && f->transfer.kind == RB_X_NONE);
    for (i = 0; i < f->frame_count; ++i) {
        if (f->frames[i].handler != RB_NO_INDEX) ++handlers;
        if (f->frames[i].method && f->frames[i].method->builtin_id == B_EACH) {
            uint32_t index = f->frames[i].continuation;
            G1_CHECK(f->frames[i].self == g1_value(&c->scope, c->stream) && index < f->cont_count);
            G1_CHECK(f->continuations[index].cursor == cursor && f->continuations[index].stage != 0);
            ++iterators;
        }
    }
    G1_CHECK(iterators == 1 && handlers >= 3);
    G1_CHECK(g1_closed(&c->scope, c->graph, "last_fiber") == value);
    g1_number(c, "pause_ensures", completed); g1_number(c, "iteration_ensures", completed);
    g1_number(c, "fiber_ensures", 0);
    G1_CHECK(g1_value(&c->scope, g1_eval(&c->scope, "fiber.alive?", &c->graph)) == RB_TRUE);
    g1_collect(c);
    G1_CHECK(f->status == RB_FIBER_SUSPENDED && f->frame_count && f->cont_count);
    G1_CHECK(g1_symbol(c->state, g1_value(&c->scope, c->marker), "g1_retained_metadata"));
}
static void g1_append_work(g1_fixture *c) {
    rb_array *array = (rb_array *)rb_header_of(g1_value(&c->scope, c->stream));
    rb_value *items; uintptr_t old;
    G1_CHECK(array->h.type == RB_T_ARRAY && array->length == 2 && array->capacity == 2);
    g1_scan_until(c, &array->h, 3); old = (uintptr_t)array->items;
    /* Private owner/index stress, not an advertised Ruby Array#push API. The
     * same source iterator must later reload this relocated work queue. */
    items = rb_mem(c->state, array->items, 2 * sizeof(*items), 4 * sizeof(*items));
    G1_CHECK(items && (uintptr_t)items != old);
    array->items = items; array->capacity = 4;
    array->items[2] = array->items[3] = RB_NIL;
    rb_gc_store(c->state, &array->h, &array->items[2], rb_fixnum(3));
    array->length = 3; ++array->mutation; rb_gc_rescan(c->state, &array->h);
    G1_CHECK(c->state->gc.overflow);
    g1_collect(c);
    G1_CHECK(array->length == 3 && array->items[0] == rb_fixnum(1) && array->items[1] == rb_fixnum(2) && array->items[2] == rb_fixnum(3));
}
static void g1_phase_suspend(g1_fixture *c) {
    static const char source[] =
        "fiber=Fiber.new { last_fiber=Fiber.current; begin; "
        "stream.each { |item| begin; writer.call(item); "
        "resumed=subject.pause(reader.call,ctx); resume_total=resume_total+resumed; "
        "ensure; iteration_ensures=iteration_ensures+1; end }; n; "
        "ensure; fiber_ensures=fiber_ensures+1; end }; fiber";
    g1_phase = "E source suspension inside C each";
    c->fiber = g1_eval(&c->scope, source, &c->graph);
    G1_CHECK(((rb_fiber *)rb_header_of(g1_value(&c->scope, c->fiber)))->status == RB_FIBER_NEW);
    /* Resume is an outer Ruby call. No foreign activation spans suspension. */
    g1_number(c, "fiber.resume", 23); g1_suspended(c, 0, 0);
    g1_number(c, "ctx.eval('n=n+100')", 123);
    g1_append_work(c); g1_suspended(c, 0, 0);
}

static size_t g1_phase_fault(g1_fixture *c, int64_t *after) {
    static const char source[] =
        "transaction=proc { scratch=17; begin; g1_arm(); "
        "saved_tx=proc { scratch }; tx_ctx=binding; g1_stage(2); "
        "ctx.eval('fault_name=:g1_fault_marker; n=n+1; committed=true'); "
        "g1_stage(3); g1_pressure(ctx); g1_stage(4); raise('g1 transaction end'); "
        "ensure; fault_ensures=fault_ensures+1; end }; transaction";
    rb_handle result, error, saved;
    rb_status status; size_t points, moves[3], before; unsigned i, failure_stage;
    uint32_t roots;
    rb_value committed, escaped;
    int had_saved;
    rb_binding *binding;
    uint64_t version;
    g1_phase = "F persistent transaction fault / recovery while producer is suspended";
    c->transaction = g1_eval(&c->scope, source, &c->graph);
    binding = (rb_binding *)rb_header_of(g1_value(&c->scope, c->graph));
    version = binding->names_version;
    G1_CHECK(rb_table_get(binding->dynamic_locals, g1_value(&c->scope, c->fault_name)) == RB_UNDEF);
    for (i = 0; i < 3; ++i) moves[i] = c->tracker.moves[i];
    roots = c->state->root_count;
    status = rb_call(&c->scope, c->transaction, "call", 0, NULL, &result);
    points = c->tracker.attempts - c->window_start;
    G1_CHECK(c->transaction_entries == 1 && points > 0);
    if (c->failure_offset) {
        G1_CHECK(status == RB_OOM && c->tracker.denied == 1);
        /* Counts attempts, not merely successful allocation. An allocating
         * unwind, diagnostic or ensure would make this equality fail. */
        G1_CHECK(c->tracker.attempts == c->tracker.deny_at && points == c->failure_offset);
        G1_CHECK(g1_value(&c->scope, result) == c->state->core[RB_CORE_OOM]);
        g1_exception(&c->scope, result, RB_CORE_NO_MEMORY_ERROR);
        g1_message(&c->scope, result, "out of memory");
    } else {
        G1_CHECK(status == RB_EXCEPTION && !c->tracker.denied);
        g1_exception(&c->scope, result, RB_CORE_RUNTIME_ERROR);
        g1_message(&c->scope, result, "g1 transaction end");
        for (i = 1; i <= 4; ++i) G1_CHECK(c->tracker.stage_attempts[i] > 0);
        for (i = 0; i < 3; ++i) G1_CHECK(c->tracker.moves[i] > moves[i]);
        /* The explicit raise now also snapshots its bytecode frames. Verify
         * their allocation points in the same persistent-denial sweep. */
        rb_exception *e=(rb_exception *)rb_header_of(g1_value(&c->scope,result));
        G1_CHECK(rb_type(e->backtrace,RB_T_ARRAY));
        rb_array *trace=(rb_array *)rb_header_of(e->backtrace);
        /* Mutable message literal, Exception, Array, slots and each short trace line. */
        G1_CHECK(trace->length && c->tracker.stage_attempts[4]==4+trace->length);
        for (i=0;i<trace->length;++i) {
            G1_CHECK(rb_type(trace->items[i],RB_T_STRING));
            G1_CHECK(((rb_string *)rb_header_of(trace->items[i]))->flags & RB_STR_EMBEDDED);
        }
    }
    failure_stage = c->tracker.stage; c->tracker.stage = 0;
    g1_idle(c, roots + 1);
    G1_CHECK(g1_closed(&c->scope, c->graph, "fault_ensures") == rb_fixnum(1));
    committed = g1_closed(&c->scope, c->graph, "committed");
    G1_CHECK(committed == RB_TRUE || committed == RB_FALSE);
    if (failure_stage >= 3) G1_CHECK(committed == RB_TRUE);
    *after = committed == RB_TRUE ? 124 : 123;
    G1_CHECK(g1_closed(&c->scope, c->graph, "n") == rb_fixnum(*after));
    G1_CHECK(binding->names_version == version || binding->names_version == version + 1);
    if (failure_stage == 1) G1_CHECK(binding->names_version == version && committed == RB_FALSE);
    if (committed == RB_TRUE) {
        G1_CHECK(binding->names_version == version + 1);
        G1_CHECK(g1_symbol(c->state, g1_closed(&c->scope, c->graph, "fault_name"), "g1_fault_marker"));
    }
    escaped = g1_closed(&c->scope, c->graph, "saved_tx");
    had_saved = escaped != RB_NIL;
    if (had_saved) {
        rb_proc *proc;
        rb_upvalue *cell;
        G1_CHECK(rb_type(escaped, RB_T_PROC)); proc = (rb_proc *)rb_header_of(escaped);
        cell = proc->env->cells[g1_local(c->state, proc->env, "scratch")];
        G1_CHECK(cell && cell->state == RB_UV_CLOSED && !cell->owner && cell->closed == rb_fixnum(17));
    }
    before = c->tracker.attempts; g1_collect(c);
    G1_CHECK(c->tracker.attempts == before);
    c->tracker.deny_at = 0;
    error = result;
    g1_number(c, "reader.call", *after); g1_number(c, "writer.call(0)", *after);
    g1_number(c, "old_name.call", 70); g1_number(c, "introduced", 77);
    if (had_saved) {
        saved = g1_eval(&c->scope, "saved_tx", &c->graph);
        G1_CHECK(rb_call(&c->scope, saved, "call", 0, NULL, &result) == RB_OK && g1_integer(&c->scope, result) == 17);
    }
    g1_suspended(c, 0, 0);
    if (c->failure_offset) {
        c->failure_offset = 0;
        roots = c->state->root_count;
        G1_CHECK(rb_call(&c->scope, c->transaction, "call", 0, NULL, &result) == RB_EXCEPTION);
        c->tracker.stage = 0; ++*after;
        G1_CHECK(c->transaction_entries == 2);
        g1_idle(c, roots + 1); g1_message(&c->scope, result, "g1 transaction end");
        g1_number(c, "fault_ensures", 2); g1_number(c, "reader.call", *after);
        g1_number(c, "saved_tx.call", 17);
        g1_collect(c); g1_message(&c->scope, error, "out of memory");
    }
    g1_sharing(c, &c->scope, c->writer, c->reader, &c->graph, *after, 1);
    return points;
}
static void g1_phase_resume(g1_fixture *c, int64_t *n) {
    rb_fiber *fiber;
    g1_phase = "G resume relocated iteration / exactly-once normal ensures";
    *n += 2; g1_number(c, "fiber.resume(10)", *n); g1_suspended(c, 1, 1);
    *n += 3; g1_number(c, "fiber.resume(20)", *n); g1_suspended(c, 2, 2);
    g1_number(c, "fiber.resume(30)", *n);
    g1_number(c, "pause_ensures", 3); g1_number(c, "iteration_ensures", 3);
    g1_number(c, "fiber_ensures", 1); g1_number(c, "resume_total", 60);
    G1_CHECK(g1_value(&c->scope, g1_eval(&c->scope, "fiber.alive?", &c->graph)) == RB_FALSE);
    fiber = (rb_fiber *)rb_header_of(g1_value(&c->scope, c->fiber));
    G1_CHECK(fiber->status == RB_FIBER_DEAD && !fiber->frame_count && !fiber->cont_count && !fiber->value_count);
    G1_CHECK(!fiber->open_upvalues && !fiber->resumer);
    g1_collect(c); g1_number(c, "reader.call", *n);
}
static void g1_phase_transfers(g1_fixture *c, int64_t n) {
    static const char *const methods[] = {"boundary_break", "boundary_return", "boundary_raise"};
    static const char *const counters[] = {"break_inner", "break_outer", "return_inner", "return_outer", "raise_inner", "raise_outer"};
    rb_handle result; unsigned i;
    g1_phase = "H break / return / raise through protected foreign reentry";
    for (i = 0; i < 3; ++i) {
        uint32_t roots = c->state->root_count;
        rb_status status;
        c->bridge_kind = i;
        status = rb_call(&c->scope, c->subject, methods[i], 1, &c->graph, &result);
        if (i < 2) G1_CHECK(status == RB_OK && g1_integer(&c->scope, result) == n);
        else {
            G1_CHECK(status == RB_EXCEPTION); g1_exception(&c->scope, result, RB_CORE_RUNTIME_ERROR);
            g1_message(&c->scope, result, "g1 bridge raise");
        }
        G1_CHECK(c->bridge_seen[i] == 1); g1_idle(c, roots + 1);
        g1_number(c, counters[i * 2], 1); g1_number(c, counters[i * 2 + 1], 1);
    }
    g1_number(c, "break_after", 1); g1_number(c, "reader.call", n);
    g1_number(c, "writer.call(0)", n); g1_same_site(c);
}
static void g1_phase_direct_yield(g1_fixture *c, int64_t n) {
    rb_handle result; rb_array *values;
    g1_phase = "I replace Proc#call / direct yielding remains independent";
    g1_top_eval(c, "eval('class Proc; def call(); 900; end; end')");
    result = g1_eval(&c->scope,
        "begin; explicit_result=reader.call; yielded=subject.emit(n) { |x| n=x+1 }; "
        "stream.each { |x| n=n+x }; [explicit_result,yielded,n]; "
        "ensure; direct_ensures=direct_ensures+1; end", &c->graph);
    G1_CHECK(rb_type(g1_value(&c->scope, result), RB_T_ARRAY));
    values = (rb_array *)rb_header_of(g1_value(&c->scope, result));
    G1_CHECK(values->length == 3 && values->items[0] == rb_fixnum(900));
    G1_CHECK(values->items[1] == rb_fixnum(n + 1) && values->items[2] == rb_fixnum(n + 7));
    g1_number(c, "direct_ensures", 1); g1_number(c, "n", n + 7);
    g1_collect(c);
    g1_sharing(c, &c->scope, c->writer, c->reader, &c->graph, n + 7, 1);
    g1_same_site(c);
    G1_CHECK(((rb_method *)rb_header_of(g1_value(&c->scope, c->old_secret)))->code != NULL);
    g1_idle(c, c->state->root_count);
}

static size_t g1_trial(size_t failure) {
    g1_fixture c = {0}; rb_config config = {g1_allocate, &c.tracker, 32u * 1024u * 1024u};
    size_t points; int64_t n;
    g1_fault_point = failure; g1_phase = "setup"; c.failure_offset = failure;
    G1_CHECK(rb_open(&config, &c.state) == RB_OK);
    c.tracker.state = c.state; c.state->flags |= RB_STRESS;
    G1_CHECK(rb_scope_open(c.state, &c.scope) == RB_OK);
#define G1_NATIVE(name, function) G1_CHECK(rb_define_native(c.state, name, function, &c) == RB_OK)
    G1_NATIVE("g1_open_observer", g1_open_observer); G1_NATIVE("g1_closed_observer", g1_closed_observer);
    G1_NATIVE("g1_active_observer", g1_active_observer); G1_NATIVE("g1_scan_observer", g1_scan_observer);
    G1_NATIVE("g1_reentry", g1_reentry); G1_NATIVE("g1_arm", g1_arm);
    G1_NATIVE("g1_stage", g1_stage); G1_NATIVE("g1_pressure", g1_pressure); G1_NATIVE("g1_bridge", g1_bridge);
#undef G1_NATIVE
    g1_top_eval(&c, g1_session_source); g1_define_pressure(&c);
    g1_phase_active(&c); g1_phase_escape_dispatch(&c); g1_phase_suspend(&c);
    points = g1_phase_fault(&c, &n);
    g1_phase_resume(&c, &n); g1_phase_transfers(&c, n); g1_phase_direct_yield(&c, n);
    if (!failure) {
        G1_CHECK(n == 129);
        printf("G1 integrated graph: n=13/22/23/129/136; transaction allocations=%zu (%zu/%zu/%zu/%zu)\n",
               points, c.tracker.stage_attempts[1], c.tracker.stage_attempts[2],
               c.tracker.stage_attempts[3], c.tracker.stage_attempts[4]);
    }
    G1_CHECK(rb_scope_close(&c.scope) == RB_OK);
    G1_CHECK(c.state->gc.allocated_bytes == c.tracker.bytes);
    c.tracker.no_positive = 1; rb_close(c.state);
    G1_CHECK(c.tracker.bytes == 0 && c.tracker.blocks == 0);
    return points;
}

void rb_test_g1_acceptance(void) {
    size_t points = g1_trial(0), point;
    for (point = 1; point <= points; ++point) (void)g1_trial(point);
    printf("G1 acceptance scenario: baseline + %zu persistent transaction failures, full recovery/resume, no leaks: passed\n", points);
}
