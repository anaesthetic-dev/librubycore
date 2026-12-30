/* Portable OS threads, strict FIFO GVL, per-thread EC swap, and rb_nogvl. */
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#else
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#endif

#include "rb_internal.h"

enum { RB_THREAD_QUANTUM = 32u };

#ifdef _WIN32
typedef SRWLOCK rb_mutex_t;
typedef CONDITION_VARIABLE rb_cond_t;
typedef HANDLE rb_os_handle_t;
static inline void os_mutex_init(rb_mutex_t *m) { InitializeSRWLock(m); }
static inline void os_mutex_destroy(rb_mutex_t *m) { (void)m; }
static inline void os_mutex_lock(rb_mutex_t *m) { AcquireSRWLockExclusive(m); }
static inline void os_mutex_unlock(rb_mutex_t *m) { ReleaseSRWLockExclusive(m); }
static inline void os_cond_init(rb_cond_t *c) { InitializeConditionVariable(c); }
static inline void os_cond_destroy(rb_cond_t *c) { (void)c; }
static inline void os_cond_broadcast(rb_cond_t *c) { WakeAllConditionVariable(c); }
static inline void os_cond_wait(rb_cond_t *c, rb_mutex_t *m) {
    (void)SleepConditionVariableSRW(c, m, INFINITE, 0);
}
static RB_NOINLINE int os_cond_timedwait_ns(rb_cond_t *c, rb_mutex_t *m, int64_t ns) {
    DWORD ms;
    if (ns <= 0) return 1;
    uint64_t u = ((uint64_t)ns + UINT64_C(999999)) / UINT64_C(1000000);
    ms = u >= (uint64_t)(INFINITE - 1u) ? (INFINITE - 1u) : (DWORD)u;
    if (!SleepConditionVariableSRW(c, m, ms, 0))
        return GetLastError() == ERROR_TIMEOUT ? 1 : 0;
    return 0;
}
uint64_t rb_monotonic_ns(void) {
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    uint64_t f = (uint64_t)freq.QuadPart, n = (uint64_t)now.QuadPart;
    return (n / f) * UINT64_C(1000000000) + ((n % f) * UINT64_C(1000000000)) / f;
}
#else
#if defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
#define RB_COND_MONOTONIC 1
#else
#define RB_COND_MONOTONIC 0
#endif
typedef pthread_mutex_t rb_mutex_t;
typedef pthread_cond_t rb_cond_t;
typedef pthread_t rb_os_handle_t;
static inline void os_mutex_init(rb_mutex_t *m) { (void)pthread_mutex_init(m, NULL); }
static inline void os_mutex_destroy(rb_mutex_t *m) { (void)pthread_mutex_destroy(m); }
static inline void os_mutex_lock(rb_mutex_t *m) { (void)pthread_mutex_lock(m); }
static inline void os_mutex_unlock(rb_mutex_t *m) { (void)pthread_mutex_unlock(m); }
static inline void os_cond_init(rb_cond_t *c) {
#if RB_COND_MONOTONIC
    pthread_condattr_t attr;
    (void)pthread_condattr_init(&attr);
    (void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    (void)pthread_cond_init(c, &attr);
    (void)pthread_condattr_destroy(&attr);
#else
    (void)pthread_cond_init(c, NULL);
#endif
}
static inline void os_cond_destroy(rb_cond_t *c) { (void)pthread_cond_destroy(c); }
static inline void os_cond_broadcast(rb_cond_t *c) { (void)pthread_cond_broadcast(c); }
static inline void os_cond_wait(rb_cond_t *c, rb_mutex_t *m) { (void)pthread_cond_wait(c, m); }
static RB_NOINLINE int os_cond_timedwait_ns(rb_cond_t *c, rb_mutex_t *m, int64_t ns) {
    struct timespec ts;
    int rc;
    if (ns <= 0) return 1;
    if (ns > INT64_C(31536000000000000)) ns = INT64_C(31536000000000000); /* 1 year cap */
#if RB_COND_MONOTONIC
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    clock_gettime(CLOCK_REALTIME, &ts);
#endif
    int64_t sec = ns / INT64_C(1000000000);
    int64_t rem = ns % INT64_C(1000000000);
    ts.tv_sec += (time_t)sec;
    ts.tv_nsec += (long)rem;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    rc = pthread_cond_timedwait(c, m, &ts);
    return rc == ETIMEDOUT ? 1 : 0;
}
uint64_t rb_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}
#endif

struct rb_os_thread {
    rb_os_handle_t handle;
    rb_state *s;
    rb_thread *thread;
    uint32_t exited;
    struct rb_os_thread *next;
};

struct rb_gvl {
    rb_mutex_t mu;
    rb_cond_t gvl_cond;
    rb_cond_t wait_cond;
    rb_thread *owner;
    uint64_t next_ticket;
    uint64_t serving_ticket;
    uint32_t waiters;
    uint32_t untimed_waiters;
    uint64_t wake_gen;
    uint32_t shutting_down;
    rb_os_thread *os_head;
};

