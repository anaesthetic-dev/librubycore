#include "rb_internal.h"
#include <float.h>

enum {
    SINK_TO_A = 1,
    SINK_FIND,
    SINK_GREP,
    SINK_GREP_V,
    SINK_EACH_WITH_OBJECT,
    SINK_MAP
};

static rb_step mixin_fail(rb_state *s, rb_status status) {
    if (status == RB_LIMIT)
        return rb_builtin_error(s, RB_CORE_RANGE_ERROR, "core mixin resource limit exceeded");
    return rb_builtin_fail(s, status);
}

static rb_step cold_send(rb_state *s, rb_index frame, rb_value receiver, const char *name,
                         rb_value arg, unsigned argc, unsigned stage, unsigned call_flags) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    uint32_t slot = r->base + r->argc;
    rb_value sel = rb_intern(s, name, strlen(name));
    if (sel == RB_UNDEF) return rb_builtin_fail(s, RB_OOM);
    rb_root_store(s, &f->values[slot + 1], arg);
    rb_root_store(s, &f->request.receiver, receiver);
    f->request.selector = sel;
    f->request.block = RB_NIL;
    f->request.keywords = RB_UNDEF;
    f->request.args_base = slot + 1;
    f->request.argc = argc;
    f->request.destination = slot;
    f->request.call_flags = call_flags;
    f->continuations[r->continuation].stage = (uint16_t)stage;
    return RB_STEP_CALL;
}

static rb_value range_count(rb_state *s, rb_range *range) {
    const uint64_t infinity = UINT64_C(0x7ff0000000000000);
    rb_value first = range->first, last = range->last;
    double low, high, span, error, steps;
    uint64_t bits;
    if (!rb_is_fixnum(first) && !rb_type(first, RB_T_BIGINT)) return RB_NIL;
    if (last == RB_NIL) return rb_float_new(s, infinity);
    if (rb_is_fixnum(first) && rb_is_fixnum(last)) {
        int64_t difference = rb_fixnum_get(last) - rb_fixnum_get(first);
        return difference < 0 ? rb_fixnum(0) : rb_integer_literal(s, (uint64_t)difference + !range->exclusive, 0);
    }
    if (!rb_float_bits(last, &bits)) return RB_NIL;
    memcpy(&high, &bits, sizeof(high));
    (void)rb_number_double(first, &low);
    if (high < low) return rb_fixnum(0);
    span = high - low;
    memcpy(&bits, &span, sizeof(bits));
    if (bits == infinity) return rb_float_new(s, infinity);
    if ((bits & infinity) == infinity) return rb_float_integer(s, bits);
    if (range->exclusive && span < 1.0) return rb_fixnum(span > 0.0);
    /* Round the distance conservatively for an exclusive bound, then check
     * the next projected element against the original endpoint. */
    error = ((low < 0 ? -low : low) + (high < 0 ? -high : high) + span) * DBL_EPSILON;
    if (error > 0.5) error = 0.5;
    span += range->exclusive ? -error : error;
    memcpy(&bits, &span, sizeof(bits));
    bits = rb_float_floor_bits(bits);
    memcpy(&steps, &bits, sizeof(steps));
    if (range->exclusive && low + (steps + 1.0) < high) steps += 1.0;
    steps += 1.0;
    memcpy(&bits, &steps, sizeof(bits));
    return rb_float_integer(s, bits);
}

/* Allocate a 4-element sink state array + Proc bound to RB_CORE_ENUM_SINK,
 * rooting state in slot+2 and sink proc in slot+3, then call self.each(&sink). */
