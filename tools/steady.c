/* All timed calls reuse one compiled Ruby Proc. */
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <windows.h>
#else
#define _POSIX_C_SOURCE 200809L
#include <sys/resource.h>
#include <time.h>
#endif
#include "../src/rb_internal.h"
#if RB_JIT_NEURAL && RB_JIT_X64
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <errno.h>
#include <inttypes.h>
#if RB_ENABLE_JIT
#include "jit_profile.h"
#endif
#include <stdio.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"steady: %s\n",#c); exit(1); } } while (0)

#ifdef RB_SAMPLE_CPU
void rb_sample_begin(void);
void rb_sample_end(void);
void rb_sample_report(void);
#endif

#ifdef RB_PROFILE_VM
static int profiling;
static uint64_t events[RB_PROF_EVENTS],opcodes[OP_COUNT],builtins[B_NATIVE+1],lookup[RB_CACHE_EVENTS];
static uint64_t methods,blocks,mapped,parameter_pairs,intern_slots,hash_slots,eql_slots;
static uint64_t send_successors[OP_COUNT];

void rb_profile_vm(unsigned event,unsigned detail) {
    if (!profiling) return;
    ++events[event];
    switch (event) {
    case RB_PROF_OPCODE: if (detail<OP_COUNT) ++opcodes[detail]; break;
    case RB_PROF_BUILTIN: ++builtins[detail<B_NATIVE ? detail : B_NATIVE]; break;
    case RB_PROF_FRAME: methods+=detail==C_METHOD; blocks+=detail==C_PROC; break;
    case RB_PROF_PARAMETERS: mapped+=detail; break;
    case RB_PROF_PARAMETER_PAIRS: parameter_pairs+=detail; break;
    case RB_PROF_INTERN: intern_slots+=detail; break;
    case RB_PROF_INTERN_HASH: hash_slots+=detail; break;
    case RB_PROF_INTERN_EQL: eql_slots+=detail; break;
    case RB_PROF_SEND_SUCCESSOR: ++send_successors[detail]; break;
    case RB_PROF_ALLOC: if (!detail) --events[event]; break;
    default: break;
    }
}

void rb_measure_lookup(rb_state *s,unsigned event) {
    (void)s;
    if (profiling) ++lookup[event];
}

static void report_profile(void) {
    printf("profile method_frames=%" PRIu64 " proc_frames=%" PRIu64 " builtin_frames=%" PRIu64
           " parameter_reads=%" PRIu64 " mapped_reads=%" PRIu64 " parameter_pairs=%" PRIu64
           " intern_calls=%" PRIu64 " intern_slots=%" PRIu64 " allocator_positive=%" PRIu64 "\n",
           methods,blocks,events[RB_PROF_BUILTIN],events[RB_PROF_PARAMETERS],mapped,parameter_pairs,
           events[RB_PROF_INTERN],intern_slots,events[RB_PROF_ALLOC]);
    printf("intern hash_calls=%" PRIu64 " hash_probes=%" PRIu64
           " eql_calls=%" PRIu64 " eql_probes=%" PRIu64 "\n",
           events[RB_PROF_INTERN_HASH],hash_slots,events[RB_PROF_INTERN_EQL],eql_slots);
    printf("direct_ruby_calls=%" PRIu64 "\n",events[RB_PROF_FAST_FRAME]);
    printf("lookup hits=%" PRIu64 " misses=%" PRIu64 " collisions=%" PRIu64
           " fast_hits=%" PRIu64 " fast_misses=%" PRIu64 "\n",
           lookup[RB_CACHE_HIT],lookup[RB_CACHE_MISS],lookup[RB_CACHE_COLLISION],
           lookup[RB_FAST_HIT],lookup[RB_FAST_MISS]);
    for (unsigned i=0;i<OP_COUNT;++i)
        if (opcodes[i]) printf("opcode id=%u count=%" PRIu64 "\n",i,opcodes[i]);
    for (unsigned i=0;i<OP_COUNT;++i)
        if (send_successors[i])
            printf("send_successor id=%u count=%" PRIu64 "\n",i,send_successors[i]);
    for (unsigned i=0;i<=B_NATIVE;++i)
        if (builtins[i]) printf("builtin id=%u count=%" PRIu64 "\n",i,builtins[i]);
}
#endif

#ifdef _WIN32
static uint64_t ticks(void) {
    LARGE_INTEGER value;
    CHECK(QueryPerformanceCounter(&value));
    return (uint64_t)value.QuadPart;
}