static uint32_t compute_vm_intr_locked(const rb_gvl *g, const rb_thread *owner) {
    uint32_t mask = 0;
    if (g->waiters > 0) mask |= RB_VM_INTR_YIELD;
    if (g->shutting_down) mask |= RB_VM_INTR_SHUTDOWN;
    if (owner && rb_atomic_load_u32(&owner->pending_intr)) mask |= RB_VM_INTR_ASYNC;
    return mask;
}

static RB_NOINLINE void gvl_acquire_locked(rb_gvl *g, rb_state *s, rb_thread *t) {
    if (g->owner == NULL && g->waiters == 0) {
        g->owner = t;
        rb_atomic_store_u32(&s->vm_interrupt, compute_vm_intr_locked(g, t));
        return;
    }
    uint64_t my_ticket = g->next_ticket++;
    ++g->waiters;
    rb_atomic_or_u32(&s->vm_interrupt, RB_VM_INTR_YIELD);
    while (g->owner != NULL || g->serving_ticket != my_ticket)
        os_cond_wait(&g->gvl_cond, &g->mu);
    --g->waiters;
    ++g->serving_ticket;
    g->owner = t;
    rb_atomic_store_u32(&s->vm_interrupt, compute_vm_intr_locked(g, t));
}

static RB_NOINLINE void gvl_release_locked(rb_gvl *g, rb_state *s) {
    (void)s;
    g->owner = NULL;
    if (g->waiters > 0) os_cond_broadcast(&g->gvl_cond);
}

static RB_NOINLINE void ec_save(rb_state *s, rb_thread *t) {
    uint32_t i;
    t->ec.current = s->current;
    t->ec.main_fiber = s->main_fiber;
    t->ec.pending_error = s->pending_error;
    t->ec.handoff = s->handoff;
    t->ec.roots = s->roots;
    t->ec.root_count = s->root_count;
    t->ec.root_capacity = s->root_capacity;
    t->ec.scope_depth = s->scope_depth;
    t->ec.api_depth = s->api_depth;
    t->ec.scope_token = s->scope_token;
    t->ec.next_scope_token = s->next_scope_token;
    s->current = NULL;
    s->main_fiber = NULL;
    s->pending_error = RB_NIL;
    s->handoff = RB_NIL;
    s->roots = NULL;
    s->root_count = s->root_capacity = 0;
    s->scope_depth = s->api_depth = 0;
    s->scope_token = s->next_scope_token = 0;
    t->in_gvl = 0;
    s->active_thread = NULL;
    if (rb_gc_marking(s)) {
        rb_gc_shade(s, &t->h);
        rb_gc_rescan(s, &t->h);
        rb_gc_shade(s, (rb_header *)t->ec.current);
        rb_gc_shade(s, (rb_header *)t->ec.main_fiber);
        rb_gc_shade_value(s, t->ec.pending_error);
        rb_gc_shade_value(s, t->ec.handoff);
        for (i = 0; i < t->ec.root_count; ++i)
            rb_gc_shade_value(s, t->ec.roots[i].value);
    }
}

static RB_NOINLINE void ec_restore(rb_state *s, rb_thread *t) {
    uint32_t i;
    s->current = t->ec.current;
    s->main_fiber = t->ec.main_fiber;
    s->pending_error = t->ec.pending_error;
    s->handoff = t->ec.handoff;
    s->roots = t->ec.roots;
    s->root_count = t->ec.root_count;
    s->root_capacity = t->ec.root_capacity;
    s->scope_depth = t->ec.scope_depth;
    s->api_depth = t->ec.api_depth;
    s->scope_token = t->ec.scope_token;
    s->next_scope_token = t->ec.next_scope_token;
    t->ec.current = NULL;
    t->ec.main_fiber = NULL;
    t->ec.pending_error = RB_NIL;
    t->ec.handoff = RB_NIL;
    t->ec.roots = NULL;
    t->ec.root_count = t->ec.root_capacity = 0;
    t->ec.scope_depth = t->ec.api_depth = 0;
    t->ec.scope_token = t->ec.next_scope_token = 0;
    t->in_gvl = 1;
    s->active_thread = t;
    if (rb_gc_marking(s)) {
        rb_gc_shade(s, &t->h);
        rb_gc_shade(s, (rb_header *)s->current);
        rb_gc_shade(s, (rb_header *)s->main_fiber);
        rb_gc_shade_value(s, s->pending_error);
        rb_gc_shade_value(s, s->handoff);
        for (i = 0; i < s->root_count; ++i)
            rb_gc_shade_value(s, s->roots[i].value);
    }
    rb_sync_quick_epoch(s);
}

