#include "../src/rb_internal.h"
#include "../tools/test_align.h"
#include <stdio.h>

#define GF_CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); \
} } while (0)

typedef union gf_allocation {
    rb_test_alignment alignment;
    struct { size_t bytes; } data;
} gf_allocation;
typedef struct gf_tracker {
    size_t bytes, positive, moves, fail_at;
    int no_positive;
} gf_tracker;

/* Every resize moves, every uninitialized byte is poisoned, and failure remains
   enabled until explicitly reset. GC checks count attempts, not just successes. */
static void *gf_allocate(void *context, void *old, size_t before, size_t after) {
    gf_tracker *t = context;
    gf_allocation *a = old ? (gf_allocation *)old - 1 : NULL, *b;
    if (a) GF_CHECK(a->data.bytes == before);
    else GF_CHECK(before == 0);
    if (!after) {
        if (a) { t->bytes -= before; memset(old, 0xa5, before); free(a); }
        return NULL;
    }
    GF_CHECK(!t->no_positive);
    ++t->positive;
    if (t->fail_at && t->positive >= t->fail_at) return NULL;
    GF_CHECK(after <= SIZE_MAX - sizeof(*b));
    b = malloc(sizeof(*b) + after); GF_CHECK(b);
    b->data.bytes = after; memset(b + 1, 0xcd, after);
    if (a) {
        memcpy(b + 1, old, before < after ? before : after);
        memset(old, 0xa5, before); free(a); ++t->moves;
    }
    t->bytes = t->bytes - before + after;
    return b + 1;
}
static rb_state *gf_open(gf_tracker *t) {
    rb_config config = {gf_allocate, t, 32u * 1024u * 1024u};
    rb_state *s;
    GF_CHECK(rb_open(&config, &s) == RB_OK);
    GF_CHECK(s->gc.allocated_bytes == t->bytes);
    return s;
}
static void gf_close(rb_state *s, gf_tracker *t) {
    GF_CHECK(s->gc.allocated_bytes == t->bytes);
    rb_close(s); GF_CHECK(t->bytes == 0);
}
static rb_handle gf_root(rb_handle_scope *scope, rb_value value) {
    rb_handle h;
    GF_CHECK(rb_handle_push(scope, value, &h) == RB_OK);
    return h;
}
static rb_value gf_value(rb_handle_scope *scope, rb_handle h) {
    rb_value value;
    GF_CHECK(rb_handle_get(scope, h, &value) == RB_OK);
    return value;
}
static rb_header *gf_object(rb_state *s) {
    rb_header *h = rb_object_new(s, RB_T_OBJECT, sizeof(*h), RB_CORE_COUNT);
    GF_CHECK(h); return h;
}
static int gf_live(rb_state *s, uintptr_t address) {
    rb_header *h;
    for (h = s->gc.objects; h; h = h->alloc_next) if ((uintptr_t)h == address) return 1;
    for (h = s->gc.unswept; h; h = h->alloc_next) if ((uintptr_t)h == address) return 1;
    return 0;
}
static void gf_step(rb_state *s, gf_tracker *t) {
    size_t before = t->positive;
    t->no_positive = 1; rb_gc_step(s, 1); t->no_positive = 0;
    GF_CHECK(t->positive == before && s->gc.allocated_bytes == t->bytes);
}
static void gf_begin(rb_state *s, gf_tracker *t) {
    GF_CHECK(s->gc.phase == RB_GC_IDLE);
    s->gc.debt = 4096; gf_step(s, t);
    GF_CHECK(s->gc.phase == RB_GC_ROOTS);
}
static void gf_finish(rb_state *s, gf_tracker *t) {
    unsigned steps = 0;
    while (s->gc.phase != RB_GC_IDLE) { GF_CHECK(++steps < 1000000); gf_step(s, t); }
    GF_CHECK(!s->gc.gray && !s->gc.active && !s->gc.remembered && !s->gc.unswept);
    GF_CHECK(!s->gc.overflow && !s->gc.recovery);
}
static void gf_collect(rb_state *s, gf_tracker *t) {
    gf_begin(s, t); gf_finish(s, t);
}
#define GF_UNTIL(s, t, condition) do { unsigned gf_steps = 0; \
    while (!(condition)) { GF_CHECK(rb_gc_marking(s)); \
        GF_CHECK(++gf_steps < 1000000); gf_step((s), (t)); } \
} while (0)

static void gf_queue(rb_state *s) {
    rb_header *h;
    unsigned count = 0;
    for (h = s->gc.gray; h; h = h->gc_next) {
        GF_CHECK(++count < 100000);
        GF_CHECK(h != s->gc.active && h->epoch == s->gc.epoch);
        GF_CHECK(h->color == RB_GRAY && (h->flags & RB_GC_QUEUED));
    }
    if (s->gc.active) {
        GF_CHECK(s->gc.active->color == RB_GRAY && !s->gc.active->gc_next);
        GF_CHECK(!(s->gc.active->flags & RB_GC_QUEUED));
    }
}
static rb_array *gf_array(rb_state *s, uint32_t size) {
    rb_array *a = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*a), RB_CORE_ARRAY);
    uint32_t i;
    GF_CHECK(a);
    a->items = rb_mem(s, NULL, 0, (size_t)size * sizeof(*a->items)); GF_CHECK(a->items);
    for (i = 0; i < size; ++i) a->items[i] = RB_NIL;
    a->length = a->capacity = size;
    return a;
}
static rb_code *gf_code(rb_handle_scope *scope, const char *prefix, uint32_t locals,
                        uint32_t slots, uint32_t conts) {
    rb_state *s = scope->state;
    rb_code *c = (rb_code *)rb_object_new(s, RB_T_CODE, sizeof(*c), RB_CORE_COUNT);
    uint32_t i;
    GF_CHECK(c); (void)gf_root(scope, rb_heap_value(c));
    if (locals) {
        c->local_names = rb_mem(s, NULL, 0, (size_t)locals * sizeof(*c->local_names));
        GF_CHECK(c->local_names);
        for (i = 0; i < locals; ++i) c->local_names[i] = RB_NIL;
        c->local_count = locals;
        for (i = 0; i < locals; ++i) {
            char name[80]; rb_value symbol;
            int n = snprintf(name, sizeof(name), "%s_%u", prefix, (unsigned)i);
            GF_CHECK(n > 0 && (size_t)n < sizeof(name));
            symbol = rb_intern(s, name, (size_t)n); GF_CHECK(symbol != RB_UNDEF);
            rb_gc_store(s, &c->h, &c->local_names[i], symbol);
        }
    }
    c->register_count = slots; c->unwind_reserve = conts;
    return c;
}
static void gf_push(rb_state *s, rb_code *code, rb_env *outer) {
    rb_target home = {0, 0};
    GF_CHECK(rb_push_code(s, code, outer, NULL, s->core[RB_CORE_TOP_SELF], home,
                          0, 0, RB_NO_INDEX) == RB_OK);
}
static void gf_pop(rb_state *s) {
    rb_fiber *f = s->current;
    rb_frame r;
    GF_CHECK(f->frame_count);
    r = f->frames[f->frame_count - 1]; rb_close_upvalues(s, f->frame_count - 1);
    f->value_count = r.base; f->cont_count = r.unwind_base; --f->frame_count;
}