static uint64_t file_ticks(FILETIME time) {
    return ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
}

static uint64_t cpu_ticks(void) {
    FILETIME created, ended, kernel, user;
    CHECK(GetThreadTimes(GetCurrentThread(),&created,&ended,&kernel,&user));
    return file_ticks(kernel)+file_ticks(user);
}
#else
static uint64_t clock_ticks(clockid_t clock) {
    struct timespec value;
    CHECK(clock_gettime(clock,&value)==0);
    return (uint64_t)value.tv_sec*UINT64_C(1000000000)+(uint64_t)value.tv_nsec;
}

static uint64_t ticks(void) {
    return clock_ticks(CLOCK_MONOTONIC);
}

static uint64_t cpu_ticks(void) {
    return clock_ticks(CLOCK_THREAD_CPUTIME_ID);
}

static double timeval_ms(struct timeval value) {
    return (double)value.tv_sec*1000.0+(double)value.tv_usec/1000.0;
}
#endif

static int64_t integer(const char *text) {
    char *end;
    int64_t value;
    errno=0;
    value=strtoll(text,&end,10);
    CHECK(!errno && end!=text && !*end);
    return value;
}

/* Method/class definitions above this unique line run once. The body retains
 * setup locals lexically and gets fresh invocation locals on each call. */
static char *prepare_source(const char *path,const char *marker,size_t *length) {
    FILE *file=fopen(path,"rb");
    char *source,*line,*split=NULL;
    size_t size,prefix,marker_size=strlen(marker);
    long extent;
    const char open[]="\nproc do\n",close[]="\nend\n";
    CHECK(file && marker_size && fseek(file,0,SEEK_END)==0);
    extent=ftell(file);
    CHECK(extent>0 && (unsigned long)extent<RB_SOURCE_LIMIT-sizeof(open)-sizeof(close));
    CHECK(fseek(file,0,SEEK_SET)==0);
    size=(size_t)extent;
    source=malloc(size+sizeof(open)+sizeof(close));
    CHECK(source && fread(source,1,size,file)==size && fclose(file)==0);
    source[size]=0;
    CHECK(strlen(source)==size);
    for (line=source;line && *line;) {
        if (!strncmp(line,marker,marker_size)) { CHECK(!split); split=line; }
        line=strchr(line,'\n');
        if (line) ++line;
    }
    CHECK(split);
    prefix=(size_t)(split-source);
    memmove(split+sizeof(open)-1,split,size-prefix);
    memcpy(split,open,sizeof(open)-1);
    memcpy(source+size+sizeof(open)-1,close,sizeof(close));
    *length=size+sizeof(open)+sizeof(close)-2;
    return source;
}

static void run(rb_state *s,rb_handle proc,int64_t expected,unsigned count) {
    for (unsigned i=0;i<count;++i) {
        rb_handle_scope iteration;
        rb_handle result;
        int64_t value;
        CHECK(rb_scope_open(s,&iteration)==RB_OK);
        CHECK(rb_call(&iteration,proc,"call",0,NULL,&result)==RB_OK);
        CHECK(rb_get_integer(&iteration,result,&value)==RB_OK && value==expected);
        CHECK(rb_scope_close(&iteration)==RB_OK);
    }
}

