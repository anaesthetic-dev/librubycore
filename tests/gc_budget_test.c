#include "../src/rb_internal.h"
#include <stdio.h>
#include <inttypes.h>

#define GB(c) do { if (!(c)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union gb_header { rb_test_alignment alignment; size_t bytes; } gb_header;
typedef struct gb_tracker { size_t bytes, positive, frees, moves; int collecting; } gb_tracker;
static void *gb_allocate(void *context, void *old, size_t before, size_t after) {
    gb_tracker *t = context; gb_header *a = old ? (gb_header *)old-1 : NULL, *b;
    GB(a ? a->bytes == before : !before);
    if (!after) {
        if (a) { t->bytes -= before; ++t->frees; memset(old,0xa5,before); free(a); }
        return NULL;
    }
    GB(!t->collecting); ++t->positive; b = malloc(sizeof(*b)+after); GB(b);
    b->bytes = after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); free(a); ++t->moves; }
    t->bytes = t->bytes-before+after; return b+1;
}
static uint64_t gb_sum(const rb_gc_metrics *m) {
    return m->roots+m->edges+m->sweep+m->recovery+m->transitions;
}
static void gb_step(rb_state *s, gb_tracker *t, unsigned budget) {
    uint64_t units = s->gc.metrics.units; size_t positive = t->positive;
    t->collecting = 1; rb_gc_step(s,budget); t->collecting = 0;
    GB(s->gc.metrics.last_step <= budget && s->gc.metrics.units-units == s->gc.metrics.last_step);
    GB(s->gc.metrics.units == gb_sum(&s->gc.metrics));
    GB(t->positive == positive && t->bytes == s->gc.allocated_bytes);
}
static void gb_finish(rb_state *s, gb_tracker *t) {
    unsigned i = 0;
    while (s->gc.phase != RB_GC_IDLE) {
        GB(++i < 1000000); gb_step(s,t,i%3 == 0 ? 8 : i%3);
    }
    GB(!s->gc.active && !s->gc.gray && !s->gc.remembered && !s->gc.unswept && !s->gc.recovery);
}
static rb_handle gb_root(rb_handle_scope *scope, rb_value value) {
    rb_handle out; GB(rb_handle_push(scope,value,&out) == RB_OK); return out;
}
static rb_header *gb_object(rb_state *s) {
    rb_header *h = rb_object_new(s,RB_T_OBJECT,sizeof(*h),RB_CORE_OBJECT); GB(h); return h;
}
static int gb_alive(rb_state *s, uintptr_t address) {
    rb_header *h;
    for (h=s->gc.objects; h; h=h->alloc_next) if ((uintptr_t)h == address) return 1;
    for (h=s->gc.old; h; h=h->alloc_next) if ((uintptr_t)h == address) return 1;
    return 0;
}

static void gb_check_edge_old(const rb_state *s, rb_value v) {
    if (rb_is_heap(v)) {
        const rb_header *c = rb_header_of(v);
        GB((c->color & RB_GEN_OLD) != 0);
    } else if (rb_is_symbol(v)) {
        uint32_t i = rb_symbol_index(v);
        if (i < s->symbol_count && s->symbols[i].name &&
            s->symbols[i].generation == rb_symbol_generation(v))
            GB((s->symbols[i].name->color & RB_GEN_OLD) != 0);
    }
}

static void gb_check_ptr_old(const rb_header *c) {
    if (c) GB((c->color & RB_GEN_OLD) != 0);
}