static rb_thread *thread_alloc(rb_state *s) {
    rb_thread *t = (rb_thread *)rb_object_new(s, RB_T_THREAD, sizeof(*t), RB_CORE_COUNT);
    if (!t) return NULL;
    if (s->thread_class) {
        rb_gc_link(s, &t->h, &s->thread_class->h);
        t->h.klass = s->thread_class;
    }
    t->ec.pending_error = t->ec.handoff = RB_NIL;
    t->value = t->exception = t->entry_proc = t->entry_args = RB_NIL;
    t->locals = t->name = t->async_exc = RB_NIL;
    t->poll_countdown = RB_THREAD_QUANTUM;
    return t;
}

rb_thread *rb_thread_ensure_main(rb_state *s) {
    rb_thread *t = s->main_thread;
    if (t) {
        if (s->thread_class && !t->h.klass) {
            rb_gc_link(s, &t->h, &s->thread_class->h);
            t->h.klass = s->thread_class;
        }
        return t;
    }
    t = thread_alloc(s);
    if (!t) return NULL;
    t->thread_id = 1u;
    t->status = RB_THREAD_RUN;
    t->in_gvl = 1u;
    t->is_main = 1u;
    t->abort_on_exception = s->thread_abort_on_exception;
    t->report_on_exception = s->thread_report_on_exception;
    rb_gc_link(s, &t->h, (rb_header *)s->threads_head);
    t->next_live = s->threads_head;
    s->threads_head = t;
    rb_publish(s, &t->h);
    s->main_thread = s->active_thread = t;
    if (s->main_fiber) s->main_fiber->owner_thread = 1u;
    if (s->current) s->current->owner_thread = 1u;
    return t;
}

void rb_thread_set_classes(rb_state *s, rb_class *thread_cls, rb_class *error_cls) {
    s->thread_class = thread_cls;
    s->thread_error_class = error_cls;
    if (s->main_thread && thread_cls) {
        rb_gc_link(s, &s->main_thread->h, &thread_cls->h);
        s->main_thread->h.klass = thread_cls;
    }
}

rb_status rb_thread_error(rb_state *s, const char *message) {
    rb_status st = rb_fail(s, RB_CORE_RUNTIME_ERROR, message);
    if (st == RB_EXCEPTION && s->thread_error_class && rb_is_heap(s->pending_error)) {
        rb_header *h = rb_header_of(s->pending_error);
        rb_gc_link(s, h, &s->thread_error_class->h);
        h->klass = s->thread_error_class;
    }
    return st;
}

static rb_gvl *gvl_ensure(rb_state *s) {
    rb_gvl *g = s->gvl;
    if (g) return g;
    if (!rb_thread_ensure_main(s)) return NULL;
    g = (rb_gvl *)calloc(1, sizeof(*g));
    if (!g) {
        rb_root_store(s, &s->pending_error, s->core[RB_CORE_OOM]);
        return NULL;
    }
    os_mutex_init(&g->mu);
    os_cond_init(&g->gvl_cond);
    os_cond_init(&g->wait_cond);
    g->owner = s->active_thread;
    s->gvl = g;
    return g;
}

static void os_thread_join(rb_os_thread *os) {
#ifdef _WIN32
    (void)WaitForSingleObject(os->handle, INFINITE);
    (void)CloseHandle(os->handle);
#else
    (void)pthread_join(os->handle, NULL);
#endif
}

static void reap_exited_threads(rb_gvl *g) {
    rb_os_thread *dead = NULL, **pp;
    os_mutex_lock(&g->mu);
    pp = &g->os_head;
    while (*pp) {
        rb_os_thread *cur = *pp;
        if (cur->exited) {
            *pp = cur->next;
            cur->next = dead;
            dead = cur;
        } else {
            pp = &cur->next;
        }
    }
    os_mutex_unlock(&g->mu);
    while (dead) {
        rb_os_thread *next = dead->next;
        os_thread_join(dead);
        free(dead);
        dead = next;
    }
}

static void unlink_live_thread(rb_state *s, rb_thread *t) {
    rb_thread *prev = NULL, *cur = s->threads_head;
    while (cur) {
        if (cur == t) {
            if (prev) {
                rb_gc_link(s, &prev->h, (rb_header *)cur->next_live);
                prev->next_live = cur->next_live;
            } else {
                s->threads_head = cur->next_live;
            }
            cur->next_live = NULL;
            return;
        }
        prev = cur;
        cur = cur->next_live;
    }
}