static rb_step call_each_sink(rb_state *s, rb_index frame, int kind, rb_value user_block,
                              rb_value result_or_obj, rb_value extra, unsigned next_stage) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    uint32_t slot = r->base + r->argc;
    rb_array *st;
    rb_proc *sink;
    rb_value sel;

    if (rb_is_sblock(user_block)) {
        rb_status mstat = rb_materialize_sblock(s, f, user_block, r->break_home, &user_block);
        if (mstat != RB_OK) return mixin_fail(s, mstat);
        r = &f->frames[frame];
        rb_gc_store(s, &f->h, &r->block, user_block);
    }
    st = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*st), RB_CORE_ARRAY);
    if (!st) return rb_builtin_fail(s, RB_OOM);
    rb_root_store(s, &f->values[slot + 2], rb_heap_value(st));
    st->items = rb_mem(s, NULL, 0, 4u * sizeof(*st->items));
    if (!st->items) return rb_builtin_fail(s, RB_OOM);
    st->capacity = 4;
    st->items[0] = rb_fixnum(kind);
    rb_gc_store(s, &st->h, &st->items[1], user_block);
    rb_gc_store(s, &st->h, &st->items[2], result_or_obj);
    rb_gc_store(s, &st->h, &st->items[3], extra);
    st->length = 4;

    sink = (rb_proc *)rb_object_new(s, RB_T_PROC, sizeof(*sink), RB_CORE_PROC);
    if (!sink) return rb_builtin_fail(s, RB_OOM);
    sink->self = sink->block = RB_NIL;
    sink->code = (rb_code *)rb_header_of(s->core[RB_CORE_ENUM_SINK]);
    rb_gc_link(s, &sink->h, &sink->code->h);
    rb_gc_store(s, &sink->h, &sink->self, rb_heap_value(st));
    sink->return_home.fiber = f->identity;
    sink->return_home.invocation = r->invocation;
    rb_root_store(s, &f->values[slot + 3], rb_heap_value(sink));

    sel = rb_intern(s, "each", 4);
    if (sel == RB_UNDEF) return rb_builtin_fail(s, RB_OOM);
    rb_root_store(s, &f->request.receiver, r->self);
    f->request.selector = sel;
    rb_root_store(s, &f->request.block, rb_heap_value(sink));
    f->request.keywords = RB_UNDEF;
    f->request.args_base = slot;
    f->request.argc = 0;
    f->request.destination = slot;
    f->request.call_flags = 1u | 2u;
    f->continuations[r->continuation].stage = (uint16_t)next_stage;
    return RB_STEP_CALL;
}