/* Private invariant traces: these construct machine records and deliberately
   control scan boundaries. They do not claim additional source-language syntax. */
static void gf_mutations(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    rb_array *a, *born; rb_table *ivars;
    rb_header *children[7]; uintptr_t addresses[7];
    rb_value name; rb_header *pair_child; uintptr_t pair_address; uint32_t symbol;
    rb_handle hole; unsigned i; size_t before;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    a = gf_array(s, 16); (void)gf_root(&scope, rb_heap_value(a)); hole = gf_root(&scope, RB_NIL);
    ivars = rb_table_new(s,RB_TABLE_PAIRS); GF_CHECK(ivars);
    GF_CHECK(rb_pairs_reserve(s,ivars,1)==RB_OK);
    name=rb_intern(s,"gf_pair_key",11); GF_CHECK(rb_is_symbol(name)); symbol=rb_symbol_index(name);
    pair_child=gf_object(s); pair_address=(uintptr_t)pair_child;
    for (i = 0; i < 7; ++i) { children[i] = gf_object(s); addresses[i] = (uintptr_t)children[i]; }
    gf_begin(s, &t);
    GF_UNTIL(s, &t, s->gc.active == &a->h && s->gc.scan_cursor >= 6);
    before = t.positive; t.no_positive = 1;
    rb_gc_store(s, &a->h, &a->items[0], rb_heap_value(children[0]));
    rb_gc_link(s, &a->h, &ivars->h); a->h.ivars = ivars;
    rb_root_store(s, &s->roots[hole.index].value, rb_heap_value(children[5]));
    GF_CHECK(children[0]->epoch == s->gc.epoch && children[5]->epoch == s->gc.epoch);
    /* A bulk move behind the active cursor requires emergency recovery. */
    a->items[1] = rb_heap_value(children[1]); rb_gc_rescan(s, &a->h);
    GF_CHECK(s->gc.overflow); t.no_positive = 0;
    gf_step(s, &t); GF_CHECK(s->gc.recovery);
    a->items[2] = rb_heap_value(children[2]); rb_gc_rescan(s, &a->h);
    GF_CHECK(s->gc.overflow); gf_queue(s);
    GF_UNTIL(s, &t, a->h.color == RB_BLACK);
    t.no_positive = 1;
    rb_gc_store(s, &a->h, &a->items[3], rb_heap_value(children[3]));
    a->items[4] = rb_heap_value(children[4]); rb_gc_rescan(s, &a->h); rb_gc_rescan(s, &a->h);
    t.no_positive = 0; gf_queue(s); GF_CHECK(t.positive == before);
    born = gf_array(s, 2);
    GF_CHECK(born->h.epoch == s->gc.epoch && born->h.color == RB_BLACK);
    before = t.positive; t.no_positive = 1;
    rb_gc_store(s, &born->h, &born->items[0], rb_heap_value(children[6]));
    rb_gc_store(s, &a->h, &a->items[6], rb_heap_value(born));
    t.no_positive = 0;
    GF_UNTIL(s,&t,ivars->h.epoch==s->gc.epoch && ivars->h.color==RB_BLACK);
    GF_CHECK(s->symbols[symbol].name->epoch!=s->gc.epoch && pair_child->epoch!=s->gc.epoch);
    t.no_positive=1; GF_CHECK(rb_table_set(s,ivars,name,rb_heap_value(pair_child))==RB_OK); t.no_positive=0;
    GF_CHECK(s->symbols[symbol].name->epoch==s->gc.epoch && pair_child->epoch==s->gc.epoch);
    gf_finish(s, &t); gf_collect(s,&t); GF_CHECK(t.positive == before);
    GF_CHECK(gf_live(s,pair_address) && s->symbols[symbol].name && rb_table_get(ivars,name)==rb_heap_value(pair_child));
    for (i = 0; i < 7; ++i) GF_CHECK(gf_live(s, addresses[i]));
    GF_CHECK(a->h.ivars == ivars && born->items[0] == rb_heap_value(children[6]));
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_collect(s, &t); gf_close(s, &t);
}