rb_status rb_thread_check_interrupts(rb_state *s) {
    rb_thread *t = s->active_thread;
    uint32_t intr;
    rb_value exc;
    if (!t || !rb_atomic_load_u32(&t->pending_intr)) return RB_OK;
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR | RB_IN_LEAF)) return RB_OK;
    if (s->gvl) {
        rb_gvl *g = s->gvl;
        os_mutex_lock(&g->mu);
        intr = rb_atomic_load_u32(&t->pending_intr);
        rb_atomic_store_u32(&t->pending_intr, 0u);
        rb_atomic_store_u32(&s->vm_interrupt, compute_vm_intr_locked(g, t));
        os_mutex_unlock(&g->mu);
    } else {
        intr = rb_atomic_load_u32(&t->pending_intr);
        rb_atomic_store_u32(&t->pending_intr, 0u);
    }
    if (intr & RB_INTR_KILL) {
        t->async_exc = RB_NIL;
        if (t->killed) return RB_OK;
        t->killed = 1u;
        t->status = RB_THREAD_ABORTING;
        rb_exception *e = (rb_exception *)rb_object_new(s, RB_T_EXCEPTION, sizeof(*e), RB_CORE_EXCEPTION);
        if (!e) {
            rb_root_store(s, &s->pending_error, s->core[RB_CORE_OOM]);
            return RB_EXCEPTION;
        }
        e->h.flags |= RB_EXC_THREAD_KILL;
        e->message = e->backtrace = e->cause = e->result = RB_NIL;
        rb_root_store(s, &s->pending_error, rb_heap_value(e));
        return RB_EXCEPTION;
    }
    if (intr & RB_INTR_RAISE) {
        exc = t->async_exc;
        t->async_exc = RB_NIL;
        if (exc == RB_NIL) return rb_fail(s, RB_CORE_RUNTIME_ERROR, "");
        rb_root_store(s, &s->pending_error, exc);
        return RB_EXCEPTION;
    }
    return RB_OK;
}

void rb_thread_poll(rb_state *s) {
    rb_gvl *g = s->gvl;
    rb_thread *t = s->active_thread;
    uint32_t mask;
    if (!g || !t) return;
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR | RB_IN_LEAF)) return;
    mask = rb_atomic_load_u32(&s->vm_interrupt);
    if (mask & (RB_VM_INTR_ASYNC | RB_VM_INTR_SHUTDOWN)) return;
    if (!(mask & RB_VM_INTR_YIELD)) return;
    if (t->poll_countdown > 1u) {
        --t->poll_countdown;
        return;
    }
    t->poll_countdown = RB_THREAD_QUANTUM;
    ec_save(s, t);
    os_mutex_lock(&g->mu);
    if (g->waiters > 0) {
        gvl_release_locked(g, s);
        gvl_acquire_locked(g, s, t);
    } else {
        rb_atomic_store_u32(&s->vm_interrupt, compute_vm_intr_locked(g, t));
    }
    os_mutex_unlock(&g->mu);
    ec_restore(s, t);
}

rb_status rb_thread_pass(rb_state *s) {
    rb_gvl *g = s->gvl;
    rb_thread *t = s->active_thread;
    if (!g || !t || s->thread_count <= 1u) return rb_thread_check_interrupts(s);
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR | RB_IN_LEAF)) return RB_BUSY;
    ec_save(s, t);
    os_mutex_lock(&g->mu);
    gvl_release_locked(g, s);
    os_mutex_unlock(&g->mu);
#ifdef _WIN32
    (void)SwitchToThread();
#else
    sched_yield();
#endif
    os_mutex_lock(&g->mu);
    gvl_acquire_locked(g, s, t);
    os_mutex_unlock(&g->mu);
    ec_restore(s, t);
    return rb_thread_check_interrupts(s);
}

rb_status rb_thread_interrupt(rb_state *s, rb_thread *target, uint32_t flags, rb_value exc) {
    rb_gvl *g = s->gvl;
    if (!target || target->status == RB_THREAD_DEAD) return RB_OK;
    if ((flags & RB_INTR_RAISE) && exc != RB_NIL)
        rb_gc_store(s, &target->h, &target->async_exc, exc);
    if (!g) {
        rb_atomic_or_u32(&target->pending_intr, flags);
        if (target == s->active_thread) rb_atomic_or_u32(&s->vm_interrupt, RB_VM_INTR_ASYNC);
        return RB_OK;
    }
    os_mutex_lock(&g->mu);
    rb_atomic_or_u32(&target->pending_intr, flags);
    if (target == g->owner) {
        rb_atomic_or_u32(&s->vm_interrupt, RB_VM_INTR_ASYNC);
    } else if (target->unblock_fn) {
        /* Invoke unblock hook under g->mu so unblock_arg cannot be popped. */
        target->unblock_fn(target->unblock_arg);
    }
    ++g->wake_gen;
    g->untimed_waiters = 0u;
    os_cond_broadcast(&g->wait_cond);
    os_mutex_unlock(&g->mu);
    return RB_OK;
}