/* Comparable: ==, <, <=, >, >=, between?, clamp. */
rb_step rb_comparable_step(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    rb_cont *c = &f->continuations[r->continuation];
    uint32_t base = r->base, argc = r->argc, slot = base + argc;
    rb_value self = r->self;
    int ord = 0;

    if (!c->stage) {
        if (id == B_COMP_BETWEEN) {
            if (argc != 2) goto arity;
            c->flags = 0;
            return cold_send(s, frame, self, "<=>", f->values[base], 1, 1, 4u);
        }
        if (id == B_COMP_CLAMP) {
            rb_value mn, mx;
            if (argc < 1 || argc > 2) goto arity;
            if (argc == 1) {
                rb_range *rng;
                if (!rb_type(f->values[base], RB_T_RANGE))
                    return rb_builtin_error(s, RB_CORE_TYPE_ERROR, "Range required");
                rng = (rb_range *)rb_header_of(f->values[base]);
                if (rng->exclusive && rng->last != RB_NIL)
                    return rb_builtin_error(s, RB_CORE_ARGUMENT_ERROR, "cannot clamp with an exclusive range");
                mn = rng->first; mx = rng->last;
            } else {
                mn = f->values[base]; mx = f->values[base + 1];
            }
            rb_root_store(s, &f->values[slot + 2], mn);
            rb_root_store(s, &f->values[slot + 3], mx);
            if (mn != RB_NIL && mx != RB_NIL) {
                c->flags = 0;
                return cold_send(s, frame, mn, "<=>", mx, 1, 1, 4u);
            }
            if (mn != RB_NIL) {
                c->flags = 1;
                return cold_send(s, frame, self, "<=>", mn, 1, 1, 4u);
            }
            if (mx != RB_NIL) {
                c->flags = 2;
                return cold_send(s, frame, self, "<=>", mx, 1, 1, 4u);
            }
            return rb_builtin_return(s, self);
        }
        if (argc != 1) goto arity;
        if (id == B_COMP_EQ) {
            rb_value other = f->values[base];
            uint32_t i;
            if (self == other) return rb_builtin_return(s, RB_TRUE);
            for (i = frame; i-- > 0;) {
                rb_frame *outer = &f->frames[i];
                if (outer->method && outer->method->builtin_id == B_COMP_EQ &&
                    outer->self == self && f->values[outer->base] == other)
                    return rb_builtin_return(s, RB_FALSE);
            }
            c->flags = 0x10u; /* allow_nil */
        } else {
            c->flags = 0;
        }
        return cold_send(s, frame, self, "<=>", f->values[base], 1, 1, 4u);
    }

    if (c->stage == 1) {
        rb_value res = f->values[slot], sign;
        if (res == RB_NIL) {
            if (c->flags & 0x10u) ord = 2;
            else return rb_builtin_error(s, RB_CORE_ARGUMENT_ERROR, "comparison failed");
        } else {
            sign = rb_integer_order(res, rb_fixnum(0));
            if (sign != RB_NIL) ord = (int)rb_fixnum_get(sign);
            else {
                rb_root_store(s, &f->values[slot + 4], res);
                return cold_send(s, frame, res, ">", rb_fixnum(0), 1, 2, 4u);
            }
        }
    } else if (c->stage == 2) {
        if (rb_truthy(f->values[slot])) ord = 1;
        else return cold_send(s, frame, f->values[slot + 4], "<", rb_fixnum(0), 1, 3, 4u);
    } else {
        ord = rb_truthy(f->values[slot]) ? -1 : 0;
    }

    switch (id) {
    case B_COMP_EQ: return rb_builtin_return(s, ord == 0 ? RB_TRUE : RB_FALSE);
    case B_COMP_LT: return rb_builtin_return(s, ord == -1 ? RB_TRUE : RB_FALSE);
    case B_COMP_LE: return rb_builtin_return(s, ord != 1 ? RB_TRUE : RB_FALSE);
    case B_COMP_GT: return rb_builtin_return(s, ord == 1 ? RB_TRUE : RB_FALSE);
    case B_COMP_GE: return rb_builtin_return(s, ord != -1 ? RB_TRUE : RB_FALSE);
    case B_COMP_BETWEEN:
        if ((c->flags & 0xfu) == 0) {
            if (ord == -1) return rb_builtin_return(s, RB_FALSE);
            c->flags = 1;
            return cold_send(s, frame, self, "<=>", f->values[base + 1], 1, 1, 4u);
        }
        return rb_builtin_return(s, ord != 1 ? RB_TRUE : RB_FALSE);
    case B_COMP_CLAMP:
        if ((c->flags & 0xfu) == 0) {
            if (ord == 1) return rb_builtin_error(s, RB_CORE_ARGUMENT_ERROR, "minimum exceeds maximum");
            c->flags = 1;
            return cold_send(s, frame, self, "<=>", f->values[slot + 2], 1, 1, 4u);
        }
        if ((c->flags & 0xfu) == 1) {
            if (ord == -1) return rb_builtin_return(s, f->values[slot + 2]);
            if (ord == 0) return rb_builtin_return(s, self);
            if (f->values[slot + 3] != RB_NIL) {
                c->flags = 2;
                return cold_send(s, frame, self, "<=>", f->values[slot + 3], 1, 1, 4u);
            }
            return rb_builtin_return(s, self);
        }
        return rb_builtin_return(s, ord == 1 ? f->values[slot + 3] : self);
    default:
        return rb_builtin_error(s, RB_CORE_RUNTIME_ERROR, "unknown Comparable builtin");
    }
arity:
    return rb_builtin_error(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
}

/* Range slow paths: cover?/===, ==, to_a, size. */
rb_step rb_range_step(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    rb_cont *c = &f->continuations[r->continuation];
    uint32_t base = r->base, argc = r->argc, slot = base + argc;
    rb_value self = r->self;
    rb_range *range;

    if (!rb_type(self, RB_T_RANGE))
        return rb_builtin_error(s, RB_CORE_TYPE_ERROR, "Range required");
    range = (rb_range *)rb_header_of(self);

    if (id == B_RANGE_COVER) {
        rb_value val = f->values[base];
        if (argc != 1) goto arity;
        switch (c->stage) {
        case 0:
            if (range->first != RB_NIL)
                return cold_send(s, frame, range->first, "<=>", val, 1, 1, 0);
            goto cover_right;
        case 1:
            if (f->values[slot] == RB_NIL) return rb_builtin_return(s, RB_FALSE);
            return cold_send(s, frame, f->values[slot], ">", rb_fixnum(0), 1, 2, 0);
        case 2:
            if (rb_truthy(f->values[slot])) return rb_builtin_return(s, RB_FALSE);
        cover_right:
            if (range->last == RB_NIL) return rb_builtin_return(s, RB_TRUE);
            return cold_send(s, frame, val, "<=>", range->last, 1, 4, 0);
        case 4:
            if (f->values[slot] == RB_NIL) return rb_builtin_return(s, RB_FALSE);
            return cold_send(s, frame, f->values[slot], range->exclusive ? "<" : "<=",
                             rb_fixnum(0), 1, 5, 0);
        default:
            return rb_builtin_return(s, rb_truthy(f->values[slot]) ? RB_TRUE : RB_FALSE);
        }
    }

    if (id == B_RANGE_EQUAL) {
        rb_value other = f->values[base];
        rb_range *orng;
        if (argc != 1) goto arity;
        if (!rb_type(other, RB_T_RANGE)) return rb_builtin_return(s, RB_FALSE);
        orng = (rb_range *)rb_header_of(other);
        if (!c->stage)
            return cold_send(s, frame, range->first, "==", orng->first, 1, 1, 0);
        if (c->stage == 1) {
            if (!rb_truthy(f->values[slot])) return rb_builtin_return(s, RB_FALSE);
            return cold_send(s, frame, range->last, "==", orng->last, 1, 2, 0);
        }
        return rb_builtin_return(s, (rb_truthy(f->values[slot]) && range->exclusive == orng->exclusive)
                                    ? RB_TRUE : RB_FALSE);
    }

    if (id == B_RANGE_TO_A) {
        rb_array *result;
        if (argc) goto arity;
        if (range->last == RB_NIL)
            return rb_builtin_error(s, RB_CORE_RANGE_ERROR, "cannot convert endless range to an array");
        if (c->stage) return rb_builtin_return(s, f->values[slot + 1]);
        result = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*result), RB_CORE_ARRAY);
        if (!result) return rb_builtin_fail(s, RB_OOM);
        rb_root_store(s, &f->values[slot + 1], rb_heap_value(result));
        return call_each_sink(s, frame, SINK_TO_A, RB_NIL, rb_heap_value(result), RB_NIL, 1);
    }

    /* B_RANGE_SIZE */
    if (argc) goto arity;
    switch (c->stage) {
    case 0: {
        rb_value cnt = range_count(s, range), first = range->first;
        if (cnt == RB_UNDEF) return rb_builtin_fail(s, RB_EXCEPTION);
        if (cnt != RB_NIL) return rb_builtin_return(s, cnt);
        if (rb_is_fixnum(first) || rb_type(first, RB_T_BIGINT))
            return cold_send(s, frame, rb_fixnum(1), "<=>", rb_fixnum(0), 1, 1, 4u);
        if (rb_type(first, RB_T_STRING) || rb_is_symbol(first))
            return rb_builtin_return(s, RB_NIL);
        {
            rb_value succ = rb_intern(s, "succ", 4);
            if (succ == RB_UNDEF) return rb_builtin_fail(s, RB_OOM);
            return cold_send(s, frame, first, "respond_to?", succ, 1, 10, 0);
        }
    }
    case 1: {
        rb_value ord = f->values[slot], sign;
        if (ord == RB_NIL) return rb_builtin_error(s, RB_CORE_ARGUMENT_ERROR, "comparison failed");
        sign = rb_integer_order(ord, rb_fixnum(0));
        if (sign != RB_NIL) {
            c->cursor = (uint64_t)(rb_fixnum_get(sign) + 1);
            goto size_dir;
        }
        rb_root_store(s, &f->values[slot + 4], ord);
        return cold_send(s, frame, ord, ">", rb_fixnum(0), 1, 2, 4u);
    }
    case 2:
        if (rb_truthy(f->values[slot])) { c->cursor = 2; goto size_dir; }
        return cold_send(s, frame, f->values[slot + 4], "<", rb_fixnum(0), 1, 3, 4u);
    case 3:
        c->cursor = rb_truthy(f->values[slot]) ? 0u : 1u;
    size_dir:
        return cold_send(s, frame, range->first, c->cursor == 0u ? "<" : ">", range->last, 1, 5, 4u);
    case 5:
        if (rb_truthy(f->values[slot])) return rb_builtin_return(s, rb_fixnum(0));
        if (c->cursor == 1u) {
            rb_value inf = rb_float_new(s, UINT64_C(0x7ff0000000000000));
            return inf == RB_UNDEF ? rb_builtin_fail(s, RB_OOM) : rb_builtin_return(s, inf);
        }
        return cold_send(s, frame, range->last, "-", range->first, 1, 6, 4u);
    case 6:
        rb_root_store(s, &f->values[slot + 2], f->values[slot]);
        if (range->exclusive)
            return cold_send(s, frame, range->first, "+", f->values[slot + 2], 1, 7, 4u);
        return cold_send(s, frame, f->values[slot + 2], "+", rb_fixnum(1), 1, 9, 4u);
    case 7:
        rb_root_store(s, &f->values[slot + 3], f->values[slot]);
        return cold_send(s, frame, f->values[slot], ">", range->last, 1, 8, 4u);
    case 8:
        if (rb_truthy(f->values[slot]) ||
            rb_integer_order(f->values[slot + 3], range->last) == rb_fixnum(0))
            return rb_builtin_return(s, f->values[slot + 2]);
        return cold_send(s, frame, f->values[slot + 2], "+", rb_fixnum(1), 1, 9, 4u);
    case 9:
        return rb_builtin_return(s, f->values[slot]);
    default: /* stage 10: respond_to?(:succ) */
        if (rb_truthy(f->values[slot])) return rb_builtin_return(s, RB_NIL);
        return rb_builtin_error(s, RB_CORE_TYPE_ERROR, "range start cannot be iterated");
    }
