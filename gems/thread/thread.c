/* Standard Thread, Mutex, ConditionVariable, Queue, SizedQueue, and Kernel#sleep gem. */
#include "rb_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <ruby_gem.h>

static uint32_t current_tid(rb_state *s) {
    return s->active_thread ? s->active_thread->thread_id : 1u;
}

static rb_status get_thread(rb_handle_scope *sc, rb_handle h, rb_thread **out) {
    rb_value v;
    RB_TRY(rb_handle_get(sc, h, &v));
    if (!rb_type(v, RB_T_THREAD)) return rb_fail(sc->state, RB_CORE_TYPE_ERROR, "Thread required");
    *out = (rb_thread *)rb_header_of(v);
    return RB_OK;
}

static rb_status timeout_to_ns(rb_handle_scope *sc, rb_handle h, int64_t *ns_out) {
    rb_type_tag t;
    RB_TRY(rb_value_type(sc, h, &t));
    if (t == RB_TYPE_NIL) { *ns_out = -1; return RB_OK; }
    double sec = 0.0;
    RB_TRY(rb_get_number(sc, h, &sec));
    if (isnan(sec)) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "time interval must not be NaN");
    if (sec < 0.0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "time interval must not be negative");
    if (sec >= 31536000.0) *ns_out = INT64_C(31536000000000000);
    else *ns_out = (int64_t)(sec * 1e9);
    return RB_OK;
}

/* ---- Thread class methods ---- */

static rb_status th_cls_new(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    int has_blk = 0;
    rb_handle blk, arr_h;
    rb_value proc_v, args_v = RB_NIL;
    rb_thread *t = NULL;
    (void)self; (void)ctx;
    RB_TRY(rb_block_given(sc, &has_blk));
    if (!has_blk) return rb_thread_error(s, "must be called with a block");
    RB_TRY(rb_get_block(sc, &blk));
    RB_TRY(rb_handle_get(sc, blk, &proc_v));
    if (argc > 0) {
        RB_TRY(rb_make_array(sc, argc, args, &arr_h));
        RB_TRY(rb_handle_get(sc, arr_h, &args_v));
    }
    RB_TRY(rb_thread_spawn(s, proc_v, args_v, &t));
    return rb_handle_push(sc, rb_heap_value(t), out);
}

static rb_status th_cls_current(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    rb_thread *t;
    (void)self; (void)args; (void)ctx;
    if (argc != 0) return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    t = s->active_thread ? s->active_thread : rb_thread_ensure_main(s);
    if (!t) return RB_OOM;
    return rb_handle_push(sc, rb_heap_value(t), out);
}

static rb_status th_cls_main(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    rb_thread *t;
    (void)self; (void)args; (void)ctx;
    if (argc != 0) return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    t = rb_thread_ensure_main(s);
    if (!t) return RB_OOM;
    return rb_handle_push(sc, rb_heap_value(t), out);
}

static rb_status th_cls_list(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    rb_handle arr;
    (void)self; (void)args; (void)ctx;
    if (argc != 0) return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    if (!rb_thread_ensure_main(s)) return RB_OOM;
    RB_TRY(rb_make_array_cap(sc, s->thread_count, &arr));
    for (rb_thread *cur = s->threads_head; cur; cur = cur->next_live) {
        if (cur->status != RB_THREAD_DEAD) {
            rb_handle th;
            RB_TRY(rb_handle_push(sc, rb_heap_value(cur), &th));
            RB_TRY(rb_array_push(sc, arr, th));
        }
    }
    *out = arr;
    return RB_OK;
}