static rb_status thread_wait_impl(rb_state *s, int64_t timeout_ns, int *timed_out, int *woken) {
    rb_gvl *g;
    rb_thread *t;
    uint32_t prev_status;
    int count_deadlock = timeout_ns < 0;
    int to = 0, wk = 0;
    if (timed_out) *timed_out = 0;
    if (woken) *woken = 0;
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR | RB_IN_LEAF)) return RB_BUSY;
    {
        rb_status st = rb_thread_check_interrupts(s);
        if (st != RB_OK) return st;
    }
    if (count_deadlock && s->thread_count <= 1u)
        return rb_thread_error(s, "No live threads left. Deadlock?");
    if (timeout_ns == 0) {
        if (timed_out) *timed_out = 1;
        return rb_thread_pass(s);
    }
    g = gvl_ensure(s);
    if (!g) return RB_OOM;
    t = s->active_thread;
    if (count_deadlock) {
        /* Detect all-threads-sleeping deadlock before releasing GVL. */
        int deadlocked = 0;
        os_mutex_lock(&g->mu);
        if (g->waiters == 0u && g->untimed_waiters + 1u >= s->thread_count && !g->shutting_down)
            deadlocked = 1;
        os_mutex_unlock(&g->mu);
        if (deadlocked) {
            if (t == s->main_thread || !s->main_thread || s->main_thread->status != RB_THREAD_SLEEP)
                return rb_thread_error(s, "No live threads left. Deadlock?");
            /* Wake main_thread with ThreadError (CRuby semantics). */
            (void)rb_thread_error(s, "No live threads left. Deadlock?");
            rb_value derr = s->pending_error;
            s->pending_error = RB_NIL;
            (void)rb_thread_interrupt(s, s->main_thread, RB_INTR_RAISE, derr);
        }
    }
    prev_status = t->status;
    t->status = RB_THREAD_SLEEP;
    ec_save(s, t);
    os_mutex_lock(&g->mu);
    if (rb_atomic_load_u32(&t->pending_intr)) {
        uint32_t intr = rb_atomic_load_u32(&t->pending_intr);
        if (!(intr & (RB_INTR_KILL | RB_INTR_RAISE))) {
            rb_atomic_and_u32(&t->pending_intr, ~(uint32_t)RB_INTR_WAKE);
            rb_atomic_store_u32(&s->vm_interrupt, compute_vm_intr_locked(g, t));
            wk = 1;
        }
        os_mutex_unlock(&g->mu);
        ec_restore(s, t);
        t->status = t->killed ? RB_THREAD_ABORTING : prev_status;
        if (woken) *woken = wk;
        return rb_thread_check_interrupts(s);
    }
    uint64_t my_gen = g->wake_gen;
    if (count_deadlock) ++g->untimed_waiters;
    gvl_release_locked(g, s);
    if (timeout_ns < 0) os_cond_wait(&g->wait_cond, &g->mu);
    else to = os_cond_timedwait_ns(&g->wait_cond, &g->mu, timeout_ns);
    if (count_deadlock && my_gen == g->wake_gen && g->untimed_waiters > 0u) --g->untimed_waiters;
    gvl_acquire_locked(g, s, t);
    if (rb_atomic_load_u32(&t->pending_intr) == RB_INTR_WAKE) {
        rb_atomic_store_u32(&t->pending_intr, 0u);
        rb_atomic_store_u32(&s->vm_interrupt, compute_vm_intr_locked(g, t));
        wk = 1;
    }
    os_mutex_unlock(&g->mu);
    ec_restore(s, t);
    t->status = t->killed ? RB_THREAD_ABORTING : prev_status;
    if (timed_out) *timed_out = to;
    if (woken) *woken = wk;
    return rb_thread_check_interrupts(s);
}

rb_status rb_thread_wait_cond(rb_state *s, int64_t timeout_ns, int *timed_out) {
    return thread_wait_impl(s, timeout_ns, timed_out, NULL);
}

void rb_thread_signal_waiters(rb_state *s) {
    rb_gvl *g = s->gvl;
    if (!g) return;
    os_mutex_lock(&g->mu);
    ++g->wake_gen;
    g->untimed_waiters = 0u;
    os_cond_broadcast(&g->wait_cond);
    os_mutex_unlock(&g->mu);
}

rb_status rb_thread_sleep_ns(rb_state *s, int64_t duration_ns, int64_t *elapsed_ns) {
    uint64_t start = rb_monotonic_ns();
    if (duration_ns < 0) {
        for (;;) {
            int wk = 0;
            rb_status st = thread_wait_impl(s, -1, NULL, &wk);
            if (st != RB_OK || wk) {
                if (elapsed_ns) *elapsed_ns = (int64_t)(rb_monotonic_ns() - start);
                return st;
            }
        }
    }
    if (duration_ns == 0) {
        rb_status st = rb_thread_pass(s);
        if (elapsed_ns) *elapsed_ns = (int64_t)(rb_monotonic_ns() - start);
        return st;
    }
    uint64_t deadline = start + (uint64_t)duration_ns;
    for (;;) {
        uint64_t now = rb_monotonic_ns();
        if (now >= deadline) break;
        int64_t rem = (int64_t)(deadline - now);
        int to = 0, wk = 0;
        rb_status st = thread_wait_impl(s, rem, &to, &wk);
        if (st != RB_OK) {
            if (elapsed_ns) *elapsed_ns = (int64_t)(rb_monotonic_ns() - start);
            return st;
        }
        if (to || wk) break;
    }
    if (elapsed_ns) *elapsed_ns = (int64_t)(rb_monotonic_ns() - start);
    return RB_OK;
}

