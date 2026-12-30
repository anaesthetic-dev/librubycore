/* Phase 5.4 / 5.5 Thread, GVL, rb_nogvl, Mutex, CV, Queue, and concurrency tests. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <ruby_core.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static double now_sec(void) {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}
#else
#include <time.h>
static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}
#endif

static void fail_at(int line, const char *expr) {
    fprintf(stderr, "stdlib_thread.c:%d: assertion failed: %s\n", line, expr);
    exit(1);
}
#define CHECK(cond) do { if (!(cond)) fail_at(__LINE__, #cond); } while (0)

static rb_state *open_vm(int enable_jit) {
    rb_state *s = NULL;
    CHECK(rb_open(NULL, &s) == RB_OK);
    if (enable_jit) (void)rb_set_jit_limit(s, 262144);
    return s;
}

static int64_t eval_int(rb_state *s, const char *src) {
    rb_handle_scope sc;
    rb_handle res;
    int64_t v = 0;
    CHECK(rb_scope_open(s, &sc) == RB_OK);
    rb_status st = rb_eval(&sc, src, strlen(src), NULL, &res);
    if (st != RB_OK) {
        char buf[256] = {0}; size_t len = 0;
        if (rb_copy_string(&sc, res, buf, sizeof(buf) - 1, &len) == RB_OK)
            fprintf(stderr, "eval_int failed (%d): %.*s\nSource: %s\n", (int)st, (int)len, buf, src);
        else
            fprintf(stderr, "eval_int failed (%d)\nSource: %s\n", (int)st, src);
        exit(1);
    }
    CHECK(rb_get_integer(&sc, res, &v) == RB_OK);
    CHECK(rb_scope_close(&sc) == RB_OK);
    return v;
}

static void test_thread_basics(void) {
    rb_state *s = open_vm(0);
    /* Spawn, arguments, value, join, status, alive?, thread-locals, name, priority */
    CHECK(eval_int(s,
        "t = Thread.new(10, 32) { |a, b| a + b }\n"
        "t.value"
    ) == 42);

    CHECK(eval_int(s,
        "t = Thread.new { Thread.current[:x] = 7; Thread.current['y'] = 35; Thread.current[:x] + Thread.current[:y] }\n"
        "v = t.value\n"
        "(t.alive? ? 0 : 1) + (t.status == false ? 10 : 0) + (t.key?(:x) ? 100 : 0) + v"
    ) == 153);

    CHECK(eval_int(s,
        "t = Thread.current\n"
        "t.name = 'main-worker'\n"
        "t[:k] = 99\n"
        "a = t.fetch(:k)\n"
        "t[:k] = nil\n"
        "b = t.key?(:k) ? 1 : 0\n"
        "c = t.fetch(:k, 5)\n"
        "(t == Thread.main ? 1 : 0) + (t.name == 'main-worker' ? 10 : 0) + a + b + c"
    ) == 115);

    /* Exception propagation on join/value + status == nil */
    CHECK(eval_int(s,
        "t = Thread.new { raise 'boom' }\n"
        "caught = 0\n"
        "begin\n"
        "  t.join\n"
        "rescue RuntimeError => e\n"
        "  caught = (e.message == 'boom' ? 1 : 0)\n"
        "end\n"
        "caught + (t.status.nil? ? 10 : 0)"
    ) == 11);

    /* Join with timeout returns nil while still running, then self once done */
    CHECK(eval_int(s,
        "t = Thread.new { sleep(0.08); 77 }\n"
        "early = t.join(0.01)\n"
        "done = t.join(2.0)\n"
        "(early.nil? ? 1 : 0) + (done == t ? 10 : 0) + t.value"
    ) == 88);

    rb_close(s);
}