static void gf_remembered_registers(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    rb_fiber *main = s->current, *parked;
    rb_code *code; rb_value fiber, name, late_name;
    rb_header *behind, *parked_child, *late, *rescanned;
    uintptr_t behind_address, parked_address, late_address, old_values;
    uint32_t name_slot, late_name_slot, base;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    code = gf_code(&scope, "remembered", 4, 16, 0);
    gf_push(s, code, NULL);
    base = main->frames[0].base;
    fiber = rb_fiber_new(s, RB_NIL);
    GF_CHECK(rb_type(fiber, RB_T_FIBER));
    (void)gf_root(&scope, fiber);
    parked = (rb_fiber *)rb_header_of(fiber);
    s->current = parked; gf_push(s, code, NULL);
    parked->status = RB_FIBER_SUSPENDED; s->current = main;
    behind = gf_object(s); parked_child = gf_object(s); late = gf_object(s); rescanned = gf_object(s);
    behind_address = (uintptr_t)behind; parked_address = (uintptr_t)parked_child;
    late_address = (uintptr_t)late;
    name = rb_intern(s, "gf_remembered_mark", sizeof("gf_remembered_mark")-1);
    late_name = rb_intern(s, "gf_remembered_remark", sizeof("gf_remembered_remark")-1);
    GF_CHECK(rb_is_symbol(name) && rb_is_symbol(late_name));
    name_slot = rb_symbol_index(name); late_name_slot = rb_symbol_index(late_name);

    gf_begin(s, &t);
    GF_CHECK(main->h.epoch != s->gc.epoch);
    rb_register_store(s, main, base+3, rb_heap_value(behind));
    GF_CHECK(!s->gc.remembered); /* A white Fiber will be scanned from its start. */
    rb_register_store(s, main, base+3, RB_NIL);
    GF_UNTIL(s, &t, s->gc.active == &main->h && s->gc.scan_cursor >= 16);
    GF_CHECK(s->gc.phase == RB_GC_MARK);
    t.no_positive = 1;
    rb_register_store(s, main, base, rb_fixnum(42));
    GF_CHECK(!s->gc.remembered);
    rb_register_store(s, main, base, rb_heap_value(behind));
    rb_local_set(s, 0, 1, name);
    GF_CHECK(s->gc.remembered == main && !main->remembered_next && (main->h.flags & RB_FIBER_REMEMBERED));
    GF_CHECK(behind->epoch != s->gc.epoch && s->symbols[name_slot].name->epoch != s->gc.epoch);
    t.no_positive = 0;
    old_values = (uintptr_t)main->values;
    GF_CHECK(rb_stack_reserve(s,main->value_capacity+1,main->frame_count,main->cont_count) == RB_OK);
    GF_CHECK((uintptr_t)main->values != old_values && s->gc.remembered == main);

    GF_UNTIL(s, &t, main->h.color == RB_BLACK && parked->h.epoch == s->gc.epoch && parked->h.color == RB_BLACK);
    GF_CHECK(s->gc.phase == RB_GC_MARK);
    t.no_positive = 1;
    s->current = parked; rb_local_set(s, 0, 0, rb_heap_value(rescanned)); s->current = main;
    rb_gc_rescan(s, &parked->h);
    gf_queue(s);
    GF_CHECK(s->gc.remembered == parked && parked->remembered_next == main && !main->remembered_next);
    t.no_positive = 0;
    GF_UNTIL(s, &t, parked->h.color == RB_BLACK);
    GF_CHECK(rescanned->epoch == s->gc.epoch && parked_child->epoch != s->gc.epoch);
    /* This replacement must survive via the remembered list even though
     * the ordinary gray scan of the parked Fiber has already finished. */
    s->current = parked; rb_local_set(s, 0, 0, rb_heap_value(parked_child)); s->current = main;

    GF_UNTIL(s, &t, s->gc.phase == RB_GC_REMARK && s->gc.active == &main->h && s->gc.scan_cursor >= 16);
    GF_CHECK(behind->epoch == s->gc.epoch && s->symbols[name_slot].name->epoch == s->gc.epoch);
    GF_CHECK(parked_child->epoch == s->gc.epoch);
    t.no_positive = 1;
    rb_register_store(s, main, base, rb_heap_value(late));
    rb_local_set(s, 0, 1, late_name);
    GF_CHECK(late->epoch == s->gc.epoch && s->symbols[late_name_slot].name->epoch == s->gc.epoch);
    GF_CHECK(!s->gc.remembered && !(main->h.flags & RB_FIBER_REMEMBERED));
    t.no_positive = 0;
    gf_finish(s, &t);
    GF_CHECK(!main->remembered_next && !parked->remembered_next && !(parked->h.flags & RB_FIBER_REMEMBERED));
    GF_CHECK(gf_live(s, behind_address) && gf_live(s, parked_address) && gf_live(s, late_address));

    gf_collect(s, &t);
    GF_CHECK(!gf_live(s, behind_address) && !s->symbols[name_slot].name);
    GF_CHECK(gf_live(s, parked_address) && gf_live(s, late_address) && s->symbols[late_name_slot].name);
    s->current = parked; gf_pop(s);
    s->current = main; gf_pop(s);
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_collect(s, &t); gf_close(s, &t);
}

static void gf_born_fiber(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    rb_fiber *main = s->current, *born; rb_value fiber;
    rb_code *code; rb_header *child; uintptr_t address;
    GF_CHECK(rb_scope_open(s,&scope) == RB_OK);
    code = gf_code(&scope,"remembered_born",1,4,0);
    child = gf_object(s); address = (uintptr_t)child;
    gf_begin(s,&t); GF_UNTIL(s,&t,s->gc.phase == RB_GC_MARK);
    fiber = rb_fiber_new(s,RB_NIL); GF_CHECK(rb_type(fiber,RB_T_FIBER));
    (void)gf_root(&scope,fiber);
    born = (rb_fiber *)rb_header_of(fiber);
    GF_CHECK(born->h.epoch == s->gc.epoch && born->h.color == RB_BLACK);
    s->current = born; gf_push(s,code,NULL);
    rb_local_set(s,0,0,rb_heap_value(child));
    GF_CHECK(s->gc.remembered == born && child->epoch != s->gc.epoch);
    born->status = RB_FIBER_SUSPENDED; s->current = main;
    gf_finish(s,&t);
    GF_CHECK(gf_live(s,address) && !born->remembered_next && !(born->h.flags & RB_FIBER_REMEMBERED));
    s->current = born; gf_pop(s); s->current = main;
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_collect(s,&t); gf_close(s,&t);
}

static void gf_open_register_publication(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    rb_fiber *f = s->current; rb_handle keep; rb_value name;
    rb_code *code; rb_header *child; uint32_t symbol;
    GF_CHECK(rb_scope_open(s,&scope) == RB_OK);
    code = gf_code(&scope,"open_register",1,4,0); gf_push(s,code,NULL);
    GF_CHECK(rb_capture_local(s,0,0,&keep) == RB_OK);
    GF_CHECK(f->frames[0].env->cells[0]->state == RB_UV_OPEN);
    child = gf_object(s);
    name = rb_intern(s,"gf_open_register_name",sizeof("gf_open_register_name")-1);
    GF_CHECK(rb_is_symbol(name)); symbol = rb_symbol_index(name);
    gf_begin(s,&t);
    GF_UNTIL(s,&t,s->gc.phase == RB_GC_MARK && f->h.epoch == s->gc.epoch && f->h.color == RB_BLACK);
    GF_CHECK(child->epoch != s->gc.epoch && s->symbols[symbol].name->epoch != s->gc.epoch);
    t.no_positive = 1;
    rb_local_set(s,0,0,rb_heap_value(child));
    GF_CHECK(child->epoch == s->gc.epoch && !s->gc.remembered);
    rb_local_set(s,0,0,name);
    GF_CHECK(s->symbols[symbol].name->epoch == s->gc.epoch && !s->gc.remembered);
    t.no_positive = 0;
    gf_finish(s,&t); gf_pop(s);
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_collect(s,&t); gf_close(s,&t);
}