int main(int argc,char **argv) {
#if RB_JIT_NEURAL && RB_JIT_X64
    /* Amortize exec for a randomized block of cold trials. Fork before
     * opening a VM. Each child has the same starting allocator and zero
     * inherited warmup. Never run two timed regions at once. */
    if (argc>6 && (!strcmp(argv[5],"--batch") || !strcmp(argv[5],"--batch-warm"))) {
        int batch_warm = !strcmp(argv[5],"--batch-warm");
        for (int i=6;i<argc;++i) {
            pid_t pid=fork();
            CHECK(pid>=0);
            if (!pid) {
                CHECK(setenv("RB_NEURAL",argv[i],1)==0);
                if (batch_warm) {
                    argc=5;
                } else {
                    argv[5]="--cold";
                    argc=6;
                }
                break;
            }
            int status;
            pid_t result;
            do { result=waitpid(pid,&status,0); } while (result<0 && errno==EINTR);
            CHECK(result==pid && WIFEXITED(status) && !WEXITSTATUS(status));
        }
        if (argc>6) return 0;
    }
#endif
    double wall_frequency=1e9,cpu_frequency=1e9;
#ifdef _WIN32
    LARGE_INTEGER qpc_frequency;
    ULONG64 cycle_start,cycle_end;
#else
    struct rusage usage_before,usage_after;
#endif
    rb_state *s;
    rb_handle_scope scope,setup;
    rb_handle proc,compiled,result;
    rb_code *code;
    rb_target home={0,0};
    rb_value source,file,value;
    rb_gc_metrics before;
    rb_status status;
    size_t length;
    uint64_t start,compile,setup_ticks,cpu,wall,instructions,collections;
    int64_t expected,iterations;
    char *text;
    unsigned warmups = argc==6 && !strcmp(argv[5],"--cold") ? 0 : 2;
    if (argc!=5 && warmups) {
        fputs("usage: ruby-steady source.rb body-line-prefix checksum iterations [--cold]\n",stderr);
        return 2;
    }
    expected=integer(argv[3]); iterations=integer(argv[4]);
    CHECK(iterations>0 && iterations<=UINT_MAX);
    text=prepare_source(argv[1],argv[2],&length);
#ifdef _WIN32
    CHECK(QueryPerformanceFrequency(&qpc_frequency));
    wall_frequency=(double)qpc_frequency.QuadPart;
    cpu_frequency=1e7;
#endif
    CHECK(rb_open(NULL,&s)==RB_OK && rb_scope_open(s,&scope)==RB_OK);
    CHECK(rb_handle_push(&scope,RB_NIL,&proc)==RB_OK && rb_scope_open(s,&setup)==RB_OK);
    source=rb_string_new(s,text,length); free(text);
    file=rb_string_new(s,argv[1],strlen(argv[1]));
    CHECK(source!=RB_UNDEF && file!=RB_UNDEF);
    start=ticks();
    status=rb_compile_named(s,source,NULL,file,1,&code);
    compile=ticks()-start;
    CHECK(status==RB_OK);
    CHECK(rb_handle_push(&setup,rb_heap_value(code),&compiled)==RB_OK);
    start=ticks();
    CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    CHECK(rb_api_drive(s,&result)==RB_OK && rb_handle_get(&setup,result,&value)==RB_OK);
    CHECK(rb_type(value,RB_T_PROC));
    setup_ticks=ticks()-start;
    rb_root_store(s,&s->roots[proc.index].value,value);
    CHECK(rb_scope_close(&setup)==RB_OK);
    rb_collect(s);
#if RB_ENABLE_JIT
    int report_jit = jit_profile_start(s);
#endif
    run(s,proc,expected,warmups);
    instructions=s->instructions;
    collections=s->collections;
    before=s->gc.metrics;
#ifdef _WIN32
    CHECK(QueryThreadCycleTime(GetCurrentThread(),&cycle_start));
#else
    CHECK(getrusage(RUSAGE_SELF,&usage_before)==0);
#endif
    cpu=cpu_ticks();
#ifdef RB_PROFILE_VM
    profiling=1;
#endif
#ifdef RB_SAMPLE_CPU
    rb_sample_begin();
#endif
    start=ticks();
    run(s,proc,expected,(unsigned)iterations);
    wall=ticks()-start;
#ifdef RB_SAMPLE_CPU
    rb_sample_end();
#endif
    cpu=cpu_ticks()-cpu;
#ifdef _WIN32
    CHECK(QueryThreadCycleTime(GetCurrentThread(),&cycle_end));
#else
    CHECK(getrusage(RUSAGE_SELF,&usage_after)==0);
#endif
#ifdef RB_PROFILE_VM
    profiling=0;
    puts("instrumented=1");
    report_profile();
#endif
    printf("checksum=%" PRId64 " iterations=%" PRId64 " warmups=%u compile_ms=%.6f setup_ms=%.6f"
           " wall_ms=%.6f cpu_ms=%.6f",
           expected,iterations,warmups,1000.0*(double)compile/wall_frequency,
           1000.0*(double)setup_ticks/wall_frequency,1000.0*(double)wall/wall_frequency,
           1000.0*(double)cpu/cpu_frequency);
#ifdef _WIN32
    printf(" thread_cycles=%" PRIu64,(uint64_t)(cycle_end-cycle_start));
#endif
    printf(" vm_steps=%" PRIu64 " collections=%" PRIu64 " gc_units=%" PRIu64,
           s->instructions-instructions,
           s->collections-collections,s->gc.metrics.units-before.units);
#ifndef _WIN32
    printf(" user_ms=%.6f sys_ms=%.6f ru_nivcsw=%ld ru_minflt=%ld ru_majflt=%ld",
           timeval_ms(usage_after.ru_utime)-timeval_ms(usage_before.ru_utime),
           timeval_ms(usage_after.ru_stime)-timeval_ms(usage_before.ru_stime),
           usage_after.ru_nivcsw-usage_before.ru_nivcsw,
           usage_after.ru_minflt-usage_before.ru_minflt,
           usage_after.ru_majflt-usage_before.ru_majflt);
#endif
    putchar('\n');
#ifdef RB_SAMPLE_CPU
    rb_sample_report();
#endif
#if RB_ENABLE_JIT
#if RB_JIT_NEURAL && RB_JIT_X64
    if (s->jit_mode && s->jit) {
        const rb_jit_cache *c=(const rb_jit_cache *)s->jit;
        printf("nn_members=%u ",c->nn_members);
        for (unsigned i=0;i<5;++i) printf("nn_group%u=%u ",i,c->nn_groups[i]);
        for (unsigned i=0;i<6;++i) printf("v10_a%u=%u ",i,c->nn_admission==10 ? c->v10_admit[i] : 0u);
        for (unsigned i=0;i<3;++i) printf("v10_f%u=%u ",i,c->nn_admission==10 ? c->v10_fb[i] : 0u);
        printf("v10_fb_visits=%u v11_t2=%u v11_inl=%u v11_licm=%u v11_vh=%u v11_vo=%u v11_tv=%u ",
               c->nn_admission==10 ? c->v10_fb_visits : 0u,
               c->v11_tier2_compiled,c->v11_inlined_sites,c->v11_licm_hoisted,
               c->v11_vhash_elided,c->v11_vobj_elided,
               c->nn_admission==11 ? c->v11_t2_visits : 0u);
        for (unsigned i=0;i<8;++i) printf("v11_a%u=%u ",i,c->nn_admission==11 ? c->v11_act[i] : 0u);
        printf("nn_direct=%u nn_infers=%u ",c->nn_direct,c->nn_infers);
        printf("nn_changes=%u nn_eligible=%u nn_proposals=%u ",
               c->nn_changes,c->nn_eligible,c->nn_proposals);
        printf("nn_clipped=%u nn_reviews=%u nn_revisions=%u ",
               c->nn_clipped,c->nn_reviews,c->nn_revisions);
        printf("nn_path=%llu nn_visits=%u nn_facts=%llu nn_call=%llu nn_soon=%llu ",
            (unsigned long long)c->nn_path,c->nn_visits,(unsigned long long)c->nn_counts[3],
            (unsigned long long)c->nn_counts[4],(unsigned long long)c->nn_counts[5]);
        printf("nn_base=%llu nn_keep=%llu nn_pause=%llu nn_matched=%u nn_delay=%llu nn_defer=%llu nn_lean=%llu nn_watch=%llu nn_wakes=%u nn_lean_emits=%u helpers=%llu exits=%llu native=%llu code_bytes=%u peak=%u compile_ns=%llu\n",
            (unsigned long long)c->nn_counts[0],
            c->nn_admission ? 0ULL : (unsigned long long)c->nn_counts[1],
            c->nn_admission ? 0ULL : (unsigned long long)c->nn_counts[2],c->nn_matched,
            c->nn_admission==1 ? (unsigned long long)c->nn_counts[1] : 0ULL,
            c->nn_admission==1 ? (unsigned long long)c->nn_counts[2] : 0ULL,
            c->nn_admission>=NN_ADAPTIVE ? (unsigned long long)c->nn_counts[1] : 0ULL,
            c->nn_admission>=NN_ADAPTIVE ? (unsigned long long)c->nn_counts[2] : 0ULL,
            c->nn_wakes,c->nn_lean_emits,(unsigned long long)c->safepoint_calls,
            (unsigned long long)(c->side_exits+c->guards+c->body_side_exits),
            (unsigned long long)(c->steps+c->call_steps+c->iter_steps+c->body_steps),
            c->used,c->peak,(unsigned long long)c->compile_ns);
    }
#endif
    if (report_jit) jit_profile_report(s);
#endif
    CHECK(rb_scope_close(&scope)==RB_OK);
    rb_close(s);
    return 0;
}