arity:
    return rb_builtin_error(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
}

/* General (non-Integer) Range#each continuation. Uses stages 10..16 with
 * c->flags = 4u so rb_jit_iter never treats it as an Integer range loop. */
rb_step rb_range_each_general(rb_state *s, rb_index frame) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    rb_cont *c = &f->continuations[r->continuation];
    uint32_t base = r->base;
    rb_range *range = (rb_range *)rb_header_of(r->self);

    switch (c->stage) {
    case 0: {
        rb_value succ = rb_intern(s, "succ", 4);
        if (succ == RB_UNDEF) return rb_builtin_fail(s, RB_OOM);
        c->flags = 4u;
        rb_root_store(s, &f->values[base + 2], range->first);
        return cold_send(s, frame, range->first, "respond_to?", succ, 1, 10, 0);
    }
    case 10:
        if (!rb_truthy(f->values[base]))
            return rb_builtin_error(s, RB_CORE_TYPE_ERROR, "range start cannot be iterated");
        goto check_end;
    case 11: {
        rb_value ord = f->values[base], sign;
        if (ord == RB_NIL) return rb_builtin_return(s, r->self);
        sign = rb_integer_order(ord, rb_fixnum(0));
        if (sign != RB_NIL) {
            if (sign == rb_fixnum(1)) return rb_builtin_return(s, r->self);
            if (sign == rb_fixnum(0)) goto at_end;
            goto yield_step;
        }
        rb_root_store(s, &f->values[base + 3], ord);
        return cold_send(s, frame, ord, ">", rb_fixnum(0), 1, 12, 4u);
    }
    case 12:
        if (rb_truthy(f->values[base])) return rb_builtin_return(s, r->self);
        return cold_send(s, frame, f->values[base + 3], "<", rb_fixnum(0), 1, 13, 4u);
    case 13:
        if (!rb_truthy(f->values[base])) goto at_end;
        goto yield_step;
    case 14:
        return cold_send(s, frame, f->values[base + 2], "succ", RB_NIL, 0, 15, 4u);
    case 15:
        rb_root_store(s, &f->values[base + 2], f->values[base]);
    check_end:
        if (range->last == RB_NIL) goto yield_step;
        return cold_send(s, frame, f->values[base + 2], "<=>", range->last, 1, 11, 4u);
    default: /* stage 16: final inclusive yield finished */
        return rb_builtin_return(s, r->self);
    }