static void gf_remark(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    rb_handle first, second; rb_header *a, *b, *c;
    uintptr_t aa, ba, ca;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    first = gf_root(&scope, RB_NIL); second = gf_root(&scope, RB_NIL);
    a = gf_object(s); b = gf_object(s); c = gf_object(s);
    aa = (uintptr_t)a; ba = (uintptr_t)b; ca = (uintptr_t)c;
    gf_begin(s, &t); GF_UNTIL(s, &t, s->gc.phase == RB_GC_MARK);
    rb_root_store(s, &s->roots[first.index].value, rb_heap_value(a));
    GF_CHECK(a->epoch == s->gc.epoch);
    GF_UNTIL(s, &t, s->gc.phase == RB_GC_REMARK);
    GF_CHECK(b->epoch != s->gc.epoch);
    /* Seed a root directly to isolate REMARK enumeration from insertion shading. */
    s->roots[second.index].value = rb_heap_value(b);
    GF_UNTIL(s, &t, s->gc.root_cursor > RB_CORE_COUNT + 4u + first.index);
    rb_root_store(s, &s->roots[first.index].value, rb_heap_value(c));
    GF_CHECK(c->epoch == s->gc.epoch);
    gf_finish(s, &t);
    GF_CHECK(gf_live(s, aa) && gf_live(s, ba) && gf_live(s, ca));
    gf_collect(s, &t); GF_CHECK(!gf_live(s, aa) && gf_live(s, ba) && gf_live(s, ca));
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_close(s, &t);
}

static void gf_fiber_truncation(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    rb_code *code; rb_fiber *f = s->current;
    rb_header *marker, *saved, *discarded; uintptr_t saved_address, discarded_address;
    size_t moves;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    code = gf_code(&scope, "gc_frame", 0, 32, 1); gf_push(s, code, NULL); gf_push(s, code, NULL);
    marker = gf_object(s); saved = gf_object(s); discarded = gf_object(s);
    saved_address = (uintptr_t)saved; discarded_address = (uintptr_t)discarded;
    rb_gc_store(s, &f->h, &f->frames[0].keywords, rb_heap_value(marker));
    rb_root_store(s, &f->continuations[0].pending.value, rb_heap_value(saved));
    rb_root_store(s, &f->continuations[1].pending.value, rb_heap_value(discarded));
    f->continuations[0].kind = RB_C_ENSURE; f->continuations[0].pending.kind = RB_X_RAISE;
    gf_begin(s, &t);
    GF_UNTIL(s, &t, marker->epoch == s->gc.epoch);
    GF_CHECK(s->gc.active == &f->h && saved->epoch != s->gc.epoch);
    moves = t.moves;
    GF_CHECK(rb_stack_reserve(s, f->value_capacity + 1, f->frame_capacity + 1, f->cont_capacity + 1) == RB_OK);
    GF_CHECK(t.moves == moves + 3);
    t.no_positive = 1; gf_pop(s); t.no_positive = 0;
    GF_CHECK(f->frame_count == 1 && f->cont_count == 1 && f->value_count == 32);
    gf_finish(s, &t);
    GF_CHECK(gf_live(s, saved_address) && !gf_live(s, discarded_address));
    GF_CHECK(f->continuations[0].pending.value == rb_heap_value(saved));
    gf_pop(s); GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_collect(s, &t); gf_close(s, &t);
}

static void gf_unlink_barriers(void) {
    unsigned middle;
    for (middle = 0; middle < 2; ++middle) {
        gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope, scratch;
        rb_code *code; rb_upvalue *tail, *removed; rb_handle h;
        rb_fiber *f = s->current; size_t before;
        GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
        code = gf_code(&scope, "gc_open", 2, 8, 1);
        gf_push(s, code, NULL); gf_push(s, code, NULL);
        GF_CHECK(!f->frames[0].env->cells && !f->frames[1].env->cells);
        rb_local_set(s, 0, 0, rb_fixnum(17)); rb_local_set(s, 1, 0, rb_fixnum(29));
        GF_CHECK(rb_scope_open(s, &scratch) == RB_OK);
        GF_CHECK(rb_capture_local(s, 0, 0, &h) == RB_OK);
        tail = (rb_upvalue *)rb_header_of(gf_value(&scratch, h));
        GF_CHECK(rb_capture_local(s, 1, 0, &h) == RB_OK);
        removed = (rb_upvalue *)rb_header_of(gf_value(&scratch, h));
        if (middle) GF_CHECK(rb_capture_local(s, 0, 1, &h) == RB_OK);
        GF_CHECK(rb_scope_close(&scratch) == RB_OK);
        gf_begin(s, &t);
        GF_UNTIL(s, &t, f->h.epoch == s->gc.epoch && f->h.color == RB_BLACK);
        GF_CHECK(tail->h.epoch != s->gc.epoch);
        before = t.positive; t.no_positive = 1;
        rb_close_upvalues(s, 1);
        GF_CHECK(tail->h.epoch == s->gc.epoch);
        GF_CHECK(removed->state == RB_UV_CLOSED && !removed->owner && !removed->open_next);
        GF_CHECK(rb_local_get(s, 1, 0) == rb_fixnum(29));
        GF_CHECK(f->values[f->frames[1].base] == RB_NIL);
        t.no_positive = 0; gf_finish(s, &t); GF_CHECK(t.positive == before);
        gf_pop(s); gf_pop(s); GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_close(s, &t);
    }
}