static void test_mutex_and_cv(void) {
    rb_state *s = open_vm(0);
    /* Contended Mutex#synchronize across 4 threads (with GC + preemption) */
    CHECK(eval_int(s,
        "m = Mutex.new\n"
        "total = 0\n"
        "threads = []\n"
        "i = 0\n"
        "while i < 4\n"
        "  threads.push(Thread.new {\n"
        "    j = 0\n"
        "    while j < 250\n"
        "      m.synchronize do\n"
        "        v = total\n"
        "        Thread.pass if (j % 25) == 0\n"
        "        total = v + 1\n"
        "      end\n"
        "      j += 1\n"
        "    end\n"
        "  })\n"
        "  i += 1\n"
        "end\n"
        "threads.each { |t| t.join }\n"
        "total"
    ) == 1000);

    /* Recursive lock raises ThreadError */
    CHECK(eval_int(s,
        "m = Mutex.new\n"
        "ok = 0\n"
        "m.synchronize do\n"
        "  ok += (m.locked? && m.owned?) ? 1 : 0\n"
        "  ok += m.try_lock ? 0 : 10\n"
        "  begin\n"
        "    m.lock\n"
        "  rescue ThreadError\n"
        "    ok += 100\n"
        "  end\n"
        "end\n"
        "ok + (m.locked? ? 0 : 1000)"
    ) == 1111);

    /* ConditionVariable wait + signal + broadcast */
    CHECK(eval_int(s,
        "m = Mutex.new\n"
        "cv = ConditionVariable.new\n"
        "ready = false\n"
        "res = 0\n"
        "w = Thread.new {\n"
        "  m.synchronize do\n"
        "    cv.wait(m) until ready\n"
        "    res = 123\n"
        "  end\n"
        "}\n"
        "sleep(0.02)\n"
        "m.synchronize do\n"
        "  ready = true\n"
        "  cv.signal\n"
        "end\n"
        "w.join\n"
        "res"
    ) == 123);

    /* On an asynchronous exception the rescue must still own the mutex. */
    CHECK(eval_int(s,
        "m = Mutex.new; cv = ConditionVariable.new; q = Queue.new; result = 0\n"
        "w = Thread.new { m.synchronize do\n"
        "  begin; q.push(1); cv.wait(m, 2); rescue RuntimeError => e\n"
        "    result = 42 if m.owned? && e.message == 'interrupt'\n"
        "  end\n"
        "end }\n"
        "q.pop; m.synchronize { w.raise(RuntimeError, 'interrupt'); Thread.pass }; w.join; result"
    ) == 42);

    /* ConditionVariable broadcast wakes multiple waiters */
    CHECK(eval_int(s,
        "m = Mutex.new\n"
        "cv = ConditionVariable.new\n"
        "go = false\n"
        "done = 0\n"
        "ws = [1, 2, 3].map do\n"
        "  Thread.new {\n"
        "    m.synchronize do\n"
        "      cv.wait(m) until go\n"
        "      done += 1\n"
        "    end\n"
        "  }\n"
        "end\n"
        "sleep(0.02)\n"
        "m.synchronize { go = true; cv.broadcast }\n"
        "ws.each { |t| t.join }\n"
        "done"
    ) == 3);

    rb_close(s);
}

static void test_queue_and_sized_queue(void) {
    rb_state *s = open_vm(0);
    /* Producer/consumer pipeline with Queue + close wakeup */
    CHECK(eval_int(s,
        "q = Queue.new\n"
        "p1 = Thread.new { i = 1; while i <= 100; q << i; i += 1; end; q.close }\n"
        "sum = 0\n"
        "c1 = Thread.new { while (v = q.pop); sum += v; end }\n"
        "p1.join; c1.join\n"
        "sum + (q.closed? ? 10000 : 0)"
    ) == 15050);

    /* SizedQueue backpressure (max = 3, 50 items across producer/consumer) */
    CHECK(eval_int(s,
        "sq = SizedQueue.new(3)\n"
        "prod = Thread.new { i = 1; while i <= 50; sq.push(i); i += 1; end; sq.close }\n"
        "sum = 0\n"
        "cons = Thread.new { while (v = sq.pop); sum += v; end }\n"
        "prod.join; cons.join\n"
        "sum + sq.max"
    ) == 1278);

    /* Pushing to closed Queue raises ClosedQueueError */
    CHECK(eval_int(s,
        "q = Queue.new\n"
        "q.close\n"
        "begin\n"
        "  q.push(1)\n"
        "  0\n"
        "rescue ClosedQueueError\n"
        "  1\n"
        "end"
    ) == 1);

    rb_close(s);
}

static void test_nogvl_parallelism_and_io(void) {
    rb_state *s = open_vm(0);
    /* Two threads sleeping 0.15s concurrently must finish in well under 0.28s */
    double t0 = now_sec();
    CHECK(eval_int(s,
        "a = Thread.new { sleep(0.15); 1 }\n"
        "b = Thread.new { sleep(0.15); 2 }\n"
        "a.value + b.value"
    ) == 3);
    double dt = now_sec() - t0;
    CHECK(dt >= 0.10 && dt < 0.28);

    /* Blocking IO.pipe read releases GVL so writer thread can write concurrently */
    CHECK(eval_int(s,
        "pair = IO.pipe; r = pair[0]; w = pair[1]\n"
        "reader = Thread.new { r.read(5) }\n"
        "sleep(0.02)\n"
        "w.write('hello')\n"
        "w.close\n"
        "got = reader.value\n"
        "r.close\n"
        "got == 'hello' ? 1 : 0"
    ) == 1);

    rb_close(s);
}

