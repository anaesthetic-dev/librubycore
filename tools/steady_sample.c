/* Linux x86-64 CPU sampling for the standalone steady-state diagnostic. */
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <ucontext.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"steady sample: %s\n",#c); exit(1); } } while (0)

enum { SAMPLE_CAPACITY=16384 };
static _Atomic uintptr_t samples[SAMPLE_CAPACITY];
static _Atomic unsigned sample_count;

static void capture_sample(int signal_number,siginfo_t *info,void *context) {
    const ucontext_t *interrupted=context;
    unsigned index=atomic_load_explicit(&sample_count,memory_order_relaxed);
    (void)signal_number;
    (void)info;
    if (index<SAMPLE_CAPACITY) {
        atomic_store_explicit(&samples[index],(uintptr_t)interrupted->uc_mcontext.gregs[REG_RIP],
                              memory_order_relaxed);
        atomic_store_explicit(&sample_count,index+1,memory_order_relaxed);
    }
}

void rb_sample_begin(void) {
    const char *interval=getenv("RB_STEADY_SAMPLE_US");
    struct sigaction action={0};
    struct itimerval timer={0};
    char *end;
    long microseconds;

    CHECK(interval && *interval);
    errno=0;
    microseconds=strtol(interval,&end,10);
    CHECK(!errno && !*end && microseconds>=1000 && microseconds<=999999);
    CHECK(atomic_is_lock_free(&sample_count) && atomic_is_lock_free(&samples[0]));
    for (unsigned i=0;i<SAMPLE_CAPACITY;++i)
        atomic_store_explicit(&samples[i],0,memory_order_relaxed);
    action.sa_sigaction=capture_sample;
    action.sa_flags=SA_SIGINFO|SA_RESTART;
    CHECK(sigemptyset(&action.sa_mask)==0);
    CHECK(sigaction(SIGPROF,&action,NULL)==0);
    timer.it_interval.tv_usec=microseconds;
    timer.it_value=timer.it_interval;
    CHECK(setitimer(ITIMER_PROF,&timer,NULL)==0);
}

void rb_sample_end(void) {
    struct itimerval timer={0};
    sigset_t blocked;
    CHECK(sigemptyset(&blocked)==0 && sigaddset(&blocked,SIGPROF)==0);
    CHECK(sigprocmask(SIG_BLOCK,&blocked,NULL)==0);
    CHECK(setitimer(ITIMER_PROF,&timer,NULL)==0);
}

void rb_sample_report(void) {
    unsigned count=atomic_load_explicit(&sample_count,memory_order_relaxed);
    FILE *maps=fopen("/proc/self/maps","r");
    char *line=NULL;
    size_t capacity=0;

    CHECK(maps);
    printf("samples=%u saturated=%u\n",count,(unsigned)(count==SAMPLE_CAPACITY));
    puts("maps_begin");
    while (getline(&line,&capacity,maps)>=0) fputs(line,stdout);
    CHECK(!ferror(maps) && fclose(maps)==0);
    free(line);
    puts("maps_end");
    for (unsigned i=0;i<count;++i)
        printf("rip=%" PRIxPTR "\n",atomic_load_explicit(&samples[i],memory_order_relaxed));
}