static void gf_suspended_environment(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    rb_fiber *f; rb_code *outer_code, *inner_code; rb_env *outer;
    rb_handle cell, binding; rb_upvalue *u; rb_value value, saved;
    uintptr_t fiber_address, saved_address, value_address;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    outer_code = gf_code(&scope, "gc_suspended", 1, 8, 1);
    inner_code = gf_code(&scope, "gc_materialize", 0, 8, 1);
    f = (rb_fiber *)rb_object_new(s, RB_T_FIBER, sizeof(*f), RB_CORE_FIBER); GF_CHECK(f);
    f->identity = ++s->next_identity; f->status = RB_FIBER_SUSPENDED;
    f->exception = f->entry_proc = f->storage = f->transfer.value = RB_NIL;
    f->request.receiver = f->request.selector = f->request.block = f->request.keywords = RB_NIL;
    fiber_address = (uintptr_t)f;
    rb_publish(s, &f->h); s->current = f; gf_push(s, outer_code, NULL);
    outer = f->frames[0].env;
    value = rb_string_new(s, "suspended local", 15); saved = rb_string_new(s, "pending ensure", 14);
    GF_CHECK(value != RB_UNDEF && saved != RB_UNDEF);
    value_address = (uintptr_t)rb_header_of(value); saved_address = (uintptr_t)rb_header_of(saved);
    rb_local_set(s, 0, 0, value); GF_CHECK(rb_capture_local(s, 0, 0, &cell) == RB_OK);
    u = (rb_upvalue *)rb_header_of(gf_value(&scope, cell));
    f->continuations[0].kind = RB_C_ENSURE; f->continuations[0].pending.kind = RB_X_RETURN;
    rb_root_store(s, &f->continuations[0].pending.value, saved);
    rb_publish(s, &s->main_fiber->h); s->current = s->main_fiber;
    /* The OPEN cell is the sole root path to this suspended fiber. */
    gf_collect(s, &t); gf_collect(s, &t);
    GF_CHECK(gf_live(s, fiber_address) && gf_live(s, saved_address) && gf_live(s, value_address));
    GF_CHECK(f->status == RB_FIBER_SUSPENDED && f->frame_count == 1 && f->cont_count == 1);
    GF_CHECK(f->continuations[0].pending.kind == RB_X_RETURN && u->owner == f);
    /* A closure invoked on another fiber still promotes all visible locals. */
    gf_push(s, inner_code, outer);
    GF_CHECK(rb_materialize_binding(s, 0, &binding) == RB_OK);
    GF_CHECK(u->state == RB_UV_CLOSED && !u->owner && !u->open_next && !f->open_upvalues);
    GF_CHECK(f->values[f->frames[0].base] == RB_NIL && u->closed == value);
    gf_pop(s); gf_collect(s, &t); gf_collect(s, &t);
    GF_CHECK(!gf_live(s, fiber_address) && !gf_live(s, saved_address) && gf_live(s, value_address));
    GF_CHECK(((rb_binding *)rb_header_of(gf_value(&scope, binding)))->env->outer == outer);
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_close(s, &t);
}

static void gf_symbols_and_metadata(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    rb_code *code; rb_value retained, dead, replacement, filename;
    rb_header *decoy; uintptr_t retained_address, dead_address, decoy_address;
    uint32_t slot, generation, retired;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    code = gf_code(&scope, "gc_metadata_local", 1, 1, 0);
    retained = code->local_names[0]; retained_address = (uintptr_t)s->symbols[rb_symbol_index(retained)].name;
    filename = rb_string_new(s, "gc-frame-source.rb", 18); GF_CHECK(filename != RB_UNDEF);
    code->constants = rb_mem(s, NULL, 0, sizeof(*code->constants)); GF_CHECK(code->constants);
    rb_gc_store(s, &code->h, &code->constants[0], filename); code->constant_count = 1;
    decoy = gf_object(s); decoy_address = (uintptr_t)decoy;
    code->metadata = rb_mem(s, NULL, 0, sizeof(rb_value)); GF_CHECK(code->metadata);
    code->metadata_bytes = sizeof(rb_value);
    { rb_value raw = rb_heap_value(decoy); memcpy(code->metadata, &raw, sizeof(raw)); }
    dead = rb_intern(s, "gc_weak_dead", 12); GF_CHECK(dead != RB_UNDEF);
    slot = rb_symbol_index(dead); generation = rb_symbol_generation(dead);
    dead_address = (uintptr_t)s->symbols[slot].name;
    gf_collect(s, &t);
    GF_CHECK(gf_live(s, retained_address) && !gf_live(s, dead_address) && !gf_live(s, decoy_address));
    GF_CHECK(rb_type(code->constants[0], RB_T_STRING));
    GF_CHECK(!s->symbols[slot].name && s->symbols[slot].generation == generation + 1);
    replacement = rb_intern(s, "gc_reused", 9); GF_CHECK(replacement != RB_UNDEF);
    GF_CHECK(rb_symbol_index(replacement) == slot && rb_symbol_generation(replacement) == generation + 1);
    gf_begin(s, &t);
    rb_gc_shade_value(s, dead);
    rb_gc_shade_value(s, rb_symbol(UINT32_MAX, 1));
    GF_CHECK(s->symbols[slot].name->epoch != s->gc.epoch);
    gf_finish(s, &t); GF_CHECK(!s->symbols[slot].name);
    /* Exhausted generations are retired rather than put back on the free list. */
    replacement = rb_intern(s, "gc_retire", 9); GF_CHECK(replacement != RB_UNDEF);
    retired = rb_symbol_index(replacement); s->symbols[retired].generation = 0xffffffu;
    gf_collect(s, &t);
    GF_CHECK(!s->symbols[retired].name && s->symbols[retired].generation == 0xffffffu);
    replacement = rb_intern(s, "gc_after_retire", 15); GF_CHECK(replacement != RB_UNDEF);
    GF_CHECK(rb_symbol_index(replacement) != retired);
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_collect(s, &t);
    GF_CHECK(!gf_live(s, retained_address)); gf_close(s, &t);
}

static void gf_lexical_block_edge(void) {
    gf_tracker t={0}; rb_state *s=gf_open(&t); rb_handle_scope scope;
    rb_proc *closure, *block;
    rb_value marker; uintptr_t block_address, marker_address;
    GF_CHECK(rb_scope_open(s,&scope)==RB_OK);
    closure=(rb_proc *)rb_object_new(s,RB_T_PROC,sizeof(*closure),RB_CORE_PROC);
    block=(rb_proc *)rb_object_new(s,RB_T_PROC,sizeof(*block),RB_CORE_PROC);
    GF_CHECK(closure && block);
    closure->self=closure->block=block->self=block->block=RB_NIL;
    (void)gf_root(&scope,rb_heap_value(closure));
    marker=rb_string_new(s,"lexical block",13); GF_CHECK(marker!=RB_UNDEF);
    block_address=(uintptr_t)block; marker_address=(uintptr_t)rb_header_of(marker);
    rb_gc_store(s,&block->h,&block->self,marker);
    rb_gc_store(s,&closure->h,&closure->block,rb_heap_value(block));
    gf_collect(s,&t); gf_collect(s,&t);
    GF_CHECK(gf_live(s,block_address) && gf_live(s,marker_address));
    rb_gc_store(s,&closure->h,&closure->block,RB_NIL);
    gf_collect(s,&t);
    GF_CHECK(!gf_live(s,block_address) && !gf_live(s,marker_address));
    GF_CHECK(rb_scope_close(&scope)==RB_OK); gf_close(s,&t);
}