static void test_interrupts_kill_and_jit(void) {
    /* Verify Thread#kill & Thread#raise interrupt:
     * 1. Blocking sleep
     * 2. Blocking IO.pipe read (POSIX wakeup pipe)
     * 3. JIT-compiled tight infinite loop (while true; end), running ensure and bypassing rescue! */
    rb_state *s = open_vm(1);

    /* 1. Kill sleeping thread, ensure runs, rescue cannot catch kill */
    CHECK(eval_int(s,
        "ensured = 0\n"
        "rescued = 0\n"
        "t = Thread.new {\n"
        "  begin\n"
        "    sleep(10)\n"
        "  rescue Exception\n"
        "    rescued = 1\n"
        "  ensure\n"
        "    ensured = 1\n"
        "  end\n"
        "}\n"
        "sleep(0.02)\n"
        "t.kill\n"
        "t.join\n"
        "ensured * 10 + rescued"
    ) == 10);

    /* 2. Thread#raise wakes sleeping thread and IS catchable by rescue */
    CHECK(eval_int(s,
        "caught = 0\n"
        "t = Thread.new {\n"
        "  begin\n"
        "    sleep(10)\n"
        "  rescue RuntimeError => e\n"
        "    caught = (e.message == 'ping' ? 7 : 0)\n"
        "  end\n"
        "  caught\n"
        "}\n"
        "sleep(0.02)\n"
        "t.raise(RuntimeError, 'ping')\n"
        "t.value"
    ) == 7);

    /* 3. Kill hot JIT infinite loop: ensure runs, rescue skipped! */
    CHECK(eval_int(s,
        "ensured = 0\n"
        "rescued = 0\n"
        "started = false\n"
        "t = Thread.new {\n"
        "  begin\n"
        "    i = 0\n"
        "    while true\n"
        "      i += 1\n"
        "      started = true if i == 200\n"
        "    end\n"
        "  rescue Exception\n"
        "    rescued = 1\n"
        "  ensure\n"
        "    ensured = 1\n"
        "  end\n"
        "}\n"
        "sleep(0.01) until started\n"
        "t.kill\n"
        "t.join\n"
        "ensured * 10 + rescued"
    ) == 10);

#ifndef _WIN32
    /* 4. POSIX: Thread#kill interrupts a thread blocked in IO.pipe#read */
    CHECK(eval_int(s,
        "pair = IO.pipe; r = pair[0]; w = pair[1]\n"
        "ensured = 0\n"
        "t = Thread.new {\n"
        "  begin\n"
        "    r.read(16)\n"
        "  ensure\n"
        "    ensured = 1\n"
        "  end\n"
        "}\n"
        "sleep(0.02)\n"
        "t.kill\n"
        "t.join\n"
        "r.close; w.close\n"
        "ensured"
    ) == 1);
#endif

    rb_close(s);
}

static void test_fiber_cross_thread_and_deadlock(void) {
    rb_state *s = open_vm(0);

    /* Cross-thread Fiber#resume raises FiberError */
    CHECK(eval_int(s,
        "f = Fiber.new { Fiber.yield(1); 2 }\n"
        "a = f.resume\n"
        "t = Thread.new {\n"
        "  begin\n"
        "    f.resume\n"
        "    0\n"
        "  rescue FiberError\n"
        "    10\n"
        "  end\n"
        "}\n"
        "b = t.value\n"
        "c = f.resume\n"
        "a + b + c"
    ) == 13);

    /* Single-thread deadlock detection on Queue#pop and Thread.stop */
    CHECK(eval_int(s,
        "ok = 0\n"
        "begin; Queue.new.pop; rescue ThreadError; ok += 1; end\n"
        "begin; Thread.stop; rescue ThreadError; ok += 10; end\n"
        "ok"
    ) == 11);

    /* Multi-thread all-sleeping deadlock detection */
    CHECK(eval_int(s,
        "q1 = Queue.new\n"
        "q2 = Queue.new\n"
        "t = Thread.new { q1.pop }\n"
        "ok = 0\n"
        "begin\n"
        "  q2.pop\n"
        "rescue ThreadError\n"
        "  ok = 1\n"
        "end\n"
        "q1 << :done\n"
        "t.join\n"
        "ok"
    ) == 1);

    rb_close(s);
}

static void test_gc_stress_and_shutdown(void) {
    /* Multi-thread allocation + GC stress across 4 active threads */
    rb_state *s = open_vm(1);
    CHECK(eval_int(s,
        "threads = [1, 2, 3, 4].map do |id|\n"
        "  Thread.new(id) do |k|\n"
        "    sum = 0\n"
        "    i = 0\n"
        "    while i < 1500\n"
        "      a = [k, i, 's' + i.to_s]\n"
        "      h = { :k => a[0], :v => a[1] }\n"
        "      sum += h[:k] + h[:v]\n"
        "      i += 1\n"
        "    end\n"
        "    sum\n"
        "  end\n"
        "end\n"
        "total = 0\n"
        "threads.each { |t| total += t.value }\n"
        "total"
    ) == (1 + 2 + 3 + 4) * 1500 + 4 * (1499 * 1500 / 2));
    rb_close(s);

    /* Clean rb_close while worker threads are still sleeping AND spinning (0 leaks!) */
    s = open_vm(1);
    CHECK(eval_int(s,
        "Thread.new { sleep(30) }\n"
        "Thread.new { i = 0; while true; i += 1; end }\n"
        "sleep(0.02)\n"
        "1"
    ) == 1);
    rb_close(s);
}

int main(void) {
    test_thread_basics();
    test_mutex_and_cv();
    test_queue_and_sized_queue();
    test_nogvl_parallelism_and_io();
    test_interrupts_kill_and_jit();
    test_fiber_cross_thread_and_deadlock();
    test_gc_stress_and_shutdown();
    puts("stdlib-thread-test: all checks passed");
    return 0;
}