rb_status rb_thread_stop(rb_state *s) {
    for (;;) {
        int wk = 0;
        rb_status st = thread_wait_impl(s, -1, NULL, &wk);
        if (st != RB_OK || wk) return st;
    }
}

rb_status rb_thread_join(rb_state *s, rb_thread *target, int64_t timeout_ns, int *timed_out) {
    uint64_t deadline = 0;
    if (timed_out) *timed_out = 0;
    if (!target) return RB_BAD_HANDLE;
    if (target == s->active_thread || (target->is_main && !s->active_thread))
        return rb_thread_error(s, "Target thread must not be current thread");
    if (timeout_ns > 0) deadline = rb_monotonic_ns() + (uint64_t)timeout_ns;
    while (target->status != RB_THREAD_DEAD) {
        int to = 0;
        int64_t wait_ns = -1;
        if (timeout_ns == 0) {
            if (timed_out) *timed_out = 1;
            return rb_thread_check_interrupts(s);
        }
        if (timeout_ns > 0) {
            uint64_t now = rb_monotonic_ns();
            if (now >= deadline) {
                if (timed_out) *timed_out = 1;
                return rb_thread_check_interrupts(s);
            }
            wait_ns = (int64_t)(deadline - now);
        }
        rb_status st = rb_thread_wait_cond(s, wait_ns, &to);
        if (st != RB_OK) return st;
        if (to && target->status != RB_THREAD_DEAD) {
            if (timed_out) *timed_out = 1;
            return RB_OK;
        }
    }
    if (target->exception != RB_NIL) {
        rb_root_store(s, &s->pending_error, target->exception);
        return RB_EXCEPTION;
    }
    return RB_OK;
}