/* Verify that NO unremembered OLD object points to ANY young object or young Symbol NAME. */
static void gb_verify_gen_invariants(const rb_state *s) {
    const rb_header *h;
    GB(s->gc.phase == RB_GC_IDLE && !s->gc.unswept && !s->gc.unswept_old);
    for (h = s->gc.objects; h; h = h->alloc_next) {
        GB(!(h->color & RB_GEN_OLD) && !(h->color & RB_GEN_REMEMBERED));
        GB(h->epoch == s->gc.epoch);
    }
    for (uint32_t i = 0; i < s->gc.rem_count; ++i) {
        const rb_header *o = s->gc.rem_old[i];
        GB((o->color & (RB_GEN_OLD | RB_GEN_REMEMBERED)) == (RB_GEN_OLD | RB_GEN_REMEMBERED));
    }
    for (h = s->gc.old; h; h = h->alloc_next) {
        GB((h->color & RB_GEN_OLD) != 0 && h->type != RB_T_FIBER);
        GB(h->epoch == s->gc.epoch);
        if (h->color & RB_GEN_REMEMBERED) continue;
        gb_check_ptr_old((const rb_header *)h->klass);
        gb_check_ptr_old((const rb_header *)h->ivars);
        unsigned kind = (h->type == RB_T_OBJECT && (h->flags & (RB_TABLE_SHAPED | RB_TABLE_PAIRS)))
                            ? RB_T_TABLE : h->type;
        switch (kind) {
        case RB_T_ARRAY: {
            const rb_array *a = (const rb_array *)h;
            for (uint32_t k = 0; k < a->length; ++k) gb_check_edge_old(s, a->items[k]);
            break;
        }
        case RB_T_HASH: {
            const rb_hash *v = (const rb_hash *)h;
            gb_check_ptr_old((const rb_header *)v->table);
            gb_check_edge_old(s, v->default_value);
            gb_check_edge_old(s, v->default_proc);
            for (uint32_t k = 0; k < v->small_len; ++k) {
                gb_check_edge_old(s, v->small[k].key);
                gb_check_edge_old(s, v->small[k].value);
            }
            break;
        }
        case RB_T_TABLE: {
            const rb_table *t = (const rb_table *)h;
            if (t->h.flags & RB_TABLE_SHAPED) {
                for (const rb_shape *sh = t->shape; sh; sh = sh->parent)
                    gb_check_edge_old(s, sh->name);
                for (uint32_t k = 0; k < rb_shape_count(t); ++k)
                    gb_check_edge_old(s, *rb_shape_slot((rb_table *)t, k));
            } else if (t->h.flags & RB_TABLE_PAIRS) {
                for (uint32_t k = 0; k < t->used; ++k) {
                    gb_check_edge_old(s, t->pairs[k].key);
                    gb_check_edge_old(s, t->pairs[k].value);
                }
            } else {
                for (uint32_t k = 0; k < t->used; ++k) if (t->entries[k].state) {
                    gb_check_edge_old(s, t->entries[k].key);
                    gb_check_edge_old(s, t->entries[k].value);
                }
            }
            break;
        }
        case RB_T_UPVALUE: {
            const rb_upvalue *u = (const rb_upvalue *)h;
            gb_check_ptr_old((const rb_header *)u->owner);
            gb_check_ptr_old((const rb_header *)u->open_next);
            gb_check_edge_old(s, u->closed);
            break;
        }
        case RB_T_PROC: {
            const rb_proc *v = (const rb_proc *)h;
            gb_check_ptr_old((const rb_header *)v->code);
            gb_check_ptr_old((const rb_header *)v->env);
            gb_check_ptr_old((const rb_header *)v->cref);
            gb_check_edge_old(s, v->self);
            gb_check_edge_old(s, v->block);
            break;
        }
        default: break;
        }
    }
}