at_end:
    if (range->exclusive) return rb_builtin_return(s, r->self);
    rb_root_store(s, &f->values[base], f->values[base + 2]);
    c->stage = 16;
    return rb_push_iter_block(s, frame, base, 1, base + 1);
yield_step:
    rb_root_store(s, &f->values[base], f->values[base + 2]);
    c->stage = 14;
    return rb_push_iter_block(s, frame, base, 1, base + 1);
}

static rb_step make_enumerator(rb_state *s, rb_index frame, unsigned flags) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    uint32_t base = r->base, argc = r->argc, slot = base + argc, i;
    rb_value args_val = RB_NIL, e;
    if (argc) {
        rb_array *args = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*args), RB_CORE_ARRAY);
        if (!args) return rb_builtin_fail(s, RB_OOM);
        rb_root_store(s, &f->values[slot], rb_heap_value(args));
        args->items = rb_mem(s, NULL, 0, (size_t)argc * sizeof(*args->items));
        if (!args->items) return rb_builtin_fail(s, RB_OOM);
        args->capacity = argc;
        for (i = 0; i < argc; ++i)
            rb_gc_store(s, &args->h, &args->items[args->length++], f->values[base + i]);
        args_val = rb_heap_value(args);
    }
    e = rb_enumerator_new(s, r->self, r->method->selector, args_val, RB_NIL, flags);
    return e == RB_UNDEF ? rb_builtin_fail(s, RB_OOM) : rb_builtin_return(s, e);
}