static void gf_reserve_failures(void) {
    unsigned fail;
    for (fail = 1; fail <= 3; ++fail) {
        gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
        rb_code *code; rb_handle cell; rb_fiber *f = s->current;
        uint32_t values, frames, conts; uint64_t invocation;
        GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
        code = gf_code(&scope, "gc_resize", 1, 8, 1); gf_push(s, code, NULL);
        rb_local_set(s, 0, 0, rb_fixnum(41)); GF_CHECK(rb_capture_local(s, 0, 0, &cell) == RB_OK);
        rb_root_store(s, &f->continuations[0].pending.value, gf_value(&scope, cell));
        values = f->value_capacity + 1; frames = f->frame_capacity + 1; conts = f->cont_capacity + 1;
        gf_begin(s, &t);
        GF_UNTIL(s, &t, s->gc.active == &f->h && s->gc.scan_cursor >= 14);
        invocation = f->frames[0].invocation; t.fail_at = t.positive + fail;
        GF_CHECK(rb_stack_reserve(s, values, frames, conts) == RB_OOM);
        GF_CHECK(f->frame_count == 1 && f->value_count == 8 && f->cont_count == 1);
        GF_CHECK(f->frames[0].invocation == invocation && rb_local_get(s, 0, 0) == rb_fixnum(41));
        GF_CHECK(s->pending_error == s->core[RB_CORE_OOM]);
        gf_finish(s, &t); gf_collect(s, &t);
        t.fail_at = 0;
        GF_CHECK(rb_stack_reserve(s, values, frames, conts) == RB_OK);
        rb_local_set(s, 0, 0, rb_fixnum(42));
        t.no_positive = 1; rb_close_upvalues(s, 0); t.no_positive = 0;
        GF_CHECK(((rb_upvalue *)rb_header_of(gf_value(&scope, cell)))->closed == rb_fixnum(42));
        gf_pop(s); GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_close(s, &t);
    }
}

static void gf_symbol_reintern(void) {
    gf_tracker t={0}; rb_state *s=gf_open(&t); rb_handle_scope scope;
    rb_value symbol, revived; rb_handle root;
    uint32_t slot; size_t before; uintptr_t address;
    GF_CHECK(rb_scope_open(s,&scope)==RB_OK);
    root=gf_root(&scope,RB_NIL);
    symbol=rb_intern(s,"gc_reintern_name",16); GF_CHECK(symbol!=RB_UNDEF);
    slot=rb_symbol_index(symbol); address=(uintptr_t)s->symbols[slot].name;
    gf_begin(s,&t);
    GF_UNTIL(s,&t,s->gc.phase==RB_GC_SWEEP);
    GF_CHECK(s->symbols[slot].name && s->symbols[slot].name->epoch!=s->gc.epoch);
    before=t.positive; t.no_positive=1;
    revived=rb_intern(s,"gc_reintern_name",16);
    rb_root_store(s,&s->roots[root.index].value,revived);
    t.no_positive=0;
    GF_CHECK(revived==symbol && t.positive==before);
    gf_finish(s,&t);
    GF_CHECK(gf_live(s,address) && s->symbols[slot].name);
    gf_collect(s,&t);
    GF_CHECK(gf_live(s,address) && gf_value(&scope,root)==symbol);
    GF_CHECK(rb_scope_close(&scope)==RB_OK); gf_collect(s,&t);
    GF_CHECK(!s->symbols[slot].name); gf_close(s,&t);
}

static size_t gf_promotion_failures(void) {
    size_t fail, points = 0;
    for (fail = 0; fail == 0 || fail <= points; ++fail) {
        gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
        rb_code *code; rb_handle cell, result; rb_env *outer; rb_value binding = RB_UNDEF;
        rb_status status; size_t before; uint32_t frame, local;
        GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
        code = gf_code(&scope, "gc_promote", 3, 8, 2); result = gf_root(&scope, RB_NIL);
        gf_push(s, code, NULL); outer = s->current->frames[0].env; gf_push(s, code, outer);
        for (frame = 0; frame < 2; ++frame) for (local = 0; local < 3; ++local)
            rb_local_set(s, frame, local, rb_fixnum(10 * frame + local));
        GF_CHECK(rb_capture_local(s, 0, 0, &cell) == RB_OK);
        gf_begin(s, &t);
        GF_UNTIL(s, &t, s->current->h.epoch == s->gc.epoch && s->current->h.color == RB_BLACK);
        before = t.positive; if (fail) t.fail_at = before + fail;
        status = rb_bind_value(s, 1, &binding);
        if (!fail) { GF_CHECK(status == RB_OK); points = t.positive - before; GF_CHECK(points > 3); }
        else GF_CHECK(status == RB_OOM && binding == RB_UNDEF);
        if (status == RB_OK) rb_root_store(s, &s->roots[result.index].value, binding);
        GF_CHECK(s->current->frame_count == 2 && s->current->cont_count == 4);
        for (frame = 0; frame < 2; ++frame) for (local = 0; local < 3; ++local) {
            rb_env *e = s->current->frames[frame].env;
            rb_upvalue *u = e->cells ? e->cells[local] : NULL;
            GF_CHECK(rb_local_get(s, frame, local) == rb_fixnum(10 * frame + local));
            if (u && u->state == RB_UV_CLOSED) {
                GF_CHECK(!u->owner && !u->open_next);
                GF_CHECK(s->current->values[s->current->frames[frame].base + local] == RB_NIL);
            } else if (u) GF_CHECK(u->owner == s->current && u->invocation == s->current->frames[frame].invocation);
        }
        GF_CHECK(outer->cells[0] == (rb_upvalue *)rb_header_of(gf_value(&scope, cell)));
        t.no_positive = 1; gf_pop(s); gf_pop(s); t.no_positive = 0;
        GF_CHECK(!s->current->open_upvalues);
        /* Recovery also scans unpublished BLACK records left by failed construction. */
        s->gc.overflow = 1; gf_finish(s, &t); gf_collect(s, &t);
        t.fail_at = 0; rb_root_store(s, &s->pending_error, RB_NIL);
        gf_push(s, code, NULL); rb_local_set(s, 0, 0, rb_fixnum(99));
        GF_CHECK(rb_local_get(s, 0, 0) == rb_fixnum(99)); gf_pop(s);
        GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_close(s, &t);
    }
    return points;
}