static void gb_generational(void) {
    rb_state *s;
    rb_handle_scope scope;
    rb_handle res;
    int64_t val = 0;
    GB(rb_open(NULL, &s) == RB_OK && rb_scope_open(s, &scope) == RB_OK);
    /* ASan disables slab fast_alloc to catch per-object UAF; still run all scripts. */
    /* 1. Build persistent old graph and churn enough ephemeral objects to trigger
     * multiple Minor GCs, promoting the persistent graph into s->gc.old. */
    const char *prog =
        "class Holder\n"
        "  def initialize(v); @v = v; @extra = nil; end\n"
        "  def set_v(v); @v = v; end\n"
        "  def set_extra(v); @extra = v; end\n"
        "  def set_late(v); @brand_new_late_ivar = v; end\n"
        "  def check\n"
        "    t = @v.bytesize\n"
        "    if @extra; t = t + @extra.bytesize; end\n"
        "    if @brand_new_late_ivar; t = t + @brand_new_late_ivar.bytesize; end\n"
        "    t\n"
        "  end\n"
        "end\n"
        "OLD_ARR = ['base', 'seed']\n"
        "OLD_SMALL = {'a' => 'alpha', 'b' => 'beta'}\n"
        "OLD_BIG = {'k0' => 'v0', 'k1' => 'v1', 'k2' => 'v2', 'k3' => 'v3'}\n"
        "OLD_OBJ = Holder.new('init')\n"
        "def make_box; x = 'start'; [->(v) { x = v }, ->() { x.bytesize }]; end\n"
        "PAIR = make_box\n"
        "OLD_FIBER = Fiber.new { y = 'fib' + '1'; Fiber.yield(y); y + '!' }\n"
        "FIRST_Y = OLD_FIBER.resume\n"
        "i = 0; while i < 5000; s = 'tmp:' + i.to_s + ':pad0123456789'; h = {'k' => s, 'v' => i}; i = i + 1; end\n"
        "OLD_ARR.length + OLD_SMALL.length + OLD_BIG.length + FIRST_Y.bytesize";
    GB(rb_eval(&scope, prog, strlen(prog), NULL, &res) == RB_OK);
    GB(rb_get_integer(&scope, res, &val) == RB_OK && val == 12);
    if (s->fast_alloc) GB(s->gc.minor_collections >= 2 && s->gc.old != NULL);
    else while (s->gc.phase != RB_GC_IDLE) rb_gc_step(s, 256);
    gb_verify_gen_invariants(s);
    /* 2. Mutate every OLD container with freshly allocated YOUNG objects & Symbols,
     * including inline Array set/push, Hash small/table, shaped Object ivar + new shape,
     * closed Upvalue, suspended Fiber, and singleton-leaf method definition + redefinition. */
    uint64_t minors_before = s->gc.minor_collections;
    uint64_t majors_before = s->gc.major_collections;
    const char *mut =
        "OLD_ARR[0] = 'young_arr_0_' + 'a'\n"
        "OLD_ARR.push('young_arr_push_' + 'b')\n"
        "OLD_SMALL['a'] = 'young_small_' + 'c'\n"
        "OLD_BIG['k1'] = 'young_big_' + 'd'\n"
        "OLD_BIG['brand_new_key'] = 'young_big_new_' + 'e'\n"
        "OLD_OBJ.set_v('young_ivar_' + 'f')\n"
        "OLD_OBJ.set_late('young_new_shape_' + 'g')\n"
        "PAIR[0].call('young_closed_uv_' + 'h')\n"
        "def OLD_OBJ.bonus; 13; end\n"
        "b1 = OLD_OBJ.bonus\n"
        "def OLD_OBJ.bonus; 99; end\n"
        "b2 = OLD_OBJ.bonus\n"
        "i = 0; while i < 8000; t = 'churn:' + i.to_s + ':0123456789abcdef'; a = [t, t.bytesize]; i = i + 1; end\n"
        "fin = OLD_FIBER.resume\n"
        "OLD_ARR[0].bytesize + OLD_ARR[2].bytesize + OLD_SMALL['a'].bytesize + "
        "OLD_BIG['k1'].bytesize + OLD_BIG['brand_new_key'].bytesize + "
        "OLD_OBJ.check + PAIR[1].call + fin.bytesize + b1 + b2";
    GB(rb_eval(&scope, mut, strlen(mut), NULL, &res) == RB_OK);
    GB(rb_get_integer(&scope, res, &val) == RB_OK &&
       val == 13 + 16 + 13 + 11 + 15 + (12 + 0 + 17) + 17 + 5 + 13 + 99);
    if (s->fast_alloc) {
        GB(s->gc.minor_collections >= minors_before + 4);
        GB(s->gc.major_collections <= majors_before + 2);
    } else {
        while (s->gc.phase != RB_GC_IDLE) rb_gc_step(s, 256);
    }
    gb_verify_gen_invariants(s);
    /* 3. Dynamic heap_limit forces Major GC cleanly with existing OLD objects,
     * then explicit rb_collect() sweeps everything cleanly. */
    s->heap_limit = s->gc.allocated_bytes + 512u * 1024u;
    const char *lim = "i = 0; while i < 2000; s = 'lim:' + i.to_s; i = i + 1; end; OLD_OBJ.check";
    GB(rb_eval(&scope, lim, strlen(lim), NULL, &res) == RB_OK);
    GB(rb_get_integer(&scope, res, &val) == RB_OK && val == 29);
    s->heap_limit = SIZE_MAX;
    rb_collect(s);
    gb_verify_gen_invariants(s);
    /* 4. Shape mark_epoch wraparound (>260 minor GCs) with dynamic ivar symbols,
     * recycled shapes, and rb_hash_copy under active incremental marking. */
    if (s->fast_alloc && RB_IVAR_SHAPES) {
        const char *wrap_src =
            "class WrapBox; def initialize(a, b); @wb_a = a; @wb_b = b; end; "
            "def add_c(v); @wb_c = v; end; def sum; @wb_a.bytesize + @wb_b.bytesize + @wb_c.bytesize; end; end; "
            "WB = WrapBox.new('alpha', 'beta'); WB.add_c('gamma'); WB.sum";
        GB(rb_eval(&scope, wrap_src, strlen(wrap_src), NULL, &res) == RB_OK);
        GB(rb_get_integer(&scope, res, &val) == RB_OK && val == 14);
        uint64_t m0 = s->gc.minor_collections;
        for (int cyc = 0; cyc < 265; ++cyc) {
            s->gc.debt = s->gc.threshold;
            rb_gc_poll(s);
            if (s->gc.phase != RB_GC_IDLE) {
                while (s->gc.phase != RB_GC_IDLE) rb_gc_step(s, 256);
            }
        }
        GB(s->gc.minor_collections > m0 + 200);
        const char *late_shape =
            "class LateBox; def initialize(x); @late_wrap_sym = x; end; def get; @late_wrap_sym.bytesize; end; end; "
            "LB = LateBox.new('after_' + 'wrap'); LB.get + WB.sum";
        GB(rb_eval(&scope, late_shape, strlen(late_shape), NULL, &res) == RB_OK);
        GB(rb_get_integer(&scope, res, &val) == RB_OK && val == 24);
        rb_collect(s);
        gb_verify_gen_invariants(s);
    }
    /* Exercise rb_hash_copy both when GC is idle and mid-marking. */
    {
        rb_value src_h = rb_hash_new(s);
        GB(src_h != RB_UNDEF);
        gb_root(&scope, src_h);
        rb_value k1 = rb_intern(s, "k1", 2), k2 = rb_intern(s, "k2", 2);
        rb_value k3 = rb_intern(s, "k3", 2), v1 = rb_string_new(s, "val_one", 7);
        GB(k1 != RB_UNDEF && k2 != RB_UNDEF && k3 != RB_UNDEF && v1 != RB_UNDEF);
        GB(rb_hash_symbol_set(s, (rb_hash *)rb_header_of(src_h), k1, v1) == RB_OK);
        GB(rb_hash_symbol_set(s, (rb_hash *)rb_header_of(src_h), k2, rb_fixnum(42)) == RB_OK);
        rb_value c_small = rb_hash_copy(s, src_h);
        GB(rb_type(c_small, RB_T_HASH) && rb_hash_symbol_get((const rb_hash *)rb_header_of(c_small), k1) == v1);
        GB(rb_hash_symbol_set(s, (rb_hash *)rb_header_of(src_h), k3, rb_fixnum(99)) == RB_OK);
        rb_value c_big = rb_hash_copy(s, src_h);
        GB(rb_type(c_big, RB_T_HASH) && rb_hash_symbol_get((const rb_hash *)rb_header_of(c_big), k3) == rb_fixnum(99));
        /* Now start an incremental mark cycle and copy again while rb_gc_marking(s) is true. */
        s->gc.debt = 4096;
        rb_gc_step(s, 1);
        GB(rb_gc_marking(s));
        rb_value c_mark = rb_hash_copy(s, src_h);
        GB(rb_type(c_mark, RB_T_HASH));
        gb_root(&scope, c_mark);
        while (s->gc.phase != RB_GC_IDLE) rb_gc_step(s, 256);
        GB(rb_hash_symbol_get((const rb_hash *)rb_header_of(c_mark), k1) == v1 &&
           rb_hash_symbol_get((const rb_hash *)rb_header_of(c_mark), k3) == rb_fixnum(99));
    }
    printf("Generational GC: minors=%" PRIu64 " majors=%" PRIu64 " rem=%u invariants+barriers+singleton: passed\n",
           s->gc.minor_collections, s->gc.major_collections, s->gc.rem_count);
    GB(rb_scope_close(&scope) == RB_OK);
    rb_close(s);
}
/* Automatic polls use separate floors for slab and tracked allocation.
 * Explicit steps and the charge against debt retain their exact budgets. */