/* Enumerable: find/detect, grep, grep_v, each_with_object, map/collect. */
rb_step rb_enumerable_step(rb_state *s, rb_index frame, unsigned id) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    rb_cont *c = &f->continuations[r->continuation];
    uint32_t base = r->base, argc = r->argc, slot = base + argc;
    rb_value self = r->self;

    if (id == B_ENUM_FIND) {
        if (argc > 1) goto arity;
        if (c->stage == 2) return rb_builtin_return(s, f->values[slot]);
        if (c->stage == 3) {
            rb_array *st = (rb_array *)rb_header_of(f->values[slot + 2]);
            if (st->items[3] == RB_TRUE) return rb_builtin_return(s, st->items[2]);
            goto find_none;
        }
        if (c->stage == 1) {
            rb_array *arr = (rb_array *)rb_header_of(self);
            if (rb_truthy(f->values[slot]))
                return rb_builtin_return(s, f->values[slot + 1]);
            ++c->cursor;
            if (c->cursor < arr->length) {
                rb_root_store(s, &f->values[slot + 1], arr->items[c->cursor]);
                return rb_push_iter_block(s, frame, slot + 1, 1, slot);
            }
            goto find_none;
        }
        if (!rb_type(r->block, RB_T_PROC) && !rb_is_sblock(r->block))
            return make_enumerator(s, frame, 0);
        if (rb_type(self, RB_T_ARRAY)) {
            rb_value each_sel = rb_intern(s, "each", 4);
            rb_ancestor *origin;
            rb_method *entry, *body;
            if (each_sel == RB_UNDEF) return rb_builtin_fail(s, RB_OOM);
            origin = rb_fast_lookup_class(s, self)->lookup_head;
            entry = rb_lookup_chain(&origin, each_sel);
            body = rb_method_body(entry, &origin);
            if (body && !body->code && body->builtin_id == B_EACH) {
                rb_array *arr = (rb_array *)rb_header_of(self);
                if (!arr->length) goto find_none;
                c->flags = 1u;
                c->cursor = 0;
                c->stage = 1;
                rb_root_store(s, &f->values[slot + 1], arr->items[0]);
                return rb_push_iter_block(s, frame, slot + 1, 1, slot);
            }
        }
        return call_each_sink(s, frame, SINK_FIND, r->block, RB_NIL, RB_FALSE, 3);
    find_none:
        if (argc == 1 && f->values[base] != RB_NIL)
            return cold_send(s, frame, f->values[base], "call", RB_NIL, 0, 2, 4u);
        return rb_builtin_return(s, RB_NIL);
    }

    if (id == B_ENUM_GREP || id == B_ENUM_GREP_V) {
        rb_array *matches;
        if (argc != 1) goto arity;
        if (c->stage) return rb_builtin_return(s, f->values[slot + 1]);
        matches = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*matches), RB_CORE_ARRAY);
        if (!matches) return rb_builtin_fail(s, RB_OOM);
        rb_root_store(s, &f->values[slot + 1], rb_heap_value(matches));
        return call_each_sink(s, frame, id == B_ENUM_GREP ? SINK_GREP : SINK_GREP_V,
                              r->block, rb_heap_value(matches), f->values[base], 1);
    }

    if (id == B_ENUM_EACH_WITH_OBJECT) {
        if (argc != 1) goto arity;
        if (c->stage) return rb_builtin_return(s, f->values[base]);
        if (!rb_type(r->block, RB_T_PROC) && !rb_is_sblock(r->block))
            return make_enumerator(s, frame, RB_ENUM_RECEIVER_SIZE);
        return call_each_sink(s, frame, SINK_EACH_WITH_OBJECT, r->block, f->values[base], RB_NIL, 1);
    }

    /* B_ENUM_MAP */
    if (argc) goto arity;
    if (c->stage) return rb_builtin_return(s, f->values[slot + 1]);
    if (!rb_type(r->block, RB_T_PROC) && !rb_is_sblock(r->block))
        return make_enumerator(s, frame, RB_ENUM_RECEIVER_SIZE);
    {
        rb_array *result = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*result), RB_CORE_ARRAY);
        if (!result) return rb_builtin_fail(s, RB_OOM);
        rb_root_store(s, &f->values[slot + 1], rb_heap_value(result));
        return call_each_sink(s, frame, SINK_MAP, r->block, rb_heap_value(result), RB_NIL, 1);
    }
arity:
    return rb_builtin_error(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
}

static rb_status pack_yield_args(rb_state *s, rb_fiber *f, uint32_t base, uint32_t argc, uint32_t out_slot) {
    if (!argc) {
        f->values[out_slot] = RB_NIL;
        return RB_OK;
    }
    if (argc == 1) {
        rb_root_store(s, &f->values[out_slot], f->values[base]);
        return RB_OK;
    }
    {
        rb_array *pack = (rb_array *)rb_object_new(s, RB_T_ARRAY, sizeof(*pack), RB_CORE_ARRAY);
        uint32_t i;
        if (!pack) return RB_OOM;
        rb_root_store(s, &f->values[out_slot], rb_heap_value(pack));
        pack->items = rb_mem(s, NULL, 0, (size_t)argc * sizeof(*pack->items));
        if (!pack->items) return RB_OOM;
        pack->capacity = argc;
        for (i = 0; i < argc; ++i)
            rb_gc_store(s, &pack->h, &pack->items[pack->length++], f->values[base + i]);
        return RB_OK;
    }
}