#ifdef _WIN32
static unsigned __stdcall thread_trampoline(void *arg) {
#else
static void *thread_trampoline(void *arg) {
#endif
    rb_os_thread *os = (rb_os_thread *)arg;
    rb_state *s = os->s;
    rb_gvl *g = s->gvl;
    rb_thread *t = os->thread;
    rb_status status;
    rb_value val = RB_NIL;

    os_mutex_lock(&g->mu);
    gvl_acquire_locked(g, s, t);
    os_mutex_unlock(&g->mu);

    ec_restore(s, t);
    t->status = RB_THREAD_RUN;
    status = rb_thread_check_interrupts(s);
    if (status == RB_OK) {
        rb_proc *proc = (rb_proc *)rb_header_of(t->entry_proc);
        rb_array *arr = rb_type(t->entry_args, RB_T_ARRAY)
            ? (rb_array *)rb_header_of(t->entry_args) : NULL;
        uint32_t argc = arr ? arr->length : 0u;
        if (argc > UINT32_MAX - proc->code->register_count) {
            status = RB_LIMIT;
        } else {
            status = rb_stack_reserve(s, argc + proc->code->register_count, 1u, proc->code->unwind_reserve);
            if (status == RB_OK) {
                rb_fiber *f = s->current;
                for (uint32_t i = 0; i < argc; ++i)
                    rb_root_store(s, &f->values[i], arr->items[i]);
                f->value_count = argc;
                status = rb_push_proc(s, proc, argc, 0u, RB_NO_INDEX);
                for (uint32_t i = 0; i < argc; ++i) f->values[i] = RB_NIL;
                if (status != RB_OK) f->value_count = 0;
            }
            if (status == RB_OK) status = rb_run(s, 0u, &val);
        }
    }

    if (status == RB_OK) {
        rb_gc_store(s, &t->h, &t->value, val);
    } else if (status == RB_EXCEPTION || status == RB_OOM) {
        rb_value exc = (status == RB_OOM) ? s->core[RB_CORE_OOM] : s->pending_error;
        if (t->killed || (rb_type(exc, RB_T_EXCEPTION) &&
                          (rb_header_of(exc)->flags & RB_EXC_THREAD_KILL))) {
            t->value = RB_NIL;
            t->exception = RB_NIL;
        } else {
            rb_gc_store(s, &t->h, &t->exception, exc);
            if ((t->abort_on_exception || s->thread_abort_on_exception) &&
                s->main_thread && s->main_thread != t &&
                s->main_thread->status != RB_THREAD_DEAD) {
                (void)rb_thread_interrupt(s, s->main_thread, RB_INTR_RAISE, exc);
            }
        }
    } else if (status == RB_TRANSFER) {
        (void)rb_fail(s, RB_CORE_LOCAL_JUMP_ERROR, "unexpected return");
        rb_gc_store(s, &t->h, &t->exception, s->pending_error);
    } else {
        (void)rb_fail(s, RB_CORE_RANGE_ERROR, "thread resource limit exceeded");
        rb_gc_store(s, &t->h, &t->exception, s->pending_error);
    }

    /* Tear down worker EC while holding GVL. */
    if (s->current) {
        rb_fiber *f = s->current;
        for (uint32_t i = 0; i < f->value_count; ++i) f->values[i] = RB_NIL;
        f->value_count = f->frame_count = f->cont_count = 0;
        f->status = RB_FIBER_DEAD;
        rb_stack_trim(s, f);
    }
    if (s->roots) {
        rb_mem(s, s->roots, (size_t)s->root_capacity * sizeof(*s->roots), 0);
        s->roots = NULL;
        s->root_count = s->root_capacity = 0;
    }
    s->scope_depth = s->api_depth = 0;
    s->scope_token = s->next_scope_token = 0;
    s->pending_error = s->handoff = RB_NIL;
    s->current = s->main_fiber = NULL;
    s->active_thread = NULL;

    t->in_gvl = 0;
    t->status = RB_THREAD_DEAD;
    t->entry_proc = t->entry_args = t->async_exc = RB_NIL;
    t->os = NULL;
    unlink_live_thread(s, t);
    os->thread = NULL;

    os_mutex_lock(&g->mu);
    --s->thread_count;
    os->exited = 1u;
    ++g->wake_gen;
    g->untimed_waiters = 0u;
    os_cond_broadcast(&g->wait_cond);
    gvl_release_locked(g, s);
    os_mutex_unlock(&g->mu);

#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

rb_status rb_thread_spawn(rb_state *s, rb_value proc, rb_value args_array, rb_thread **out) {
    rb_gvl *g;
    rb_thread *t;
    rb_fiber *f;
    rb_os_thread *os;
    rb_handle_scope keep_scope;
    rb_handle keep_t, keep_p, keep_a;
    rb_status st;
    if (!out) return RB_BAD_HANDLE;
    *out = NULL;
    if (s->flags & (RB_BOOT | RB_IN_ALLOCATOR | RB_IN_LEAF)) return RB_BUSY;
    if (!rb_type(proc, RB_T_PROC))
        return rb_thread_error(s, "must be called with a block");
    if (s->next_identity == UINT64_MAX || s->next_thread_id == UINT32_MAX) return RB_LIMIT;

    st = rb_scope_open(s, &keep_scope);
    if (st != RB_OK) return st;
    st = rb_handle_push(&keep_scope, proc, &keep_p);
    if (st == RB_OK) st = rb_handle_push(&keep_scope, args_array, &keep_a);
    if (st != RB_OK) { rb_scope_close(&keep_scope); return st; }

    g = gvl_ensure(s);
    if (!g) { rb_scope_close(&keep_scope); return RB_OOM; }
    reap_exited_threads(g);

    t = thread_alloc(s);
    if (!t) { rb_scope_close(&keep_scope); return RB_OOM; }
    st = rb_handle_push(&keep_scope, rb_heap_value(t), &keep_t);
    if (st != RB_OK) { rb_scope_close(&keep_scope); return st; }

    rb_gc_store(s, &t->h, &t->entry_proc, proc);
    rb_gc_store(s, &t->h, &t->entry_args, args_array);
    t->thread_id = ++s->next_thread_id;
    t->status = RB_THREAD_NEW;
    t->abort_on_exception = s->thread_abort_on_exception;
    t->report_on_exception = s->thread_report_on_exception;

    f = (rb_fiber *)rb_object_new(s, RB_T_FIBER, sizeof(*f), RB_CORE_FIBER);
    if (!f) { rb_scope_close(&keep_scope); return RB_OOM; }
    f->identity = ++s->next_identity;
    f->status = RB_FIBER_RUNNING;
    f->owner_thread = t->thread_id;
    f->exception = f->entry_proc = f->storage = f->transfer.value = f->handled_exception = RB_NIL;
    f->request.receiver = f->request.selector = f->request.block = RB_NIL;
    f->request.keywords = RB_UNDEF;
    f->request.destination = f->resumer_destination = RB_NO_INDEX;
    t->ec.current = t->ec.main_fiber = f;
    rb_gc_link(s, &t->h, &f->h);

    os = (rb_os_thread *)calloc(1, sizeof(*os));
    if (!os) {
        rb_scope_close(&keep_scope);
        rb_root_store(s, &s->pending_error, s->core[RB_CORE_OOM]);
        return RB_OOM;
    }
    os->s = s;
    os->thread = t;
    t->os = os;

    rb_gc_link(s, &t->h, (rb_header *)s->threads_head);
    t->next_live = s->threads_head;
    s->threads_head = t;
    rb_publish(s, &t->h);

    os_mutex_lock(&g->mu);
    ++s->thread_count;
    os->next = g->os_head;
    g->os_head = os;
    os_mutex_unlock(&g->mu);

    {
        int ok;
#ifdef _WIN32
        uintptr_t h = _beginthreadex(NULL, 0, thread_trampoline, os, 0, NULL);
        os->handle = (HANDLE)h;
        ok = (h != 0);
#else
        ok = (pthread_create(&os->handle, NULL, thread_trampoline, os) == 0);
#endif
        if (!ok) {
            os_mutex_lock(&g->mu);
            --s->thread_count;
            if (g->os_head == os) g->os_head = os->next;
            os_mutex_unlock(&g->mu);
            unlink_live_thread(s, t);
            t->status = RB_THREAD_DEAD;
            t->os = NULL;
            free(os);
            rb_scope_close(&keep_scope);
            return rb_thread_error(s, "can't create Thread");
        }
    }

    rb_scope_close(&keep_scope);
    *out = t;
    return RB_OK;
}

void rb_threads_shutdown(rb_state *s) {
    rb_gvl *g = s->gvl;
    rb_thread *self;
    if (!g) return;
    self = s->active_thread ? s->active_thread : s->main_thread;
    os_mutex_lock(&g->mu);
    g->shutting_down = 1u;
    for (rb_thread *w = s->threads_head; w; w = w->next_live) {
        if (w != self) {
            rb_atomic_or_u32(&w->pending_intr, RB_INTR_KILL);
            if (w->unblock_fn) w->unblock_fn(w->unblock_arg);
        }
    }
    ++g->wake_gen;
    g->untimed_waiters = 0u;
    os_cond_broadcast(&g->wait_cond);
    rb_atomic_store_u32(&s->vm_interrupt, compute_vm_intr_locked(g, self));
    os_mutex_unlock(&g->mu);

    if (s->thread_count > 1u) {
        if (self) ec_save(s, self);
        os_mutex_lock(&g->mu);
        gvl_release_locked(g, s);
        while (s->thread_count > 1u) {
            os_cond_wait(&g->wait_cond, &g->mu);
        }
        gvl_acquire_locked(g, s, self);
        os_mutex_unlock(&g->mu);
        if (self) ec_restore(s, self);
    }

    /* All worker OS threads have exited GVL; join and free every handle. */
    while (g->os_head) {
        rb_os_thread *os = g->os_head;
        g->os_head = os->next;
        os_thread_join(os);
        free(os);
    }
    os_cond_destroy(&g->wait_cond);
    os_cond_destroy(&g->gvl_cond);
    os_mutex_destroy(&g->mu);
    free(g);
    s->gvl = NULL;
    rb_atomic_store_u32(&s->vm_interrupt, 0u);
}

rb_status rb_nogvl(rb_handle_scope *scope, rb_nogvl_fn fn, void *arg,
                   rb_unblock_fn unblock, void *unblock_arg, void **result_out) {
    rb_state *s = scope ? scope->state : NULL;
    void *res;
    if (result_out) *result_out = NULL;
    if (!s || !fn) return RB_BAD_HANDLE;
    if (s->flags & (RB_IN_ALLOCATOR | RB_IN_LEAF)) return RB_BUSY;
    if (!scope->token || scope->token != s->scope_token ||
        !scope->depth || scope->depth != s->scope_depth || scope->base > s->root_count)
        return RB_BAD_HANDLE;

    /* Single-threaded fast path: zero locks, zero EC swaps, zero overhead. */
    if (RB_LIKELY(s->thread_count <= 1u || !s->gvl || !s->active_thread)) {
        res = fn(arg);
        if (result_out) *result_out = res;
        return rb_thread_check_interrupts(s);
    }

    {
        rb_status st = rb_thread_check_interrupts(s);
        if (st != RB_OK) return st;
    }

    {
        rb_gvl *g = s->gvl;
        rb_thread *t = s->active_thread;
        uint32_t prev_status = t->status;
        t->status = RB_THREAD_SLEEP;
        ec_save(s, t);

        os_mutex_lock(&g->mu);
        if (rb_atomic_load_u32(&t->pending_intr) & (RB_INTR_KILL | RB_INTR_RAISE)) {
            os_mutex_unlock(&g->mu);
            ec_restore(s, t);
            t->status = t->killed ? RB_THREAD_ABORTING : prev_status;
            return rb_thread_check_interrupts(s);
        }
        t->unblock_fn = unblock;
        t->unblock_arg = unblock_arg;
        gvl_release_locked(g, s);
        os_mutex_unlock(&g->mu);

        res = fn(arg);

        os_mutex_lock(&g->mu);
        t->unblock_fn = NULL;
        t->unblock_arg = NULL;
        gvl_acquire_locked(g, s, t);
        os_mutex_unlock(&g->mu);

        ec_restore(s, t);
        t->status = t->killed ? RB_THREAD_ABORTING : prev_status;
        if (result_out) *result_out = res;
        return rb_thread_check_interrupts(s);
    }
}