static void gb_active_poll(int custom) {
    gb_tracker t={0}; rb_config config={gb_allocate,&t,8u*1024u*1024u};
    rb_state *s; rb_handle_scope scope; rb_value keep; uint64_t swept;
    unsigned i;
    GB(rb_open(custom ? &config : NULL,&s)==RB_OK && rb_scope_open(s,&scope)==RB_OK);
    GB(!custom || !s->fast_alloc);
    keep=rb_string_new(s,"kept",4); GB(keep!=RB_UNDEF);
    gb_root(&scope,keep);
    for (i=0;i<256;++i) GB(rb_string_new(s,"dead",4)!=RB_UNDEF);
    s->gc.debt=4096;
    rb_gc_step(s,1);
    GB(rb_gc_marking(s) && s->gc.metrics.last_step==1);
    s->gc.debt=87;
    rb_gc_poll(s);
    GB(s->gc.metrics.last_step==(s->fast_alloc ? 64u : 32u) && s->gc.debt==7);
    GB(rb_gc_marking(s));
    rb_gc_poll(s);
    GB(s->gc.metrics.last_step==(s->fast_alloc ? 64u : 32u) && s->gc.debt==7);
    for (i=0;i<1000000 && s->gc.phase!=RB_GC_SWEEP;++i) rb_gc_step(s,1);
    GB(s->gc.phase==RB_GC_SWEEP);
    swept=s->gc.metrics.sweep;
    rb_gc_step(s,1);
    GB(s->gc.metrics.sweep==swept+1);
    s->gc.debt=87;
    rb_gc_poll(s);
    GB(s->gc.metrics.last_step==(s->fast_alloc ? 64u : 32u) && s->gc.debt==7);
    GB(s->gc.metrics.sweep==swept+1+s->gc.metrics.last_step);
    s->gc.debt=72u*16u+7u;
    rb_gc_poll(s);
    GB(s->gc.metrics.last_step==80u && s->gc.debt==7);
    while (s->gc.phase!=RB_GC_IDLE) {
        rb_gc_poll(s);
        GB(s->gc.metrics.last_step>0 && s->gc.metrics.last_step<=256);
    }
    GB(gb_alive(s,(uintptr_t)rb_header_of(keep)));
    GB(rb_scope_close(&scope)==RB_OK); rb_close(s); GB(!t.bytes);
}
static void gb_production(void) {
    gb_tracker t={0}; rb_config config={gb_allocate,&t,8u*1024u*1024u}; rb_state *s;
    rb_handle_scope scope; rb_array *ring; rb_handle keep; uint64_t cycles; unsigned i,j;
    size_t baseline,peak=0; uint64_t longest=0,since=0; char bytes[4096];
    memset(bytes,'g',sizeof(bytes)); GB(rb_open(&config,&s)==RB_OK); GB(rb_scope_open(s,&scope)==RB_OK);
    /* The allocation count changes at the leaf concatenation limit, but
     * requested storage and reclamation stay exact on either side. */
    rb_collect(s); baseline=t.bytes;
    for (i=511;i<=513;++i) {
        size_t calls=t.positive;
        rb_value v=rb_string_new(s,bytes,i); rb_string *str;
        GB(rb_type(v,RB_T_STRING)); str=(rb_string *)rb_header_of(v);
        GB(t.positive-calls==(i<=512 ? 1u : 2u) && t.bytes==baseline+sizeof(*str)+i);
        GB(str->length==i && str->capacity==i && !memcmp(str->bytes,bytes,i));
        rb_collect(s); GB(t.bytes==baseline);
    }
    s->heap_limit=baseline+sizeof(rb_string);
    GB(rb_string_new(s,bytes,512)==RB_UNDEF && t.bytes==baseline);
    GB(rb_string_new(s,bytes,513)==RB_UNDEF && t.bytes==baseline+sizeof(rb_string));
    GB(s->pending_error==s->core[RB_CORE_OOM]);
    s->heap_limit=8u*1024u*1024u;
    rb_root_store(s,&s->pending_error,RB_NIL); rb_collect(s); GB(t.bytes==baseline);
    ring=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*ring),RB_CORE_ARRAY); GB(ring);
    keep=gb_root(&scope,rb_heap_value(ring)); (void)keep;
    ring->items=rb_mem(s,NULL,0,512*sizeof(*ring->items)); GB(ring->items);
    ring->capacity=ring->length=512; for (j=0;j<512;++j) ring->items[j]=RB_NIL;
    rb_collect(s); baseline=t.bytes; cycles=s->collections; memset(&s->gc.metrics,0,sizeof(s->gc.metrics));
    for (i=0;i<65536;++i) {
        rb_value v=rb_string_new(s,bytes,i%32 ? 32 : sizeof(bytes)); GB(v!=RB_UNDEF);
        rb_gc_store(s,&ring->h,&ring->items[i%512],v);
        t.collecting=1; rb_gc_poll(s); t.collecting=0;
        GB(s->gc.metrics.last_step<=256 && t.bytes==s->gc.allocated_bytes);
        if (t.bytes>peak) peak=t.bytes;
        ++since;
        if (s->collections!=cycles) { if (since>longest) longest=since; since=0; cycles=s->collections; }
        GB(since<4096 && t.bytes<baseline+2u*1024u*1024u);
        if (i%4096==4095) for (j=0;j<512;++j) {
            rb_string *text=(rb_string *)rb_header_of(ring->items[j]);
            GB(text->h.type==RB_T_STRING && text->length && text->bytes[0]=='g');
        }
    }
    GB(s->collections>16 && s->gc.metrics.max_step<=256);
    printf("Production GC: 65536 sustained replacements, peak=%zu baseline=%zu cycles=%" PRIu64
        " longest_poll_gap=%" PRIu64 " max_step=%u: passed\n",peak,baseline,s->collections,longest,s->gc.metrics.max_step);
    for (j=0;j<512;++j) rb_gc_store(s,&ring->h,&ring->items[j],RB_NIL);
    rb_collect(s); rb_collect(s); GB(t.bytes==baseline);
    GB(rb_scope_close(&scope)==RB_OK); rb_close(s); GB(!t.bytes);
}
static void gb_register_progress(void) {
    enum { white_count = 64 };
    gb_tracker t = {0}; rb_config config = {gb_allocate,&t,8u*1024u*1024u};
    rb_state *s; rb_handle_scope scope; rb_code *code; rb_target home = {0, 0};
    rb_fiber *f;
    rb_header *mark, *white[white_count]; uintptr_t addresses[white_count];
    unsigned steps = 0, writes = 0, i; uint32_t slot;
    bool remembered = false;
    GB(rb_open(&config,&s) == RB_OK && rb_scope_open(s,&scope) == RB_OK);
    code = (rb_code *)rb_object_new(s,RB_T_CODE,sizeof(*code),RB_CORE_COUNT); GB(code);
    (void)gb_root(&scope,rb_heap_value(code));
    code->register_count = 128;
    GB(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX) == RB_OK);
    f = s->current; slot = f->frames[0].base;
    mark = gb_object(s);
    for (i = 0; i < white_count; ++i) {
        white[i] = gb_object(s);
        addresses[i] = (uintptr_t)white[i];
    }
    memset(&s->gc.metrics,0,sizeof(s->gc.metrics));
    s->gc.debt = 4096; gb_step(s,&t,1);
    while (s->gc.phase != RB_GC_IDLE) {
        GB(++steps < 200000);
        if (s->gc.active == &f->h && s->gc.scan_cursor >= 15) {
            if (s->gc.phase == RB_GC_MARK && !remembered) {
                rb_register_store(s,f,slot,rb_heap_value(mark));
                GB(s->gc.remembered == f && mark->epoch != s->gc.epoch);
                remembered = true;
            } else if (s->gc.phase == RB_GC_REMARK && writes < white_count) {
                rb_header *h = white[writes++];
                GB(remembered && !s->gc.remembered && h->epoch != s->gc.epoch);
                rb_register_store(s,f,slot,rb_heap_value(h));
                GB(!s->gc.remembered && h->epoch == s->gc.epoch);
            }
        }
        gb_step(s,&t,1);
    }
    GB(writes == white_count && s->gc.metrics.max_step == 1 && !s->gc.remembered);
    GB(!f->remembered_next && !(f->h.flags & RB_FIBER_REMEMBERED));
    for (i = 0; i < writes; ++i) GB(gb_alive(s,addresses[i]));
    GB(rb_scope_close(&scope) == RB_OK); rb_close(s); GB(!t.bytes);
}