/* Range#each has already resolved and entered the private Enumerable#map
 * sink. Keep both frames visible to exceptions and suspended Fibers. Only
 * recycle an ordinary one-argument block that still has no escaped locals.
 * All exits, polls and growing appends use the original continuation. */
RB_NOINLINE int rb_enum_map_advance(rb_state *s, rb_fiber *f, rb_frame *block, rb_value value) {
    rb_frame *sink=block-1, *each=sink-1;
    const rb_code *code=block->code;
    if (each->flags!=RB_F_BUILTIN || !each->method || each->method->builtin_id!=B_RANGE_EACH ||
        sink->argc!=1 || !rb_type(sink->self,RB_T_ARRAY) ||
        (block->flags & (RB_F_LAZY_ENV|RB_F_LAMBDA|RB_F_LIVE_OUTER))!=RB_F_LAZY_ENV ||
        (code->flags & (C_BLOCK|C_DECOMPOSE|C_ARGMAP))!=C_BLOCK ||
        !(code->h.flags & RB_CODE_SIMPLE_PARAMETERS) || code->simple_arity!=1 ||
        block->argc!=1 || block->destination!=sink->base+1 ||
        !s->fast_alloc || s->heap_limit!=SIZE_MAX || s->next_identity>=UINT64_MAX-1 ||
        rb_gc_observed || s->gc.phase!=RB_GC_IDLE || s->gc.debt>=s->gc.threshold ||
        (s->flags & RB_STRESS) || rb_thread_has_interrupt(s)) return 0;
    rb_cont *c=&f->continuations[each->continuation];
    rb_array *st=(rb_array *)rb_header_of(sink->self);
    if (c->stage!=1 || c->flags>1 || st->items[0]!=rb_fixnum(SINK_MAP) ||
        f->values[sink->base+2]!=rb_fixnum(1)) return 0;
    int64_t next=(int64_t)c->cursor+1, end=(int64_t)c->limit;
    if (c->flags ? next>=end : next>end) return 0;
    rb_array *res=(rb_array *)rb_header_of(st->items[2]);
    if (res->length>=res->capacity) return 0;
    rb_gc_store(s,&res->h,&res->items[res->length],value);
    ++res->length;
    ++res->mutation;
    c->cursor=(uint64_t)next;
    sink->invocation=++s->next_identity;
    block->invocation=++s->next_identity;
    block->pc=0;
    f->values[each->base]=f->values[sink->base]=f->values[block->base]=rb_fixnum(next);
    for (uint32_t i=1;i<block->nslot;++i) f->values[block->base+i]=RB_NIL;
    /* Finish the sink (ENUM_YIELD, FINISH), resume each and enter the next
     * ENUM_YIELD. The literal block starts at zero, just like push_proc. */
    s->instructions+=4;
    return 1;
}

/* Unified C sink handler for OP_ENUM_YIELD when r->self is a 4-element sink
 * state array [kind, user_block, result_or_obj, pattern_or_found].
 * Uses frame scratch slots [slot+0..slot+3] (slot = base + argc):
 *   slot+0: callback result destination
 *   slot+1: continuation stage fixnum (nil -> 0)
 *   slot+2: packed entry
 *   slot+3: multi-value packet marker / second argument */
