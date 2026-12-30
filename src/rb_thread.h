#ifndef RB_THREAD_H
#define RB_THREAD_H

/* Portable 32-bit atomics without requiring <stdatomic.h> or OS headers. */
#if defined(__GNUC__) || defined(__clang__)
static RB_ALWAYS_INLINE uint32_t rb_atomic_load_u32(const uint32_t *p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
static RB_ALWAYS_INLINE void rb_atomic_store_u32(uint32_t *p, uint32_t v) {
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}
static RB_ALWAYS_INLINE uint32_t rb_atomic_or_u32(uint32_t *p, uint32_t bits) {
    return __atomic_fetch_or(p, bits, __ATOMIC_ACQ_REL);
}
static RB_ALWAYS_INLINE uint32_t rb_atomic_and_u32(uint32_t *p, uint32_t mask) {
    return __atomic_fetch_and(p, mask, __ATOMIC_ACQ_REL);
}
#elif defined(_MSC_VER)
#include <intrin.h>
static RB_ALWAYS_INLINE uint32_t rb_atomic_load_u32(const uint32_t *p) {
    return *(const volatile uint32_t *)p;
}
static RB_ALWAYS_INLINE void rb_atomic_store_u32(uint32_t *p, uint32_t v) {
    (void)_InterlockedExchange((volatile long *)p, (long)v);
}
static RB_ALWAYS_INLINE uint32_t rb_atomic_or_u32(uint32_t *p, uint32_t bits) {
    return (uint32_t)_InterlockedOr((volatile long *)p, (long)bits);
}
static RB_ALWAYS_INLINE uint32_t rb_atomic_and_u32(uint32_t *p, uint32_t mask) {
    return (uint32_t)_InterlockedAnd((volatile long *)p, (long)mask);
}
#else
static RB_ALWAYS_INLINE uint32_t rb_atomic_load_u32(const uint32_t *p) {
    return *(const volatile uint32_t *)p;
}
static RB_ALWAYS_INLINE void rb_atomic_store_u32(uint32_t *p, uint32_t v) {
    *(volatile uint32_t *)p = v;
}
static RB_ALWAYS_INLINE uint32_t rb_atomic_or_u32(uint32_t *p, uint32_t bits) {
    uint32_t old = *(volatile uint32_t *)p;
    *(volatile uint32_t *)p = old | bits;
    return old;
}
static RB_ALWAYS_INLINE uint32_t rb_atomic_and_u32(uint32_t *p, uint32_t mask) {
    uint32_t old = *(volatile uint32_t *)p;
    *(volatile uint32_t *)p = old & mask;
    return old;
}
#endif

static RB_ALWAYS_INLINE uint32_t rb_thread_has_interrupt(const rb_state *s) {
    return rb_atomic_load_u32(&s->vm_interrupt);
}

/* Per-thread execution context swapped into rb_state while holding the GVL.
 * Single-ownership invariant: when a thread holds the GVL, these slots on
 * rb_thread are cleared (NULL / RB_NIL / 0) and live inside rb_state. */
typedef struct rb_ec {
    rb_fiber *current, *main_fiber;
    rb_value pending_error, handoff;
    rb_root_slot *roots;
    uint32_t root_count, root_capacity, scope_depth, api_depth;
    uint64_t scope_token, next_scope_token;
} rb_ec;

enum rb_thread_status {
    RB_THREAD_NEW = 0,
    RB_THREAD_RUN = 1,
    RB_THREAD_SLEEP = 2,
    RB_THREAD_ABORTING = 3,
    RB_THREAD_DEAD = 4
};

enum {
    RB_INTR_KILL  = 1u << 0,
    RB_INTR_RAISE = 1u << 1,
    RB_INTR_WAKE  = 1u << 2
};

enum {
    RB_VM_INTR_YIELD    = 1u << 0,
    RB_VM_INTR_ASYNC    = 1u << 1,
    RB_VM_INTR_SHUTDOWN = 1u << 2
};

typedef struct rb_os_thread rb_os_thread;

struct rb_thread {
    rb_header h;
    rb_ec ec;
    rb_value value, exception, entry_proc, entry_args;
    rb_value locals, name, async_exc;
    struct rb_thread *next_live;
    rb_os_thread *os;
    rb_unblock_fn unblock_fn;
    void *unblock_arg;
    uint32_t thread_id;
    uint32_t status;
    uint32_t pending_intr;
    uint32_t killed;
    int32_t priority;
    uint32_t poll_countdown;
    uint8_t abort_on_exception;
    uint8_t report_on_exception;
    uint8_t in_gvl;
    uint8_t is_main;
};

rb_thread *rb_thread_ensure_main(rb_state *s);
void rb_thread_set_classes(rb_state *s, rb_class *thread_cls, rb_class *error_cls);
rb_status rb_thread_error(rb_state *s, const char *message);
void rb_thread_poll(rb_state *s);
rb_status rb_thread_check_interrupts(rb_state *s);
void rb_threads_shutdown(rb_state *s);

rb_status rb_thread_spawn(rb_state *s, rb_value proc, rb_value args_array, rb_thread **out);
rb_status rb_thread_join(rb_state *s, rb_thread *target, int64_t timeout_ns, int *timed_out);
rb_status rb_thread_pass(rb_state *s);
rb_status rb_thread_sleep_ns(rb_state *s, int64_t duration_ns, int64_t *elapsed_ns);
rb_status rb_thread_stop(rb_state *s);
rb_status rb_thread_interrupt(rb_state *s, rb_thread *target, uint32_t flags, rb_value exc);
rb_status rb_thread_wait_cond(rb_state *s, int64_t timeout_ns, int *timed_out);
void rb_thread_signal_waiters(rb_state *s);
uint64_t rb_monotonic_ns(void);

#endif