static rb_value gb_vm_trace(rb_state *s, gb_tracker *t, rb_code *code, unsigned instructions, unsigned polls) {
    rb_target home = {0, 0}; rb_value result;
    uint64_t before, steps;
    GB(s->gc.phase == RB_GC_IDLE);
    GB(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX) == RB_OK);
    s->gc.debt = 4096; gb_step(s,t,1);
    before = s->instructions; steps = s->gc.metrics.steps;
    GB(rb_run(s,0,&result) == RB_OK);
    GB(s->instructions-before == instructions && s->gc.metrics.steps-steps == polls);
    return result;
}

static void gb_vm_safepoints(void) {
    static const uint32_t loop[] = {
        OP_CONST,0,0,0, OP_CONST,1,1,0, OP_CASE_NEXT,1,0,0,
        OP_BRANCH_TRUE,3,8,0, OP_FINISH,1,0,0
    };
    static const uint32_t allocation[] = { OP_ARRAY,0,0,0, OP_MOVE,0,0,0, OP_FINISH,0,0,0 };
    gb_tracker t = {0}; rb_config config = {gb_allocate,&t,8u*1024u*1024u};
    rb_state *s; rb_handle_scope scope; rb_code *code; rb_array *array;
    rb_target home = {0, 0}; rb_value result; uint64_t before, steps; unsigned i;
    GB(rb_open(&config,&s) == RB_OK && rb_scope_open(s,&scope) == RB_OK);
    code = (rb_code *)rb_object_new(s,RB_T_CODE,sizeof(*code),RB_CORE_COUNT); GB(code);
    (void)gb_root(&scope,rb_heap_value(code));
    code->words = rb_mem(s,NULL,0,129*4*sizeof(*code->words)); GB(code->words);
    code->word_count = 129*4; code->register_count = 4;
    memset(code->words,0,129*4*sizeof(*code->words));
    for (i = 0; i < 128; ++i) code->words[i*4] = OP_MOVE;
    code->words[128*4] = OP_FINISH;
    GB(gb_vm_trace(s,&t,code,129,3) == RB_NIL);
    gb_finish(s,&t);

    array = (rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*array),RB_CORE_ARRAY); GB(array);
    array->items = rb_mem(s,NULL,0,6*sizeof(*array->items)); GB(array->items);
    array->capacity = array->length = 6;
    for (i = 0; i < 6; ++i) array->items[i] = rb_fixnum(i);
    code->constants = rb_mem(s,NULL,0,2*sizeof(*code->constants)); GB(code->constants);
    code->constant_count = 2; code->constants[0] = rb_heap_value(array); code->constants[1] = rb_fixnum(0);
    memcpy(code->words,loop,sizeof(loop));
    GB(gb_vm_trace(s,&t,code,17,7) == rb_fixnum(6));
    gb_finish(s,&t);

    memcpy(code->words,allocation,sizeof(allocation));
    result = gb_vm_trace(s,&t,code,3,2);
    GB(rb_type(result,RB_T_ARRAY));
    gb_finish(s,&t);

    s->flags |= RB_STRESS;
    GB(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX) == RB_OK);
    s->gc.debt = 4096; gb_step(s,&t,1);
    before = s->instructions; steps = s->gc.metrics.steps;
    GB(rb_vm_step(s) == RB_STEP_DISPATCH && s->current->frames[0].pc == 4);
    GB(s->instructions == before && s->gc.metrics.steps == steps);
    GB(rb_run(s,0,&result) == RB_OK && rb_type(result,RB_T_ARRAY));
    GB(s->instructions-before == 2 && s->gc.metrics.steps-steps == 2);
    s->flags &= ~RB_STRESS; gb_finish(s,&t);

    /* A local return publishes the result before polling in its caller.
     * A return at the entry boundary leaves that caller for the next run. */
    code->flags = C_METHOD;
    code->words[0] = OP_FINISH;
    for (i=0; i<2; ++i) {
        rb_fiber *f = s->current;
        GB(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX) == RB_OK);
        GB(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,0) == RB_OK);
        f->values[f->frames[1].base] = rb_fixnum(42);
        s->gc.debt = 4096; gb_step(s,&t,1);
        before = s->instructions; steps = s->gc.metrics.steps;
        GB(rb_run(s,i,&result) == RB_OK && result == rb_fixnum(42) && f->frame_count == i);
        GB(s->instructions-before == 2-i && s->gc.metrics.steps-steps == 2-i);
        if (i) GB(rb_run(s,0,&result) == RB_OK && result == rb_fixnum(42));
        gb_finish(s,&t);
    }
    GB(rb_scope_close(&scope) == RB_OK); rb_close(s); GB(!t.bytes);
}