rb_step rb_enum_yield_step(rb_state *s, rb_index frame, int *done) {
    rb_fiber *f = s->current;
    rb_frame *r = &f->frames[frame];
    uint32_t base = r->base, argc = r->argc, slot = base + argc;
    rb_array *st = (rb_array *)rb_header_of(r->self);
    int kind = (int)rb_fixnum_get(st->items[0]);
    int stage = f->values[slot + 1] == RB_NIL ? 0 : (int)rb_fixnum_get(f->values[slot + 1]);
    rb_status status;

    *done = 0;
    switch (kind) {
    case SINK_TO_A:
        status = pack_yield_args(s, f, base, argc, slot + 2);
        if (status != RB_OK) return mixin_fail(s, status);
        status = rb_array_append(s, (rb_array *)rb_header_of(st->items[2]), f->values[slot + 2]);
        if (status != RB_OK) return mixin_fail(s, status);
        *done = 1;
        return RB_STEP_DISPATCH;

    case SINK_FIND:
        if (!stage) {
            rb_proc *ub = (rb_proc *)rb_header_of(st->items[1]);
            status = pack_yield_args(s, f, base, argc, slot + 2);
            if (status != RB_OK) return mixin_fail(s, status);
            f->values[slot + 1] = rb_fixnum(1);
            status = argc >= 2
                ? rb_push_proc_blockarg(s, ub, slot + 2, slot)
                : rb_push_proc(s, ub, argc, slot + 2, slot);
            return status == RB_OK ? RB_STEP_DISPATCH : mixin_fail(s, status);
        }
        if (rb_truthy(f->values[slot])) {
            rb_gc_store(s, &st->h, &st->items[3], RB_TRUE);
            rb_gc_store(s, &st->h, &st->items[2], f->values[slot + 2]);
            *done = 2;
            return RB_STEP_TRANSFER;
        }
        *done = 1;
        return RB_STEP_DISPATCH;

    case SINK_GREP:
    case SINK_GREP_V:
        if (!stage) {
            status = pack_yield_args(s, f, base, argc, slot + 2);
            if (status != RB_OK) return mixin_fail(s, status);
            rb_root_store(s, &f->values[slot + 3],
                          argc >= 2 ? f->values[slot + 2] : rb_fixnum((int64_t)argc));
            f->values[slot + 1] = rb_fixnum(1);
            rb_root_store(s, &f->request.receiver, st->items[3]);
            f->request.selector = s->core[RB_CORE_CASE_EQ_SELECTOR];
            f->request.block = RB_NIL;
            f->request.keywords = RB_UNDEF;
            f->request.args_base = slot + 2;
            f->request.argc = 1;
            f->request.destination = slot;
            f->request.call_flags = 4u;
            return RB_STEP_CALL;
        }
        if (stage == 1) {
            int matched = rb_truthy(f->values[slot]);
            if (kind == SINK_GREP_V) matched = !matched;
            if (!matched) { *done = 1; return RB_STEP_DISPATCH; }
            if (st->items[1] != RB_NIL) {
                rb_proc *ub = (rb_proc *)rb_header_of(st->items[1]);
                f->values[slot + 1] = rb_fixnum(2);
                status = rb_type(f->values[slot + 3], RB_T_ARRAY)
                    ? rb_push_proc_blockarg(s, ub, slot + 2, slot)
                    : rb_push_proc(s, ub, (uint32_t)rb_fixnum_get(f->values[slot + 3]), slot + 2, slot);
                return status == RB_OK ? RB_STEP_DISPATCH : mixin_fail(s, status);
            }
            status = rb_array_append(s, (rb_array *)rb_header_of(st->items[2]), f->values[slot + 2]);
            if (status != RB_OK) return mixin_fail(s, status);
            *done = 1;
            return RB_STEP_DISPATCH;
        }
        status = rb_array_append(s, (rb_array *)rb_header_of(st->items[2]), f->values[slot]);
        if (status != RB_OK) return mixin_fail(s, status);
        *done = 1;
        return RB_STEP_DISPATCH;

    case SINK_EACH_WITH_OBJECT:
        if (!stage) {
            rb_proc *ub = (rb_proc *)rb_header_of(st->items[1]);
            status = pack_yield_args(s, f, base, argc, slot + 2);
            if (status != RB_OK) return mixin_fail(s, status);
            rb_root_store(s, &f->values[slot + 3], st->items[2]);
            f->values[slot + 1] = rb_fixnum(1);
            status = rb_push_proc(s, ub, 2, slot + 2, slot);
            return status == RB_OK ? RB_STEP_DISPATCH : mixin_fail(s, status);
        }
        *done = 1;
        return RB_STEP_DISPATCH;

    case SINK_MAP:
        if (!stage) {
            rb_proc *ub = (rb_proc *)rb_header_of(st->items[1]);
            f->values[slot + 1] = rb_fixnum(1);
            status = rb_push_proc(s, ub, argc, base, slot);
            return status == RB_OK ? RB_STEP_DISPATCH : mixin_fail(s, status);
        }
        status = rb_array_append(s, (rb_array *)rb_header_of(st->items[2]), f->values[slot]);
        if (status != RB_OK) return mixin_fail(s, status);
        *done = 1;
        return RB_STEP_DISPATCH;

    default:
        return rb_builtin_error(s, RB_CORE_RUNTIME_ERROR, "invalid Enumerable sink");
    }
}