static size_t gf_binding_name_failures(void) {
    size_t fail, points = 0;
    for (fail = 0; fail == 0 || fail <= points; ++fail) {
        gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
        rb_code *code; rb_binding *b; rb_upvalue *existing; rb_value old_name;
        rb_target home = {0, 0}; rb_status status; uint32_t i;
        size_t before; uint64_t identity, mutation;
        GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
        code = gf_code(&scope, "gc_new_binding", 4, 8, 1);
        b = (rb_binding *)rb_object_new(s, RB_T_BINDING, sizeof(*b), RB_CORE_BINDING); GF_CHECK(b);
        b->self = s->core[RB_CORE_TOP_SELF]; b->block = RB_NIL; (void)gf_root(&scope, rb_heap_value(b));
        b->dynamic_locals = rb_table_new(s,RB_TABLE_PAIRS); GF_CHECK(b->dynamic_locals);
        existing = (rb_upvalue *)rb_object_new(s, RB_T_UPVALUE, sizeof(*existing), RB_CORE_COUNT); GF_CHECK(existing);
        existing->state = RB_UV_CLOSED; existing->closed = rb_fixnum(73);
        old_name = rb_intern(s, "gc_existing_binding", 19); GF_CHECK(old_name != RB_UNDEF);
        GF_CHECK(rb_table_set(s, b->dynamic_locals, old_name, rb_heap_value(existing)) == RB_OK);
        b->names_version = 1; mutation = b->dynamic_locals->mutation;
        GF_CHECK(rb_stack_reserve(s, 16, 8, 8) == RB_OK);
        gf_begin(s, &t);
        GF_UNTIL(s, &t, b->h.epoch == s->gc.epoch && b->h.color == RB_BLACK);
        before = t.positive; identity = s->next_identity; if (fail) t.fail_at = before + fail;
        status = rb_push_code(s, code, NULL, b, b->self, home, 0, 0, RB_NO_INDEX);
        if (!fail) {
            GF_CHECK(status == RB_OK); points = t.positive - before; GF_CHECK(points >= 6);
            GF_CHECK(b->dynamic_locals->used == 5 && b->names_version == 5);
            for (i = 0; i < 4; ++i)
                GF_CHECK(rb_table_get(b->dynamic_locals, code->local_names[i]) ==
                         rb_heap_value(s->current->frames[0].env->cells[i]));
            gf_pop(s);
        } else {
            GF_CHECK(status == RB_OOM && s->current->frame_count == 0 && s->current->cont_count == 0);
            GF_CHECK(s->next_identity == identity && b->names_version == 1);
            GF_CHECK(b->dynamic_locals->used == 1 && b->dynamic_locals->mutation == mutation);
            for (i = 0; i < 4; ++i) GF_CHECK(rb_table_get(b->dynamic_locals, code->local_names[i]) == RB_UNDEF);
        }
        GF_CHECK(rb_table_get(b->dynamic_locals, old_name) == rb_heap_value(existing));
        GF_CHECK(existing->closed == rb_fixnum(73));
        s->gc.overflow = 1; gf_finish(s, &t); gf_collect(s, &t);
        t.fail_at = 0;
        GF_CHECK(rb_push_code(s, code, NULL, b, b->self, home, 0, 0, RB_NO_INDEX) == RB_OK);
        gf_pop(s); GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_close(s, &t);
    }
    return points;
}

static void gf_limits_and_debt(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    rb_code *code; rb_target home = {0, 0}; uint64_t identity; size_t before, limit; void *p;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    code = gf_code(&scope, "gc_limit", 0, UINT32_MAX, 0);
    before = t.positive; identity = s->next_identity;
    GF_CHECK(rb_push_code(s, code, NULL, NULL, RB_NIL, home, 0, 0, RB_NO_INDEX) == RB_LIMIT);
    GF_CHECK(t.positive == before && s->next_identity == identity && !s->current->frame_count);
    GF_CHECK(s->pending_error == RB_NIL);
    code->register_count = 1; s->next_identity = UINT64_MAX;
    GF_CHECK(rb_push_code(s, code, NULL, NULL, RB_NIL, home, 0, 0, RB_NO_INDEX) == RB_LIMIT);
    s->next_identity = identity;
    limit = s->heap_limit; s->heap_limit = (size_t)s->gc.allocated_bytes;
    GF_CHECK(rb_stack_reserve(s, 8, 8, 8) == RB_OOM && t.positive == before);
    GF_CHECK(s->pending_error == s->core[RB_CORE_OOM]); s->heap_limit = limit;
    s->gc.debt = UINT64_MAX - 1; p = rb_mem(s, NULL, 0, 8); GF_CHECK(p);
    GF_CHECK(s->gc.debt == UINT64_MAX); (void)rb_mem(s, p, 8, 0);
    gf_push(s, code, NULL); gf_pop(s);
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_collect(s, &t); gf_close(s, &t);
}

/* Source fixtures use only the existing subset. Expectations are hand-authored;
   no installed Ruby or other-language test generator is used. */
static rb_handle gf_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle result; rb_status status = rb_eval(scope, source, strlen(source), binding, &result);
    if (status != RB_OK) fprintf(stderr, "gc/frame fixture status %u: %s\n", (unsigned)status, source);
    GF_CHECK(status == RB_OK); return result;
}
static void gf_string(rb_handle_scope *scope, rb_handle value, const char *expected) {
    char bytes[80]; size_t size;
    GF_CHECK(rb_copy_string(scope, value, bytes, sizeof(bytes), &size) == RB_OK);
    GF_CHECK(size == strlen(expected) && !memcmp(bytes, expected, size));
}