void rb_test_gc_budget(void) {
    gb_tracker t = {0}; rb_config config = {gb_allocate,&t,32u*1024u*1024u};
    rb_state *s; rb_handle_scope scope, inner;
    rb_array *a; rb_handle keep; rb_header *children[4]; uintptr_t dead;
    rb_value symbol; uint32_t symbol_index; unsigned i; size_t freed;
    GB(rb_open(&config,&s) == RB_OK); GB(rb_scope_open(s,&scope) == RB_OK);
    /* This fixture bounds its explicit 0/1/2/8-unit steps, after prelude boot. */
    memset(&s->gc.metrics,0,sizeof(s->gc.metrics));
    a = (rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*a),RB_CORE_ARRAY); GB(a);
    keep = gb_root(&scope,rb_heap_value(a)); (void)keep;
    a->items = rb_mem(s,NULL,0,2048*sizeof(rb_value)); GB(a->items);
    for (i=0;i<2048;++i) a->items[i] = RB_NIL;
    a->length = 1024; a->capacity = 2048;
    for (i=0;i<1024;++i) rb_gc_store(s,&a->h,&a->items[i],rb_heap_value(gb_object(s)));
    for (i=0;i<4;++i) children[i] = gb_object(s);
    dead = (uintptr_t)gb_object(s);
    symbol = rb_intern(s,"gc_budget_unrooted",18); GB(symbol != RB_UNDEF);
    symbol_index = rb_symbol_index(symbol);
    s->gc.debt = 4096;
    { uint8_t epoch = s->gc.epoch; gb_step(s,&t,0); GB(s->gc.phase == RB_GC_IDLE && s->gc.epoch == epoch); }
    gb_step(s,&t,1); i=0;
    while (s->gc.active != &a->h || s->gc.scan_cursor < 256) {
        GB(++i<100000 && rb_gc_marking(s)); gb_step(s,&t,1);
    }
    /* Move a white child behind the cursor and require explicit recovery. */
    a->items[0] = rb_heap_value(children[0]); rb_gc_rescan(s,&a->h); GB(s->gc.overflow);
    rb_gc_store(s,&a->h,&a->items[1],rb_heap_value(children[1]));
    GB(rb_scope_open(s,&inner) == RB_OK);
    for (i=0;i<200;++i) (void)gb_root(&inner,rb_heap_value(children[2]));
    gb_step(s,&t,2); GB(s->gc.recovery);
    GB(rb_scope_close(&inner) == RB_OK);
    rb_gc_store(s,&a->h,&a->items[2],rb_heap_value(children[2]));
    /* Live storage growth and a fresh black object while marking is active. */
    rb_gc_store(s,&a->h,&a->items[1024],rb_heap_value(children[3]));
    rb_gc_store(s,&a->h,&a->items[1025],rb_heap_value(gb_object(s))); a->length = 1026;
    gb_finish(s,&t);
    for (i=0;i<4;++i) GB(gb_alive(s,(uintptr_t)children[i]));
    GB(!gb_alive(s,dead)); GB(!s->symbols[symbol_index].name);
    /* A weak intern hint may still hold the dead index. Reuse cannot
     * resurrect the old generation or alias a different byte sequence. */
    {
        rb_value other = rb_intern(s,"gc_budget_unrootXd",18);
        rb_value fresh = rb_intern(s,"gc_budget_unrooted",18);
        GB(rb_is_symbol(other) && rb_is_symbol(fresh) && fresh!=symbol && fresh!=other);
        GB(rb_intern(s,"gc_budget_unrootXd",18)==other);
        GB(rb_intern(s,"gc_budget_unrooted",18)==fresh);
    }
    GB(s->gc.metrics.recovery && s->gc.metrics.roots && s->gc.metrics.edges && s->gc.metrics.sweep);
    GB(s->gc.metrics.max_step <= 8 && t.moves > 0);
    freed = t.frees; GB(rb_scope_close(&scope) == RB_OK);
    s->gc.debt = 4096; gb_step(s,&t,2); gb_finish(s,&t); GB(t.frees > freed+1000);
    printf("GC budget: 0/1/2/8-unit steps, recovery/root mutation, zero-allocation progress; units=%" PRIu64
           " roots=%" PRIu64 " edges=%" PRIu64 " sweep=%" PRIu64 " recovery=%" PRIu64 " max=%u: passed\n",
           s->gc.metrics.units,s->gc.metrics.roots,s->gc.metrics.edges,s->gc.metrics.sweep,
           s->gc.metrics.recovery,s->gc.metrics.max_step);
    /* Diagnostic counters saturate; they never govern collector progress. */
    s->gc.metrics.steps = s->gc.metrics.units = s->gc.metrics.roots = UINT64_MAX;
    s->gc.debt = 4096; t.collecting=1; rb_gc_step(s,1); t.collecting=0;
    GB(s->gc.metrics.steps == UINT64_MAX && s->gc.metrics.units == UINT64_MAX && s->gc.metrics.roots == UINT64_MAX);
    rb_close(s); GB(!t.bytes);
    gb_active_poll(0);
    gb_active_poll(1);
    gb_production();
    gb_register_progress();
    gb_vm_safepoints();
    gb_generational();
}