static rb_status th_cls_pass(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    (void)self; (void)args; (void)ctx;
    if (argc != 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(rb_thread_pass(sc->state));
    return rb_make_nil(sc, out);
}

static rb_status th_cls_stop(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    (void)self; (void)args; (void)ctx;
    if (argc != 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(rb_thread_stop(sc->state));
    return rb_make_nil(sc, out);
}

static rb_status th_cls_exit(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    rb_thread *cur;
    (void)self; (void)args; (void)out; (void)ctx;
    if (argc != 0) return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    cur = s->active_thread ? s->active_thread : rb_thread_ensure_main(s);
    if (!cur) return RB_OOM;
    RB_TRY(rb_thread_interrupt(s, cur, RB_INTR_KILL, RB_NIL));
    return rb_thread_check_interrupts(s);
}

static rb_status th_cls_kill(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    rb_thread *t = NULL;
    (void)self; (void)ctx;
    if (argc != 1) return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(get_thread(sc, args[0], &t));
    RB_TRY(rb_thread_interrupt(s, t, RB_INTR_KILL, RB_NIL));
    if (t == s->active_thread || (t->is_main && !s->active_thread))
        return rb_thread_check_interrupts(s);
    *out = args[0];
    return RB_OK;
}

static rb_status th_cls_flag(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                             const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    int op = (int)(uintptr_t)ctx; /* 0=abort, 1=abort=, 2=report, 3=report= */
    (void)self;
    if ((op & 1) ? (argc != 1) : (argc != 0))
        return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    if (op == 0) return rb_make_bool(sc, s->thread_abort_on_exception != 0, out);
    if (op == 2) return rb_make_bool(sc, s->thread_report_on_exception != 0, out);
    int tr = 0;
    RB_TRY(rb_is_truthy(sc, args[0], &tr));
    if (op == 1) s->thread_abort_on_exception = (uint8_t)tr;
    else s->thread_report_on_exception = (uint8_t)tr;
    return rb_make_bool(sc, tr, out);
}

/* ---- Thread instance methods ---- */

static rb_status th_join(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_thread *t = NULL;
    int64_t timeout_ns = -1;
    int timed_out = 0;
    (void)ctx;
    if (argc > 1) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(get_thread(sc, self, &t));
    if (argc == 1) {
        rb_type_tag tag;
        RB_TRY(rb_value_type(sc, args[0], &tag));
        if (tag != RB_TYPE_NIL) {
            double sec = 0.0;
            RB_TRY(rb_get_number(sc, args[0], &sec));
            if (sec <= 0.0) timeout_ns = 0;
            else if (sec >= 31536000.0) timeout_ns = INT64_C(31536000000000000);
            else timeout_ns = (int64_t)(sec * 1e9);
        }
    }
    RB_TRY(rb_thread_join(sc->state, t, timeout_ns, &timed_out));
    if (timed_out) return rb_make_nil(sc, out);
    *out = self;
    return RB_OK;
}

static rb_status th_value(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_thread *t = NULL;
    (void)args; (void)ctx;
    if (argc != 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(get_thread(sc, self, &t));
    RB_TRY(rb_thread_join(sc->state, t, -1, NULL));
    return rb_handle_push(sc, t->value, out);
}

static rb_status th_status(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    rb_thread *t = NULL;
    int mode = (int)(uintptr_t)ctx; /* 0=status, 1=alive?, 2=stop? */
    (void)args;
    if (argc != 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(get_thread(sc, self, &t));
    if (mode == 1) return rb_make_bool(sc, t->status != RB_THREAD_DEAD, out);
    if (mode == 2) return rb_make_bool(sc, t->status == RB_THREAD_SLEEP || t->status == RB_THREAD_DEAD, out);
    switch (t->status) {
    case RB_THREAD_NEW:
    case RB_THREAD_RUN: return rb_make_string(sc, "run", 3, out);
    case RB_THREAD_SLEEP: return rb_make_string(sc, "sleep", 5, out);
    case RB_THREAD_ABORTING: return rb_make_string(sc, "aborting", 8, out);
    default:
        if (t->exception != RB_NIL) return rb_make_nil(sc, out);
        return rb_make_bool(sc, 0, out);
    }
}

static rb_status th_kill(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    rb_thread *t = NULL;
    (void)args; (void)ctx;
    if (argc != 0) return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(get_thread(sc, self, &t));
    RB_TRY(rb_thread_interrupt(s, t, RB_INTR_KILL, RB_NIL));
    if (t == s->active_thread || (t->is_main && !s->active_thread))
        return rb_thread_check_interrupts(s);
    *out = self;
    return RB_OK;
}

static rb_status th_wakeup(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    rb_thread *t = NULL;
    int do_run = (int)(uintptr_t)ctx;
    (void)args;
    if (argc != 0) return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(get_thread(sc, self, &t));
    if (t->status == RB_THREAD_DEAD) return rb_thread_error(s, "killed thread");
    RB_TRY(rb_thread_interrupt(s, t, RB_INTR_WAKE, RB_NIL));
    if (do_run) RB_TRY(rb_thread_pass(s));
    *out = self;
    return RB_OK;
}

static rb_status th_raise(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    rb_thread *t = NULL;
    rb_handle exc_h;
    rb_value exc_v;
    (void)ctx;
    if (argc > 3) return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(get_thread(sc, self, &t));
    if (t->status == RB_THREAD_DEAD) return rb_make_nil(sc, out);
    if (argc == 0) {
        rb_handle cls;
        RB_TRY(rb_get_constant(sc, NULL, "RuntimeError", &cls));
        RB_TRY(rb_call(sc, cls, "exception", 0, NULL, &exc_h));
    } else if (argc == 1) {
        rb_type_tag tag;
        RB_TRY(rb_value_type(sc, args[0], &tag));
        if (tag == RB_TYPE_STRING) {
            rb_handle cls;
            RB_TRY(rb_get_constant(sc, NULL, "RuntimeError", &cls));
            RB_TRY(rb_call(sc, cls, "exception", 1, &args[0], &exc_h));
        } else if (tag == RB_TYPE_EXCEPTION) {
            exc_h = args[0];
        } else {
            RB_TRY(rb_call(sc, args[0], "exception", 0, NULL, &exc_h));
        }
    } else {
        RB_TRY(rb_call(sc, args[0], "exception", 1, &args[1], &exc_h));
    }
    RB_TRY(rb_handle_get(sc, exc_h, &exc_v));
    if (!rb_type(exc_v, RB_T_EXCEPTION))
        return rb_fail(s, RB_CORE_TYPE_ERROR, "exception class/object expected");
    RB_TRY(rb_thread_interrupt(s, t, RB_INTR_RAISE, exc_v));
    if (t == s->active_thread || (t->is_main && !s->active_thread))
        return rb_thread_check_interrupts(s);
    return rb_make_nil(sc, out);
}

static rb_status normalize_tlocal_key(rb_handle_scope *sc, rb_handle key, rb_handle *sym_out) {
    rb_type_tag t;
    RB_TRY(rb_value_type(sc, key, &t));
    if (t == RB_TYPE_SYMBOL) { *sym_out = key; return RB_OK; }
    if (t == RB_TYPE_STRING) {
        const char *p; size_t len;
        RB_TRY(rb_string_view(sc, key, &p, &len));
        return rb_make_symbol(sc, p, len, sym_out);
    }
    return rb_fail(sc->state, RB_CORE_TYPE_ERROR, "key must be a Symbol or String");
}

static rb_status ensure_thread_locals(rb_handle_scope *sc, rb_thread *t, rb_handle *locals_out) {
    if (t->locals == RB_NIL) {
        rb_value h = rb_hash_new(sc->state);
        if (h == RB_UNDEF) return RB_OOM;
        rb_gc_store(sc->state, &t->h, &t->locals, h);
    }
    return rb_handle_push(sc, t->locals, locals_out);
}

static rb_status th_local_get(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    rb_thread *t = NULL;
    rb_handle sym, locals;
    int found = 0;
    int mode = (int)(uintptr_t)ctx; /* 0=[], 1=key?, 2=keys, 3=fetch */
    RB_TRY(get_thread(sc, self, &t));
    if (mode == 2) {
        if (argc != 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
        if (t->locals == RB_NIL) return rb_make_array(sc, 0, NULL, out);
        RB_TRY(rb_handle_push(sc, t->locals, &locals));
        return rb_call(sc, locals, "keys", 0, NULL, out);
    }
    if (mode == 3) {
        if (argc < 1 || argc > 2) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    } else if (argc != 1) {
        return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    }
    RB_TRY(normalize_tlocal_key(sc, args[0], &sym));
    if (t->locals != RB_NIL) {
        RB_TRY(rb_handle_push(sc, t->locals, &locals));
        RB_TRY(rb_hash_get(sc, locals, sym, out, &found));
    }
    if (mode == 1) return rb_make_bool(sc, found, out);
    if (mode == 0) return found ? RB_OK : rb_make_nil(sc, out);
    if (found) return RB_OK;
    {
        int has_blk = 0;
        RB_TRY(rb_block_given(sc, &has_blk));
        if (has_blk) return rb_yield(sc, 1, &sym, out);
        if (argc == 2) { *out = args[1]; return RB_OK; }
        return rb_fail(sc->state, RB_CORE_KEY_ERROR, "key not found");
    }
}

static rb_status th_local_set(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    rb_thread *t = NULL;
    rb_handle sym, locals, ignored;
    rb_type_tag vt;
    (void)ctx;
    if (argc != 2) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(get_thread(sc, self, &t));
    RB_TRY(normalize_tlocal_key(sc, args[0], &sym));
    RB_TRY(rb_value_type(sc, args[1], &vt));
    if (vt == RB_TYPE_NIL) {
        if (t->locals != RB_NIL) {
            RB_TRY(rb_handle_push(sc, t->locals, &locals));
            RB_TRY(rb_call(sc, locals, "delete", 1, &sym, &ignored));
        }
    } else {
        RB_TRY(ensure_thread_locals(sc, t, &locals));
        RB_TRY(rb_hash_set(sc, locals, sym, args[1]));
    }
    *out = args[1];
    return RB_OK;
}

static rb_status th_attr(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_thread *t = NULL;
    int op = (int)(uintptr_t)ctx; /* 0=name,1=name=,2=priority,3=priority=,4=abort,5=abort=,6=report,7=report= */
    if ((op & 1) ? (argc != 1) : (argc != 0))
        return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(get_thread(sc, self, &t));
    switch (op) {
    case 0: return rb_handle_push(sc, t->name, out);
    case 1: {
        rb_type_tag tag; rb_value v;
        RB_TRY(rb_value_type(sc, args[0], &tag));
        if (tag != RB_TYPE_NIL && tag != RB_TYPE_STRING)
            return rb_fail(sc->state, RB_CORE_TYPE_ERROR, "String or nil required");
        RB_TRY(rb_handle_get(sc, args[0], &v));
        rb_gc_store(sc->state, &t->h, &t->name, v);
        *out = args[0];
        return RB_OK;
    }
    case 2: return rb_make_integer(sc, t->priority, out);
    case 3: {
        int64_t p = 0;
        RB_TRY(rb_to_integer(sc, args[0], &p));
        t->priority = (int32_t)p;
        *out = args[0];
        return RB_OK;
    }
    case 4: return rb_make_bool(sc, t->abort_on_exception != 0, out);
    case 5: {
        int tr = 0; RB_TRY(rb_is_truthy(sc, args[0], &tr));
        t->abort_on_exception = (uint8_t)tr;
        return rb_make_bool(sc, tr, out);
    }
    case 6: return rb_make_bool(sc, t->report_on_exception != 0, out);
    default: {
        int tr = 0; RB_TRY(rb_is_truthy(sc, args[0], &tr));
        t->report_on_exception = (uint8_t)tr;
        return rb_make_bool(sc, tr, out);
    }
    }
}

/* ---- Kernel#sleep ---- */

static rb_status kernel_sleep(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t duration_ns = -1, elapsed_ns = 0;
    (void)self; (void)ctx;
    if (argc > 1) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    if (argc == 1) RB_TRY(timeout_to_ns(sc, args[0], &duration_ns));
    RB_TRY(rb_thread_sleep_ns(sc->state, duration_ns, &elapsed_ns));
    return rb_make_integer(sc, (elapsed_ns + INT64_C(500000000)) / INT64_C(1000000000), out);
}

/* ---- Mutex (Thread::Mutex) ---- */

typedef struct rb_ruby_mutex {
    uint32_t owner_tid;
    uint32_t waiting;
} rb_ruby_mutex;

/* MSVC cannot statically initialize a callback with dllimport free. */
static void release_sync(void *payload) { free(payload); }
static const rb_data_type rb_mutex_type = { release_sync, NULL };

static rb_status mutex_lock_impl(rb_state *s, rb_ruby_mutex *m) {
    uint32_t tid = current_tid(s);
    if (m->owner_tid == tid) return rb_thread_error(s, "deadlock; recursive locking");
    while (m->owner_tid != 0u) {
        ++m->waiting;
        rb_status st = rb_thread_wait_cond(s, -1, NULL);
        --m->waiting;
        if (st != RB_OK) return st;
    }
    m->owner_tid = tid;
    return RB_OK;
}

static rb_status mutex_unlock_impl(rb_state *s, rb_ruby_mutex *m) {
    uint32_t tid = current_tid(s);
    if (m->owner_tid == 0u)
        return rb_thread_error(s, "Attempt to unlock a mutex which is not locked");
    if (m->owner_tid != tid)
        return rb_thread_error(s, "Attempt to unlock a mutex which is locked by another thread");
    m->owner_tid = 0u;
    if (m->waiting > 0u) rb_thread_signal_waiters(s);
    return RB_OK;
}

static rb_status mutex_new(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    (void)args; (void)ctx;
    if (argc != 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    rb_ruby_mutex *m = (rb_ruby_mutex *)calloc(1, sizeof(*m));
    if (!m) return RB_OOM;
    rb_status st = rb_wrap_data(sc, self, &rb_mutex_type, m, NULL, out);
    if (st != RB_OK) { free(m); return st; }
    return RB_OK;
}

static rb_status mutex_op(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *ctx) {
    void *ptr = NULL;
    rb_ruby_mutex *m;
    int op = (int)(uintptr_t)ctx; /* 0=lock, 1=try_lock, 2=unlock, 3=locked?, 4=owned?, 5=synchronize, 6=sleep */
    if (op == 6 ? (argc > 1) : (argc != 0))
        return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(rb_get_data(sc, self, &rb_mutex_type, &ptr, NULL));
    m = (rb_ruby_mutex *)ptr;
    switch (op) {
    case 0:
        RB_TRY(mutex_lock_impl(sc->state, m));
        *out = self;
        return RB_OK;
    case 1:
        if (m->owner_tid != 0u) return rb_make_bool(sc, 0, out);
        m->owner_tid = current_tid(sc->state);
        return rb_make_bool(sc, 1, out);
    case 2:
        RB_TRY(mutex_unlock_impl(sc->state, m));
        *out = self;
        return RB_OK;
    case 3:
        return rb_make_bool(sc, m->owner_tid != 0u, out);
    case 4:
        return rb_make_bool(sc, m->owner_tid != 0u && m->owner_tid == current_tid(sc->state), out);
    case 5: {
        int has_blk = 0;
        RB_TRY(rb_block_given(sc, &has_blk));
        if (!has_blk) return rb_thread_error(sc->state, "must be called with a block");
        RB_TRY(mutex_lock_impl(sc->state, m));
        rb_status st = rb_yield(sc, 0, NULL, out);
        if (m->owner_tid == current_tid(sc->state)) {
            m->owner_tid = 0u;
            if (m->waiting > 0u) rb_thread_signal_waiters(sc->state);
        }
        return st;
    }
    default: {
        int64_t duration_ns = -1, elapsed_ns = 0;
        if (argc == 1) RB_TRY(timeout_to_ns(sc, args[0], &duration_ns));
        RB_TRY(mutex_unlock_impl(sc->state, m));
        rb_status st = rb_thread_sleep_ns(sc->state, duration_ns, &elapsed_ns);
        /* Re-acquire mutex before returning or propagating exception. */
        rb_handle saved_err = {0};
        if (st == RB_EXCEPTION) (void)rb_handle_push(sc, sc->state->pending_error, &saved_err);
        while (m->owner_tid != 0u) {
            ++m->waiting;
            (void)rb_thread_wait_cond(sc->state, -1, NULL);
            --m->waiting;
        }
        m->owner_tid = current_tid(sc->state);
        if (st == RB_EXCEPTION && saved_err.state) {
            rb_value ev;
            if (rb_handle_get(sc, saved_err, &ev) == RB_OK)
                rb_root_store(sc->state, &sc->state->pending_error, ev);
        }
        if (st != RB_OK) return st;
        return rb_make_integer(sc, (elapsed_ns + INT64_C(500000000)) / INT64_C(1000000000), out);
    }
    }
}

/* ---- ConditionVariable (Thread::ConditionVariable) ---- */

typedef struct rb_ruby_cv {
    uint64_t signal_seq;
    uint64_t wake_tickets;
    uint32_t waiters;
} rb_ruby_cv;

static const rb_data_type rb_cv_type = { release_sync, NULL };

static rb_status cv_new(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                        const rb_handle *args, rb_handle *out, void *ctx) {
    (void)args; (void)ctx;
    if (argc != 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    rb_ruby_cv *cv = (rb_ruby_cv *)calloc(1, sizeof(*cv));
    if (!cv) return RB_OOM;
    rb_status st = rb_wrap_data(sc, self, &rb_cv_type, cv, NULL, out);
    if (st != RB_OK) { free(cv); return st; }
    return RB_OK;
}

static rb_status cv_wait(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s = sc->state;
    void *cptr = NULL, *mptr = NULL;
    rb_ruby_cv *cv;
    rb_ruby_mutex *m;
    int64_t timeout_ns = -1;
    uint64_t deadline = 0, my_seq;
    rb_status st = RB_OK;
    (void)ctx;
    if (argc < 1 || argc > 2) return rb_fail(s, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(rb_get_data(sc, self, &rb_cv_type, &cptr, NULL));
    RB_TRY(rb_get_data(sc, args[0], &rb_mutex_type, &mptr, NULL));
    cv = (rb_ruby_cv *)cptr;
    m = (rb_ruby_mutex *)mptr;
    if (argc == 2) RB_TRY(timeout_to_ns(sc, args[1], &timeout_ns));
    if (timeout_ns > 0) deadline = rb_monotonic_ns() + (uint64_t)timeout_ns;

    RB_TRY(mutex_unlock_impl(s, m));
    my_seq = cv->signal_seq;
    ++cv->waiters;
    while (cv->signal_seq == my_seq && cv->wake_tickets == 0u) {
        int to = 0;
        int64_t wait_ns = -1;
        if (timeout_ns == 0) break;
        if (timeout_ns > 0) {
            uint64_t now = rb_monotonic_ns();
            if (now >= deadline) break;
            wait_ns = (int64_t)(deadline - now);
        }
        st = rb_thread_wait_cond(s, wait_ns, &to);
        if (st != RB_OK || to) break;
    }
    if (cv->signal_seq == my_seq && cv->wake_tickets > 0u) --cv->wake_tickets;
    --cv->waiters;

    /* Re-acquire mutex before returning or propagating exception. */
    {
        rb_handle saved_err = {0};
        if (st == RB_EXCEPTION) (void)rb_handle_push(sc, s->pending_error, &saved_err);
        while (m->owner_tid != 0u) {
            ++m->waiting;
            (void)rb_thread_wait_cond(s, -1, NULL);
            --m->waiting;
        }
        m->owner_tid = current_tid(s);
        if (st == RB_EXCEPTION && saved_err.state) {
            rb_value ev;
            if (rb_handle_get(sc, saved_err, &ev) == RB_OK)
                rb_root_store(s, &s->pending_error, ev);
        }
    }
    if (st != RB_OK) return st;
    *out = self;
    return RB_OK;
}

static rb_status cv_notify(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    void *cptr = NULL;
    rb_ruby_cv *cv;
    int broadcast = (int)(uintptr_t)ctx;
    (void)args;
    if (argc != 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(rb_get_data(sc, self, &rb_cv_type, &cptr, NULL));
    cv = (rb_ruby_cv *)cptr;
    if (cv->waiters > 0u) {
        if (broadcast) { ++cv->signal_seq; cv->wake_tickets = 0u; }
        else { ++cv->wake_tickets; }
        rb_thread_signal_waiters(sc->state);
    }
    *out = self;
    return RB_OK;
}

/* ---- Queue & SizedQueue (Thread::Queue, Thread::SizedQueue) ---- */

typedef struct rb_ruby_queue {
    int64_t max; /* <= 0 unbounded, > 0 SizedQueue capacity */
    uint32_t head;
    uint32_t pop_waiters;
    uint32_t push_waiters;
    int closed;
} rb_ruby_queue;

static const rb_data_type rb_queue_type = { release_sync, NULL };
static const rb_data_type rb_sized_queue_type = { release_sync, &rb_queue_type };

static rb_status queue_new(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    int sized = (int)(uintptr_t)ctx;
    int64_t max = 0;
    if (sized) {
        if (argc != 1) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
        RB_TRY(rb_to_integer(sc, args[0], &max));
        if (max <= 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "queue size must be positive");
    } else if (argc != 0) {
        return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    }
    rb_handle storage;
    RB_TRY(rb_make_array_cap(sc, 8, &storage));
    rb_ruby_queue *q = (rb_ruby_queue *)calloc(1, sizeof(*q));
    if (!q) return RB_OOM;
    q->max = max;
    rb_status st = rb_wrap_data(sc, self, sized ? &rb_sized_queue_type : &rb_queue_type,
                                q, &storage, out);
    if (st != RB_OK) { free(q); return st; }
    return RB_OK;
}

static rb_status queue_len_val(rb_handle_scope *sc, rb_handle storage, const rb_ruby_queue *q, size_t *out) {
    size_t raw = 0;
    RB_TRY(rb_array_length(sc, storage, &raw));
    *out = raw > q->head ? raw - q->head : 0;
    return RB_OK;
}

static rb_status queue_push(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    void *ptr = NULL; rb_handle storage;
    rb_ruby_queue *q;
    int non_block = 0;
    (void)ctx;
    if (argc < 1 || argc > 2) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    if (argc == 2) RB_TRY(rb_is_truthy(sc, args[1], &non_block));
    RB_TRY(rb_get_data(sc, self, &rb_queue_type, &ptr, &storage));
    q = (rb_ruby_queue *)ptr;
    if (q->closed) return rb_gem_raise(sc, "ClosedQueueError", "queue closed");
    if (q->max > 0) {
        for (;;) {
            size_t len = 0;
            RB_TRY(queue_len_val(sc, storage, q, &len));
            if ((int64_t)len < q->max) break;
            if (non_block) return rb_thread_error(sc->state, "queue full");
            ++q->push_waiters;
            rb_status st = rb_thread_wait_cond(sc->state, -1, NULL);
            --q->push_waiters;
            if (st != RB_OK) return st;
            if (q->closed) return rb_gem_raise(sc, "ClosedQueueError", "queue closed");
        }
    }
    RB_TRY(rb_array_push(sc, storage, args[0]));
    if (q->pop_waiters > 0u) rb_thread_signal_waiters(sc->state);
    *out = self;
    return RB_OK;
}

static rb_status queue_pop(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *ctx) {
    void *ptr = NULL; rb_handle storage;
    rb_ruby_queue *q;
    int non_block = 0;
    (void)ctx;
    if (argc > 1) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    if (argc == 1) RB_TRY(rb_is_truthy(sc, args[0], &non_block));
    RB_TRY(rb_get_data(sc, self, &rb_queue_type, &ptr, &storage));
    q = (rb_ruby_queue *)ptr;
    for (;;) {
        size_t len = 0;
        RB_TRY(queue_len_val(sc, storage, q, &len));
        if (len > 0) break;
        if (q->closed) return rb_make_nil(sc, out);
        if (non_block) return rb_thread_error(sc->state, "queue empty");
        ++q->pop_waiters;
        rb_status st = rb_thread_wait_cond(sc->state, -1, NULL);
        --q->pop_waiters;
        if (st != RB_OK) return st;
    }
    rb_handle item, nil_h;
    size_t raw = 0;
    RB_TRY(rb_array_get(sc, storage, q->head, &item));
    RB_TRY(rb_make_nil(sc, &nil_h));
    RB_TRY(rb_array_set(sc, storage, q->head, nil_h));
    ++q->head;
    RB_TRY(rb_array_length(sc, storage, &raw));
    if (q->head >= raw) {
        RB_TRY(rb_array_resize(sc, storage, 0));
        q->head = 0;
    } else if (q->head >= 64u && (size_t)q->head * 2u >= raw) {
        size_t rem = raw - q->head;
        for (size_t i = 0; i < rem; ++i) {
            rb_handle el;
            RB_TRY(rb_array_get(sc, storage, q->head + i, &el));
            RB_TRY(rb_array_set(sc, storage, i, el));
        }
        RB_TRY(rb_array_resize(sc, storage, rem));
        q->head = 0;
    }
    if (q->push_waiters > 0u) rb_thread_signal_waiters(sc->state);
    *out = item;
    return RB_OK;
}

static rb_status queue_info(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    void *ptr = NULL; rb_handle storage;
    rb_ruby_queue *q;
    int op = (int)(uintptr_t)ctx; /* 0=size, 1=empty?, 2=clear, 3=close, 4=closed?, 5=num_waiting, 6=max, 7=max= */
    if (op == 7 ? (argc != 1) : (argc != 0))
        return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "wrong number of arguments");
    RB_TRY(rb_get_data(sc, self, op >= 6 ? &rb_sized_queue_type : &rb_queue_type, &ptr, &storage));
    q = (rb_ruby_queue *)ptr;
    switch (op) {
    case 0: { size_t len = 0; RB_TRY(queue_len_val(sc, storage, q, &len)); return rb_make_integer(sc, (int64_t)len, out); }
    case 1: { size_t len = 0; RB_TRY(queue_len_val(sc, storage, q, &len)); return rb_make_bool(sc, len == 0, out); }
    case 2:
        RB_TRY(rb_array_resize(sc, storage, 0));
        q->head = 0;
        if (q->push_waiters > 0u) rb_thread_signal_waiters(sc->state);
        *out = self;
        return RB_OK;
    case 3:
        q->closed = 1;
        rb_thread_signal_waiters(sc->state);
        *out = self;
        return RB_OK;
    case 4:
        return rb_make_bool(sc, q->closed != 0, out);
    case 5:
        return rb_make_integer(sc, (int64_t)(q->pop_waiters + q->push_waiters), out);
    case 6:
        return rb_make_integer(sc, q->max, out);
    default: {
        int64_t nmax = 0;
        RB_TRY(rb_to_integer(sc, args[0], &nmax));
        if (nmax <= 0) return rb_fail(sc->state, RB_CORE_ARGUMENT_ERROR, "queue size must be positive");
        int64_t old = q->max;
        q->max = nmax;
        if (nmax > old && q->push_waiters > 0u) rb_thread_signal_waiters(sc->state);
        return rb_make_integer(sc, nmax, out);
    }
    }
}

rb_status rb_gem_thread_init(rb_handle_scope *sc) {
    rb_handle obj, std_err, stop_iter, th_cls, th_err, closed_err, mtx_cls, cv_cls, q_cls, sq_cls;
    rb_value th_v, err_v;

    RB_TRY(rb_get_constant(sc, NULL, "Object", &obj));
    RB_TRY(rb_get_constant(sc, NULL, "StandardError", &std_err));
    RB_TRY(rb_get_constant(sc, NULL, "StopIteration", &stop_iter));

    RB_TRY(rb_define_class(sc, NULL, "ThreadError", &std_err, &th_err));
    RB_TRY(rb_define_class(sc, NULL, "ClosedQueueError", &stop_iter, &closed_err));
    RB_TRY(rb_define_class(sc, NULL, "Thread", NULL, &th_cls));

    RB_TRY(rb_handle_get(sc, th_cls, &th_v));
    RB_TRY(rb_handle_get(sc, th_err, &err_v));
    rb_thread_set_classes(sc->state, (rb_class *)rb_header_of(th_v), (rb_class *)rb_header_of(err_v));

    RB_TRY(rb_define_singleton_method(sc, th_cls, "new", th_cls_new, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "start", th_cls_new, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "fork", th_cls_new, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "current", th_cls_current, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "main", th_cls_main, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "list", th_cls_list, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "pass", th_cls_pass, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "stop", th_cls_stop, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "exit", th_cls_exit, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "kill", th_cls_kill, NULL));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "abort_on_exception", th_cls_flag, (void *)(uintptr_t)0));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "abort_on_exception=", th_cls_flag, (void *)(uintptr_t)1));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "report_on_exception", th_cls_flag, (void *)(uintptr_t)2));
    RB_TRY(rb_define_singleton_method(sc, th_cls, "report_on_exception=", th_cls_flag, (void *)(uintptr_t)3));

    RB_TRY(rb_define_method(sc, th_cls, "join", th_join, NULL));
    RB_TRY(rb_define_method(sc, th_cls, "value", th_value, NULL));
    RB_TRY(rb_define_method(sc, th_cls, "status", th_status, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, th_cls, "alive?", th_status, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, th_cls, "stop?", th_status, (void *)(uintptr_t)2));
    RB_TRY(rb_define_method(sc, th_cls, "kill", th_kill, NULL));
    RB_TRY(rb_define_method(sc, th_cls, "terminate", th_kill, NULL));
    RB_TRY(rb_define_method(sc, th_cls, "exit", th_kill, NULL));
    RB_TRY(rb_define_method(sc, th_cls, "wakeup", th_wakeup, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, th_cls, "run", th_wakeup, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, th_cls, "raise", th_raise, NULL));
    RB_TRY(rb_define_method(sc, th_cls, "[]", th_local_get, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, th_cls, "[]=", th_local_set, NULL));
    RB_TRY(rb_define_method(sc, th_cls, "key?", th_local_get, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, th_cls, "keys", th_local_get, (void *)(uintptr_t)2));
    RB_TRY(rb_define_method(sc, th_cls, "fetch", th_local_get, (void *)(uintptr_t)3));
    RB_TRY(rb_define_method(sc, th_cls, "name", th_attr, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, th_cls, "name=", th_attr, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, th_cls, "priority", th_attr, (void *)(uintptr_t)2));
    RB_TRY(rb_define_method(sc, th_cls, "priority=", th_attr, (void *)(uintptr_t)3));
    RB_TRY(rb_define_method(sc, th_cls, "abort_on_exception", th_attr, (void *)(uintptr_t)4));
    RB_TRY(rb_define_method(sc, th_cls, "abort_on_exception=", th_attr, (void *)(uintptr_t)5));
    RB_TRY(rb_define_method(sc, th_cls, "report_on_exception", th_attr, (void *)(uintptr_t)6));
    RB_TRY(rb_define_method(sc, th_cls, "report_on_exception=", th_attr, (void *)(uintptr_t)7));

    RB_TRY(rb_define_method(sc, obj, "sleep", kernel_sleep, NULL));

    RB_TRY(rb_define_class(sc, NULL, "Mutex", NULL, &mtx_cls));
    RB_TRY(rb_define_constant(sc, &th_cls, "Mutex", mtx_cls));
    RB_TRY(rb_define_singleton_method(sc, mtx_cls, "new", mutex_new, NULL));
    RB_TRY(rb_define_method(sc, mtx_cls, "lock", mutex_op, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, mtx_cls, "try_lock", mutex_op, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, mtx_cls, "unlock", mutex_op, (void *)(uintptr_t)2));
    RB_TRY(rb_define_method(sc, mtx_cls, "locked?", mutex_op, (void *)(uintptr_t)3));
    RB_TRY(rb_define_method(sc, mtx_cls, "owned?", mutex_op, (void *)(uintptr_t)4));
    RB_TRY(rb_define_method(sc, mtx_cls, "synchronize", mutex_op, (void *)(uintptr_t)5));
    RB_TRY(rb_define_method(sc, mtx_cls, "sleep", mutex_op, (void *)(uintptr_t)6));

    RB_TRY(rb_define_class(sc, NULL, "ConditionVariable", NULL, &cv_cls));
    RB_TRY(rb_define_constant(sc, &th_cls, "ConditionVariable", cv_cls));
    RB_TRY(rb_define_singleton_method(sc, cv_cls, "new", cv_new, NULL));
    RB_TRY(rb_define_method(sc, cv_cls, "wait", cv_wait, NULL));
    RB_TRY(rb_define_method(sc, cv_cls, "signal", cv_notify, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, cv_cls, "broadcast", cv_notify, (void *)(uintptr_t)1));

    RB_TRY(rb_define_class(sc, NULL, "Queue", NULL, &q_cls));
    RB_TRY(rb_define_constant(sc, &th_cls, "Queue", q_cls));
    RB_TRY(rb_define_singleton_method(sc, q_cls, "new", queue_new, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, q_cls, "push", queue_push, NULL));
    RB_TRY(rb_define_method(sc, q_cls, "<<", queue_push, NULL));
    RB_TRY(rb_define_method(sc, q_cls, "enq", queue_push, NULL));
    RB_TRY(rb_define_method(sc, q_cls, "pop", queue_pop, NULL));
    RB_TRY(rb_define_method(sc, q_cls, "deq", queue_pop, NULL));
    RB_TRY(rb_define_method(sc, q_cls, "shift", queue_pop, NULL));
    RB_TRY(rb_define_method(sc, q_cls, "size", queue_info, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, q_cls, "length", queue_info, (void *)(uintptr_t)0));
    RB_TRY(rb_define_method(sc, q_cls, "empty?", queue_info, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, q_cls, "clear", queue_info, (void *)(uintptr_t)2));
    RB_TRY(rb_define_method(sc, q_cls, "close", queue_info, (void *)(uintptr_t)3));
    RB_TRY(rb_define_method(sc, q_cls, "closed?", queue_info, (void *)(uintptr_t)4));
    RB_TRY(rb_define_method(sc, q_cls, "num_waiting", queue_info, (void *)(uintptr_t)5));

    RB_TRY(rb_define_class(sc, NULL, "SizedQueue", &q_cls, &sq_cls));
    RB_TRY(rb_define_constant(sc, &th_cls, "SizedQueue", sq_cls));
    RB_TRY(rb_define_singleton_method(sc, sq_cls, "new", queue_new, (void *)(uintptr_t)1));
    RB_TRY(rb_define_method(sc, sq_cls, "max", queue_info, (void *)(uintptr_t)6));
    RB_TRY(rb_define_method(sc, sq_cls, "max=", queue_info, (void *)(uintptr_t)7));

    return RB_OK;
}