typedef struct gf_oom_context {
    gf_tracker *tracker;
    rb_handle binding;
    size_t failure_count;
    unsigned calls;
} gf_oom_context;
static rb_status gf_arm_oom(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                            const rb_handle *arguments, rb_handle *out, void *context) {
    gf_oom_context *c = context;
    rb_state *s = scope->state;
    rb_value binding;
    (void)receiver; (void)out;
    GF_CHECK(argc == 1 && rb_handle_get(scope, arguments[0], &binding) == RB_OK);
    rb_root_store(s, &s->roots[c->binding.index].value, binding); ++c->calls;
    c->tracker->fail_at = c->tracker->positive + 1;
    GF_CHECK(rb_string_new(s, "cannot allocate", 15) == RB_UNDEF);
    GF_CHECK(s->pending_error == s->core[RB_CORE_OOM]);
    c->failure_count = c->tracker->positive;
    return RB_OOM;
}
static void gf_oom_ensures(void) {
    static const char source[] = "n=0; m=0; ctx=binding; begin; begin; gc_frame_arm_oom(ctx); "
                                "ensure; n=n+1; end; ensure; m=m+1; end";
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    gf_oom_context context = {0}; rb_handle result; int64_t count;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    context.tracker = &t; context.binding = gf_root(&scope, RB_NIL);
    GF_CHECK(rb_define_native(s, "gc_frame_arm_oom", gf_arm_oom, &context) == RB_OK);
    GF_CHECK(rb_stack_reserve(s, 512, 32, 32) == RB_OK);
    s->flags |= RB_STRESS;
    GF_CHECK(rb_eval(&scope, source, sizeof(source) - 1, NULL, &result) == RB_OOM);
    GF_CHECK(context.calls == 1 && t.positive == context.failure_count);
    GF_CHECK(!s->current->frame_count && !s->current->cont_count && !s->current->open_upvalues);
    s->flags &= ~RB_STRESS; gf_finish(s, &t); gf_collect(s, &t);
    GF_CHECK(t.positive == context.failure_count);
    t.fail_at = 0;
    result = gf_eval(&scope, "n+m", &context.binding);
    GF_CHECK(rb_get_integer(&scope, result, &count) == RB_OK && count == 2);
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_close(s, &t);
}

static void gf_escaped_reflection(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope, scratch;
    rb_handle set, get, reflect, array, value, argument, binding;
    rb_array *a; rb_proc *setter, *getter; rb_upvalue *shared;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    set = gf_root(&scope, RB_NIL); get = gf_root(&scope, RB_NIL); reflect = gf_root(&scope, RB_NIL);
    GF_CHECK(rb_scope_open(s, &scratch) == RB_OK); s->flags |= RB_STRESS;
    array = gf_eval(&scratch, "n='initial'; set=proc { |x| n=x }; get=proc { n }; "
                    "reflect=proc { binding }; spare='metadata'; [set,get,reflect]", NULL);
    a = (rb_array *)rb_header_of(gf_value(&scratch, array)); GF_CHECK(a->length == 3);
    rb_root_store(s, &s->roots[set.index].value, a->items[0]);
    rb_root_store(s, &s->roots[get.index].value, a->items[1]);
    rb_root_store(s, &s->roots[reflect.index].value, a->items[2]);
    GF_CHECK(rb_scope_close(&scratch) == RB_OK); s->flags &= ~RB_STRESS;
    gf_finish(s, &t); gf_collect(s, &t); gf_collect(s, &t);
    setter = (rb_proc *)rb_header_of(gf_value(&scope, set)); getter = (rb_proc *)rb_header_of(gf_value(&scope, get));
    GF_CHECK(setter->env == getter->env); shared = setter->env->cells[0];
    GF_CHECK(shared && shared->state == RB_UV_CLOSED && !shared->owner);
    argument = gf_root(&scope, rb_string_new(s, "changed", 7));
    GF_CHECK(rb_call(&scope, set, "call", 1, &argument, &value) == RB_OK);
    GF_CHECK(rb_call(&scope, get, "call", 0, NULL, &value) == RB_OK); gf_string(&scope, value, "changed");
    GF_CHECK(rb_call(&scope, reflect, "call", 0, NULL, &binding) == RB_OK);
    gf_finish(s, &t); gf_collect(s, &t);
    value = gf_eval(&scope, "spare", &binding); gf_string(&scope, value, "metadata");
    value = gf_eval(&scope, "added='dynamic'; n='through_binding'; added", &binding);
    gf_string(&scope, value, "dynamic"); gf_finish(s, &t); gf_collect(s, &t);
    GF_CHECK(rb_call(&scope, get, "call", 0, NULL, &value) == RB_OK); gf_string(&scope, value, "through_binding");
    GF_CHECK(setter->env->cells[0] == shared);
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_close(s, &t);
}

static void gf_nested_compilation(void) {
    gf_tracker t = {0}; rb_state *s = gf_open(&t); rb_handle_scope scope;
    char source[32768]; size_t used; unsigned i; uint64_t collections;
    rb_value text, result = RB_NIL; rb_code *code; rb_handle output;
    GF_CHECK(rb_scope_open(s, &scope) == RB_OK);
    used = (size_t)snprintf(source, sizeof(source), "n='outer'; f=proc { x='inner'; proc { ");
    /* Keep compilation active through a full cycle as the boot graph grows. */
    for (i = 0; i < 1024; ++i) {
        int n = snprintf(source + used, sizeof(source) - used, "v%u='value%u';", i, i);
        GF_CHECK(n > 0 && (size_t)n < sizeof(source) - used); used += (size_t)n;
    }
    {
        int n = snprintf(source + used, sizeof(source) - used, "n; x; v1023 } }; f.call.call");
        GF_CHECK(n > 0 && (size_t)n < sizeof(source) - used); used += (size_t)n;
    }
    text = rb_string_new(s, source, used); GF_CHECK(text != RB_UNDEF); (void)gf_root(&scope, text);
    collections = s->collections; s->flags |= RB_STRESS;
    GF_CHECK(rb_compile_text(s, text, NULL, &code) == RB_OK);
    GF_CHECK(s->collections > collections); (void)gf_root(&scope, rb_heap_value(code));
    gf_push(s, code, NULL); GF_CHECK(rb_run(s, 0, &result) == RB_OK);
    output = gf_root(&scope, result); s->flags &= ~RB_STRESS;
    gf_finish(s, &t); gf_collect(s, &t); gf_string(&scope, output, "value1023");
    GF_CHECK(!s->current->frame_count && !s->current->cont_count && !s->current->open_upvalues);
    GF_CHECK(rb_scope_close(&scope) == RB_OK); gf_close(s, &t);
}

#include "lazy_env_test.h"

void rb_test_gc_frame(void) {
    size_t promotion_points, binding_points;
    gf_mutations(); gf_remembered_registers(); gf_born_fiber(); gf_open_register_publication();
    gf_remark(); gf_fiber_truncation(); gf_unlink_barriers(); gf_suspended_environment();
    gf_symbols_and_metadata(); gf_lexical_block_edge(); gf_symbol_reintern(); gf_reserve_failures();
    promotion_points = gf_promotion_failures(); binding_points = gf_binding_name_failures();
    gf_limits_and_debt(); gf_oom_ensures(); gf_escaped_reflection(); gf_nested_compilation();
    le_test();
    printf("GC/frame invariants, zero-allocation collection, relocation, metadata, and %zu failure points: passed\n",
           promotion_points + binding_points + 4);
}
