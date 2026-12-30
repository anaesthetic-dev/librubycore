/* C-only memory/latency fixtures. Instrumentation storage belongs to this tool,
 * never to rb_state. See docs/BENCHMARKS.md for measurement boundaries. */
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#if defined(__APPLE__)
/* malloc_size is a Darwin extension; its SDK header needs the Darwin types. */
#define _DARWIN_C_SOURCE 1
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif
#include "../src/rb_internal.h"
#include <stdio.h>
#include <inttypes.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <malloc.h>
#elif defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__linux__)
#include <malloc.h>
#endif

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#define SAMPLE_LIMIT 1048576u
typedef struct samples { uint64_t ticks[SAMPLE_LIMIT]; size_t count, dropped; } samples;
static samples pauses, idle_polls, cycles, forced_steps, batches, full_pauses;
static double frequency;
#ifdef RB_MEASURE_LOOKUP
static uint64_t lookup_events[RB_CACHE_EVENTS];
void rb_measure_lookup(rb_state *s, unsigned event) { (void)s; CHECK(event<RB_CACHE_EVENTS); ++lookup_events[event]; }
#endif
static void lookup_reset(void) {
#ifdef RB_MEASURE_LOOKUP
    memset(lookup_events,0,sizeof(lookup_events));
#endif
}
static void lookup_report(void) {
#ifdef RB_MEASURE_LOOKUP
    printf("lookup capacity=%u entry_bytes=%zu state_bytes=%zu hits=%" PRIu64 " misses=%" PRIu64
        " bypass=%" PRIu64 " collisions=%" PRIu64 " invalidations=%" PRIu64 " clears=%" PRIu64 " wraps=%" PRIu64 "\n",
        (unsigned)RB_CALL_CACHE_SIZE,sizeof(rb_call_cache),sizeof(rb_state),lookup_events[RB_CACHE_HIT],lookup_events[RB_CACHE_MISS],
        lookup_events[RB_CACHE_BYPASS],lookup_events[RB_CACHE_COLLISION],lookup_events[RB_CACHE_INVALIDATE],lookup_events[RB_CACHE_CLEAR],lookup_events[RB_CACHE_WRAP]);
#ifdef RB_FAST_FIXNUM
    printf("fast enabled=%u hits=%" PRIu64 " guard_misses=%" PRIu64 "\n",
        (unsigned)RB_FAST_FIXNUM,lookup_events[RB_FAST_HIT],lookup_events[RB_FAST_MISS]);
#endif
#endif
}
#ifdef RB_MEASURE_GC
static int observing;
static uint32_t previous_phase;
static uint64_t cycle_start;
#endif

static void observe(int active) {
#ifdef RB_MEASURE_GC
    observing=active;
#else
    (void)active;
#endif
}

static uint64_t clock_ticks(void) {
#ifdef _WIN32
    LARGE_INTEGER t; CHECK(QueryPerformanceCounter(&t)); return (uint64_t)t.QuadPart;
#else
    struct timespec t; CHECK(clock_gettime(CLOCK_MONOTONIC,&t)==0);
    return (uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec;
#endif
}
static void clock_init(void) {
#ifdef _WIN32
    LARGE_INTEGER f; CHECK(QueryPerformanceFrequency(&f)); frequency=(double)f.QuadPart;
#else
    frequency=1e9;
#endif
}
static void sample(samples *v, uint64_t ticks) {
    if (v->count<SAMPLE_LIMIT) v->ticks[v->count++]=ticks; else ++v->dropped;
}
static int compare_ticks(const void *a, const void *b) {
    uint64_t x=*(const uint64_t *)a,y=*(const uint64_t *)b; return (x>y)-(x<y);
}
static void distribution(const char *name, samples *v) {
    size_t i; double total=0;
    printf("time name=%s n=%zu dropped=%zu",name,v->count,v->dropped);
    if (v->count) {
        for (i=0;i<v->count;++i) total+=(double)v->ticks[i];
        qsort(v->ticks,v->count,sizeof(*v->ticks),compare_ticks);
        printf(" min_us=%.3f p50_us=%.3f p95_us=%.3f p99_us=%.3f max_us=%.3f total_ms=%.3f",
            v->ticks[0]*1e6/frequency,v->ticks[(v->count*50+99)/100-1]*1e6/frequency,
            v->ticks[(v->count*95+99)/100-1]*1e6/frequency,v->ticks[(v->count*99+99)/100-1]*1e6/frequency,
            v->ticks[v->count-1]*1e6/frequency,total*1e3/frequency);
    }
    putchar('\n'); CHECK(!v->dropped);
}
static void reset_observation(void) {
    pauses.count=idle_polls.count=cycles.count=forced_steps.count=0;
    pauses.dropped=idle_polls.dropped=cycles.dropped=forced_steps.dropped=0;
#ifdef RB_MEASURE_GC
    cycle_start=0;
#endif
}
#ifdef RB_MEASURE_GC
uint64_t rb_measure_gc_begin(rb_state *s) {
    if (!observing) return 0;
    previous_phase=s->gc.phase; return clock_ticks();
}
void rb_measure_gc_end(rb_state *s, uint32_t budget, uint64_t started) {
    uint64_t ended;
    if (!observing) return;
    ended=clock_ticks();
    if (!s->gc.metrics.last_step) { sample(&idle_polls,ended-started); return; }
    sample(budget==1024 ? &forced_steps : &pauses,ended-started);
    if (previous_phase==RB_GC_IDLE) cycle_start=started;
    if (s->gc.phase==RB_GC_IDLE && cycle_start) {
        sample(&cycles,ended-cycle_start); cycle_start=0;
    }
}
#endif

typedef struct tracker {
    size_t requested, peak_requested, usable, peak_usable, blocks, allocations, resizes;
    size_t transient_requested, transient_usable, peak_committed, peak_reserved;
    int private_heap, walk_each, forbid_positive;
#ifdef _WIN32
    HANDLE heap;
#endif
} tracker;
typedef struct heap_totals { size_t busy, overhead, committed, reserved, mappings; } heap_totals;

/* Walk every distinct VirtualAlloc mapping, including large HeapAlloc blocks
 * which have no PROCESS_HEAP_REGION record. Include the heap control mapping.
 * NO_SERIALIZE disables LFH; there are no competing users of this heap. */
static heap_totals heap_usage(tracker *t) {
    heap_totals out={0};
#ifdef _WIN32
    PROCESS_HEAP_ENTRY e; MEMORY_BASIC_INFORMATION m; void *bases[1024]; size_t n=0,i;
    uintptr_t region_low=0,region_high=0;
    if (!t->private_heap) return out;
    CHECK(VirtualQuery(t->heap,&m,sizeof(m))==sizeof(m)); bases[n++]=m.AllocationBase;
    memset(&e,0,sizeof(e));
    while (HeapWalk(t->heap,&e)) {
        uintptr_t address=(uintptr_t)e.lpData;
        if (e.wFlags & PROCESS_HEAP_ENTRY_BUSY) { out.busy+=e.cbData; out.overhead+=e.cbOverhead; }
        /* This isolated heap cannot mutate during its walk. Reuse a queried
         * region's allocation base instead of entering the kernel per block. */
        if (address>=region_low && address<region_high) continue;
        CHECK(VirtualQuery(e.lpData,&m,sizeof(m))==sizeof(m) && m.AllocationBase);
        region_low=(uintptr_t)m.BaseAddress; CHECK(m.RegionSize<=UINTPTR_MAX-region_low);
        region_high=region_low+m.RegionSize;
        for (i=0;i<n && bases[i]!=m.AllocationBase;++i) { }
        if (i==n) { CHECK(n<sizeof(bases)/sizeof(*bases)); bases[n++]=m.AllocationBase; }
    }
    CHECK(GetLastError()==ERROR_NO_MORE_ITEMS);
    for (i=0;i<n;++i) {
        uintptr_t p=(uintptr_t)bases[i];
        while (VirtualQuery((void *)p,&m,sizeof(m))==sizeof(m) && m.AllocationBase==bases[i]) {
            CHECK(m.RegionSize && p<=UINTPTR_MAX-m.RegionSize);
            out.reserved+=m.RegionSize;
            if (m.State==MEM_COMMIT) out.committed+=m.RegionSize;
            p+=m.RegionSize;
        }
    }
    out.mappings=n;
    if (out.committed>t->peak_committed) t->peak_committed=out.committed;
    if (out.reserved>t->peak_reserved) t->peak_reserved=out.reserved;
#else
    (void)t;
#endif
    return out;
}
static size_t usable_bytes(tracker *t, void *p, size_t requested) {
    size_t n;
    if (!p) return 0;
#ifdef _WIN32
    n=t->private_heap ? (size_t)HeapSize(t->heap,0,p) : _msize(p); CHECK(n!=SIZE_MAX);
#elif defined(__APPLE__)
    (void)t; n=malloc_size(p);
#elif defined(__linux__)
    (void)t; n=malloc_usable_size(p);
#else
    (void)t; n=requested; /* Explicitly identified as unavailable in the output. */
#endif
    CHECK(n>=requested); return n;
}
static void *allocate(void *context, void *old, size_t before, size_t after) {
    tracker *t=context; void *p=NULL; size_t was=usable_bytes(t,old,before),now=0;
    int had_old=old!=NULL;
    CHECK(t->requested>=before && t->usable>=was && (old || !before));
    if (after) {
        CHECK(!t->forbid_positive); ++t->allocations; if (old) ++t->resizes;
#ifdef _WIN32
        if (t->private_heap) {
            p=HeapAlloc(t->heap,0,after); if (!p) return NULL;
            now=usable_bytes(t,p,after);
            if (t->requested+after>t->transient_requested) t->transient_requested=t->requested+after;
            if (t->usable+now>t->transient_usable) t->transient_usable=t->usable+now;
            if (t->walk_each) (void)heap_usage(t);
            if (old) memcpy(p,old,before<after ? before : after);
        } else
#endif
        { p=realloc(old,after); if (!p) return NULL; now=usable_bytes(t,p,after); }
    }
#ifdef _WIN32
    if (t->private_heap) { if (old) CHECK(HeapFree(t->heap,0,old)); }
    else
#endif
    if (!after) free(old);
    t->requested=t->requested-before+after; t->usable=t->usable-was+now;
    if (after && !had_old) ++t->blocks;
    if (!after && had_old) { CHECK(t->blocks); --t->blocks; }
    if (t->requested>t->peak_requested) t->peak_requested=t->requested;
    if (t->usable>t->peak_usable) t->peak_usable=t->usable;
    if (t->walk_each) (void)heap_usage(t);
    return p;
}
static void tracker_open(tracker *t, int private_heap) {
    memset(t,0,sizeof(*t)); t->private_heap=private_heap;
#ifdef _WIN32
    if (private_heap) { t->heap=HeapCreate(HEAP_NO_SERIALIZE,0,0); CHECK(t->heap); }
#else
    CHECK(!private_heap);
#endif
}
static void tracker_close(tracker *t) {
    CHECK(!t->requested && !t->usable && !t->blocks);
#ifdef _WIN32
    if (t->private_heap) CHECK(HeapDestroy(t->heap));
#endif
}
static void allocator_check(int private_heap) {
    tracker t; unsigned char *p; heap_totals heap; unsigned i;
    tracker_open(&t,private_heap);
    p=allocate(&t,NULL,0,64); CHECK(p);
    for (i=0;i<64;++i) p[i]=(unsigned char)i;
    p=allocate(&t,p,64,2u*1024u*1024u); CHECK(p);
    for (i=0;i<64;++i) CHECK(p[i]==i);
    heap=heap_usage(&t);
    if (private_heap) CHECK(heap.committed>=t.requested && heap.reserved>=heap.committed && heap.mappings>=2);
    p=allocate(&t,p,2u*1024u*1024u,32); CHECK(p);
    for (i=0;i<32;++i) CHECK(p[i]==i);
    (void)allocate(&t,p,32,0); tracker_close(&t);
    puts("allocator_checks=passed resize_copy_shrink_release large_block_bytes=2097152");
}
static rb_handle eval(rb_handle_scope *scope, const char *text, const rb_handle *binding) {
    rb_handle result={0}; rb_status status=rb_eval(scope,text,strlen(text),binding,&result);
    if (status!=RB_OK) {
        char message[256]; size_t n=0;
        fprintf(stderr,"source: %s\n",text);
        if (rb_copy_string(scope,result,message,sizeof(message),&n)==RB_OK) fprintf(stderr,"error: %.*s\n",(int)n,message);
    }
    CHECK(status==RB_OK); return result;
}
static void number(rb_handle_scope *scope, rb_handle value, int64_t expected) {
    int64_t actual; CHECK(rb_get_integer(scope,value,&actual)==RB_OK && actual==expected);
}
static void run_text(rb_state *s, rb_handle binding, const char *text, int64_t expected) {
    rb_handle_scope scope; CHECK(rb_scope_open(s,&scope)==RB_OK);
    number(&scope,eval(&scope,text,&binding),expected); CHECK(rb_scope_close(&scope)==RB_OK);
}
static void settle(rb_state *s, tracker *t) {
    size_t n=t ? t->allocations : 0;
    if (t) t->forbid_positive=1;
    rb_collect(s); rb_collect(s); /* Finish a partial cycle, then collect a fresh epoch. */
    if (t) { CHECK(t->allocations==n); t->forbid_positive=0; }
    CHECK(s->gc.phase==RB_GC_IDLE);
}
static void snapshot(rb_state *s, tracker *t, const char *phase) {
    rb_header *h; rb_header *heads[]={s->gc.objects,s->gc.old}; size_t count[RB_T_COUNT]={0}, headers=0; heap_totals heap=heap_usage(t);
    CHECK(t->requested==s->gc.allocated_bytes && s->gc.phase==RB_GC_IDLE);
    if (t->private_heap) CHECK(heap.committed>=t->requested && heap.reserved>=heap.committed);
    printf("memory phase=%s requested=%zu requested_peak=%zu usable=%zu usable_peak=%zu live_blocks=%zu allocations=%zu resizes=%zu\n",
        phase,t->requested,t->peak_requested,t->usable,t->peak_usable,t->blocks,t->allocations,t->resizes);
    if (t->private_heap) printf("heap phase=%s busy_data=%zu busy_overhead=%zu committed=%zu allocator_inclusive=%zu reserved=%zu mappings=%zu observed_commit_peak=%zu observed_reserve_peak=%zu transient_requested_peak=%zu transient_usable_peak=%zu\n",
        phase,heap.busy,heap.overhead,heap.committed,heap.committed+sizeof(*t),heap.reserved,heap.mappings,t->peak_committed,t->peak_reserved,
        t->transient_requested,t->transient_usable);
    for (unsigned gen=0;gen<2;++gen) for (h=heads[gen];h;h=h->alloc_next) {
        CHECK(h->type<RB_T_COUNT); ++count[h->type]; headers+=h->bytes;
        if (h->type==RB_T_FIBER) {
            rb_fiber *f=(rb_fiber *)h;
            printf("stack phase=%s role=%s status=%u values=%u/%u frames=%u/%u continuations=%u/%u capacity_bytes=%zu\n",
                phase,f==s->main_fiber ? "main" : f->flags & RB_FIBER_ENUMERATOR ? "enumerator" : "fiber",f->status,
                f->value_count,f->value_capacity,f->frame_count,f->frame_capacity,f->cont_count,f->cont_capacity,
                (size_t)f->value_capacity*sizeof(rb_value)+(size_t)f->frame_capacity*sizeof(rb_frame)+(size_t)f->cont_capacity*sizeof(rb_cont));
        }
    }
    printf("graph phase=%s object_headers=%zu fibers=%zu enumerators=%zu envs=%zu upvalues=%zu bindings=%zu procs=%zu root_slots=%u/%u symbols=%u/%u\n",
        phase,headers,count[RB_T_FIBER],count[RB_T_ENUMERATOR],count[RB_T_ENV],count[RB_T_UPVALUE],count[RB_T_BINDING],count[RB_T_PROC],
        s->root_count,s->root_capacity,s->symbol_count,s->symbol_capacity);
#ifdef RB_TAG_MASK
    {
        uint32_t i,live=0,owners=0;
        for (i=0;i<s->value_count;++i) if (s->value_slots[i].object) ++live;
        for (unsigned gen=0;gen<2;++gen) for (h=heads[gen];h;h=h->alloc_next) if (h->value_token) ++owners;
        CHECK(live==owners);
        printf("value_slots phase=%s live=%u count=%u capacity=%u retained_bytes=%zu\n",
            phase,live,s->value_count,s->value_capacity,(size_t)s->value_capacity*sizeof(*s->value_slots));
    }
#endif
}
static const char graph_source[]=
    "def measure_depth(n,park); begin if n>0; measure_depth(n-1,park); "
    "else; if park; Fiber.yield(7); else; 7; end; end; ensure 0; end; end; "
    "class MeasureStream; def descend(n,&b); begin if n>0; descend(n-1,&b); else; yield(11); end; ensure 0; end; end; "
    "def each(); descend(64) {|x| yield(x)}; 19; end; end; "
    "measure_depth(64,false); reader=nil; f=Fiber.new {x=7; reader=proc {x}; measure_depth(64,true)}; "
    "e=MeasureStream.new.to_enum; binding";
static void memory_run(int private_heap) {
    tracker t; rb_config config={allocate,&t,32u*1024u*1024u}; rb_state *s; rb_handle_scope scope; rb_handle graph;
    printf("allocator_context_bytes=%zu\n",sizeof(t));
    allocator_check(private_heap); tracker_open(&t,private_heap); t.walk_each=private_heap;
    CHECK(rb_open(&config,&s)==RB_OK); snapshot(s,&t,"boot_published");
    settle(s,&t); snapshot(s,&t,"boot_collected");
    CHECK(rb_scope_open(s,&scope)==RB_OK); graph=eval(&scope,graph_source,NULL);
    settle(s,&t); snapshot(s,&t,"created_main_grown");
    run_text(s,graph,"f.resume+e.peek",18); settle(s,&t); snapshot(s,&t,"suspended");
    run_text(s,graph,"f.resume; e.next; begin e.next; rescue StopIteration=>stop; stop.result; end",19);
    settle(s,&t); snapshot(s,&t,"completed");
    run_text(s,graph,"reader=nil; f=Fiber.new {x=7; reader=proc {x}; measure_depth(64,true)}; e.rewind; f.resume+e.peek",18);
    settle(s,&t); snapshot(s,&t,"parked_again");
    run_text(s,graph,"f=nil; e.rewind; reader.call",7); settle(s,&t); snapshot(s,&t,"closure_retains_fiber");
    run_text(s,graph,"reader=nil; e=nil; stop=nil; 0",0); settle(s,&t); snapshot(s,&t,"dropped");
    CHECK(rb_scope_close(&scope)==RB_OK); settle(s,&t); snapshot(s,&t,"scope_closed");
    rb_close(s);
    if (private_heap) { heap_totals heap=heap_usage(&t); printf("heap_after_rb_close committed=%zu reserved=%zu\n",heap.committed,heap.reserved); }
    tracker_close(&t); puts("release requested=0 usable=0 live_blocks=0 allocator_destroyed=1");
}

static rb_status bridge(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                        const rb_handle *args, rb_handle *out, void *context) {
    (void)receiver; (void)context; CHECK(argc==1);
    return rb_eval(scope,"n=n+1",5,&args[0],out);
}
static void startup(void) {
    unsigned i; rb_state *s; uint64_t start,end;
    batches.count=batches.dropped=0;
    for (i=0;i<102;++i) {
        start=clock_ticks(); CHECK(rb_open(NULL,&s)==RB_OK); end=clock_ticks();
        if (!i) printf("startup_first_in_process_us=%.3f requested=%" PRIu64 "\n",(end-start)*1e6/frequency,s->gc.allocated_bytes);
        else sample(&batches,end-start);
        rb_close(s);
    }
    distribution("rb_open_warm_101",&batches);
}
static void process_startup(const char *path) {
#ifdef _WIN32
    SECURITY_ATTRIBUTES security={sizeof(security),NULL,TRUE}; STARTUPINFOA info;
    HANDLE sink; char command[32768]; unsigned i; uint64_t start; int n;
    CHECK(!strchr(path,'"')); clock_init(); batches.count=batches.dropped=0;
    sink=CreateFileA("NUL",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&security,OPEN_EXISTING,0,NULL);
    CHECK(sink!=INVALID_HANDLE_VALUE); memset(&info,0,sizeof(info)); info.cb=sizeof(info);
    info.dwFlags=STARTF_USESTDHANDLES; info.hStdInput=info.hStdOutput=info.hStdError=sink;
    for (i=0;i<31;++i) {
        PROCESS_INFORMATION child; DWORD code;
        n=snprintf(command,sizeof(command),"\"%s\" --stats",path); CHECK(n>0 && (size_t)n<sizeof(command));
        start=clock_ticks(); CHECK(CreateProcessA(path,command,NULL,NULL,TRUE,0,NULL,NULL,&info,&child));
        CHECK(WaitForSingleObject(child.hProcess,INFINITE)==WAIT_OBJECT_0);
        sample(&batches,clock_ticks()-start); CHECK(GetExitCodeProcess(child.hProcess,&code) && code==0);
        CHECK(CloseHandle(child.hThread)); CHECK(CloseHandle(child.hProcess));
    }
    CHECK(CloseHandle(sink)); printf("process_command=\"%s\" --stats stdout_stderr=NUL\n",path);
    distribution("process_create_to_exit_31",&batches);
#else
    (void)path; fputs("process-startup currently requires Windows\n",stderr); exit(2);
#endif
}
static void workload(const char *name, const char *source, int64_t expected) {
    rb_state *s; rb_handle_scope scope,iteration; rb_handle proc,out;
    uint64_t start,collections,units,instructions; size_t before; unsigned i,j;
    rb_gc_metrics metrics;
    CHECK(rb_open(NULL,&s)==RB_OK); CHECK(rb_define_native(s,"measure_bridge",bridge,NULL)==RB_OK);
    CHECK(rb_scope_open(s,&scope)==RB_OK); proc=eval(&scope,source,NULL); settle(s,NULL);
    collections=s->collections; metrics=s->gc.metrics; units=metrics.units; instructions=s->instructions; before=(size_t)s->gc.allocated_bytes;
    lookup_reset();
    reset_observation(); batches.count=batches.dropped=0; observe(1);
    for (i=0;i<41;++i) {
        start=clock_ticks();
        for (j=0;j<8;++j) {
            CHECK(rb_scope_open(s,&iteration)==RB_OK);
            CHECK(rb_call(&iteration,proc,"call",0,NULL,&out)==RB_OK); number(&iteration,out,expected);
            CHECK(rb_scope_close(&iteration)==RB_OK);
        }
        sample(&batches,clock_ticks()-start);
    }
    observe(0);
    printf("workload name=%s invocations=328 collections=%" PRIu64 " units=%" PRIu64 " instructions=%" PRIu64
        " requested_before=%zu requested_end=%" PRIu64 " requested_peak=%zu unfinished_phase=%u\n",name,s->collections-collections,
        s->gc.metrics.units-units,s->instructions-instructions,before,s->gc.allocated_bytes,s->peak_bytes,s->gc.phase);
    lookup_report();
    printf("gc_work roots=%" PRIu64 " edges=%" PRIu64 " sweep=%" PRIu64 " recovery=%" PRIu64 " transitions=%" PRIu64 "\n",
        s->gc.metrics.roots-metrics.roots,s->gc.metrics.edges-metrics.edges,s->gc.metrics.sweep-metrics.sweep,
        s->gc.metrics.recovery-metrics.recovery,s->gc.metrics.transitions-metrics.transitions);
    CHECK(s->collections>collections); distribution("batch_8_calls",&batches);
#ifdef RB_MEASURE_GC
    CHECK(cycles.count==s->collections-collections);
#endif
    distribution("active_gc_step",&pauses); distribution("idle_gc_poll",&idle_polls); distribution("completed_cycle_wall",&cycles);
    CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s);
}
static void full_collections(void) {
    rb_state *s; rb_handle_scope scope,dead; rb_handle graph; rb_array *array;
    uint64_t start,units; unsigned i,j; size_t before,after,live;
#ifdef RB_TAG_MASK
    uint32_t initial_capacity;
#endif
    CHECK(rb_open(NULL,&s)==RB_OK); CHECK(rb_scope_open(s,&scope)==RB_OK);
    graph=eval(&scope,graph_source,NULL); run_text(s,graph,"f.resume+e.peek",18); settle(s,NULL);
    live=(size_t)s->gc.allocated_bytes; units=s->gc.metrics.units;
#ifdef RB_TAG_MASK
    initial_capacity=s->value_capacity;
#endif
    reset_observation(); full_pauses.count=full_pauses.dropped=0;
    before=after=0;
    for (i=0;i<41;++i) {
        rb_handle root;
        CHECK(rb_scope_open(s,&dead)==RB_OK);
        array=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*array),RB_CORE_ARRAY); CHECK(array);
        CHECK(rb_handle_push(&dead,rb_heap_value(array),&root)==RB_OK);
        array->items=rb_mem(s,NULL,0,2048*sizeof(*array->items)); CHECK(array->items); array->capacity=2048;
        for (j=0;j<2048;++j) {
            rb_value text=rb_string_new(s,"collector garbage",17); CHECK(text!=RB_UNDEF);
            rb_gc_store(s,&array->h,&array->items[j],text); ++array->length;
        }
        CHECK(rb_scope_close(&dead)==RB_OK); CHECK(s->gc.phase==RB_GC_IDLE);
        before=(size_t)s->gc.allocated_bytes; observe(1); start=clock_ticks(); rb_collect(s);
        sample(&full_pauses,clock_ticks()-start); observe(0);
        after=(size_t)s->gc.allocated_bytes; CHECK(before>after);
#ifdef RB_TAG_MASK
        CHECK(after==live+(size_t)(s->value_capacity-initial_capacity)*sizeof(*s->value_slots));
#else
        CHECK(after==live);
#endif
    }
    printf("forced_gc retained_requested=%zu before_last=%zu after_last=%zu units=%" PRIu64 " cycles=41 garbage_strings_per_cycle=2048\n",
        live,before,after,s->gc.metrics.units-units);
    printf("forced_gc_retained_capacity_delta=%zu\n",after-live);
    distribution("whole_rb_collect",&full_pauses); distribution("forced_1024_step",&forced_steps);
    run_text(s,graph,"f.resume; reader.call",7); /* The original parked graph remains usable. */
    CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s);
}
static const char *prelude_workload=
    "xs=[1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16]; "
    "proc {a=xs.find {|x| x==16}; b=xs.detect(->(){26}) {|x| x>20}; a+b}";
static const char *integer48_workload=
    "xs=[1,2,3,4,5,6,7,8]; proc {a=[]; xs.each {|x| a.push(140737488355328+x)}; a[7]-140737488355328}";
static const char *float_identity_workload=
    "proc {a=[0.0,-0.0,1.5,1.0e300,1.0e-300]; b=[]; a.each {|x| b.push(x+x)}; b.size}";
static void workload_allocations(const char *name, const char *source, int64_t expected) {
    tracker t={0}; rb_config config={0}; rb_state *s; rb_handle_scope scope,iteration;
    rb_handle proc,out; size_t calls,resizes,bytes; unsigned i;
    config.allocator=allocate; config.context=&t;
    CHECK(rb_open(&config,&s)==RB_OK); CHECK(rb_scope_open(s,&scope)==RB_OK);
    proc=eval(&scope,source,NULL); settle(s,&t);
    calls=t.allocations; resizes=t.resizes; bytes=t.requested;
    for (i=0;i<328;++i) {
        CHECK(rb_scope_open(s,&iteration)==RB_OK);
        CHECK(rb_call(&iteration,proc,"call",0,NULL,&out)==RB_OK); number(&iteration,out,expected);
        CHECK(rb_scope_close(&iteration)==RB_OK);
    }
    settle(s,&t);
    printf("allocation_workload=%s invocations=328 positive_calls=%zu resizes=%zu retained_before=%zu retained_after=%zu requested_peak=%zu\n",
        name,t.allocations-calls,t.resizes-resizes,bytes,t.requested,t.peak_requested);
    CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s); CHECK(!t.requested && !t.blocks);
}
static void ancestry_run(void) {
    rb_state *s; rb_handle_scope scope,iteration; rb_handle host,module,out; char source[8192];
    size_t used; unsigned i; uint64_t start; int n;
    CHECK(rb_open(NULL,&s)==RB_OK); CHECK(rb_scope_open(s,&scope)==RB_OK);
    used=(size_t)snprintf(source,sizeof(source),"module MeasureWide; def value(); 1; end; end; ");
    for (i=0;i<64;++i) {
        n=snprintf(source+used,sizeof(source)-used,"class MeasureHost%u; include(MeasureWide); end; ",i);
        CHECK(n>0 && (size_t)n<sizeof(source)-used); used+=(size_t)n;
    }
    CHECK(snprintf(source+used,sizeof(source)-used,"MeasureWide")>0);
    host=eval(&scope,source,NULL); settle(s,NULL); batches.count=batches.dropped=0;
    for (i=0;i<41;++i) {
        CHECK(rb_scope_open(s,&iteration)==RB_OK);
        n=snprintf(source,sizeof(source),"module MeasurePrefix%u; def value(); super+1; end; end; MeasurePrefix%u",i,i);
        CHECK(n>0 && (size_t)n<sizeof(source)); module=eval(&iteration,source,NULL);
        start=clock_ticks(); CHECK(rb_call(&iteration,host,"prepend",1,&module,&out)==RB_OK);
        sample(&batches,clock_ticks()-start);
        number(&iteration,eval(&iteration,"MeasureHost0.new.value",NULL),i+2);
        number(&iteration,eval(&iteration,"MeasureHost63.new.value",NULL),i+2);
        CHECK(rb_scope_close(&iteration)==RB_OK);
    }
    printf("ancestry hosts=64 successive_prefixes=41 requested_end=%" PRIu64 " requested_peak=%zu\n",s->gc.allocated_bytes,s->peak_bytes);
    distribution("whole_prepend_64_hosts",&batches);
    CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s);
}
static void timing_run(void) {
    unsigned i; uint64_t start; clock_init(); batches.count=batches.dropped=0;
    /* Pre-touch observer pages outside measurement, in both control and timed builds. */
    memset(&pauses,0,sizeof(pauses)); memset(&idle_polls,0,sizeof(idle_polls)); memset(&cycles,0,sizeof(cycles));
    memset(&forced_steps,0,sizeof(forced_steps)); memset(&batches,0,sizeof(batches)); memset(&full_pauses,0,sizeof(full_pauses));
    for (i=0;i<10001;++i) { start=clock_ticks(); sample(&batches,clock_ticks()-start); }
    printf("clock_frequency=%.0f timer_storage_bytes=%zu\n",frequency,
        sizeof(pauses)+sizeof(idle_polls)+sizeof(cycles)+sizeof(forced_steps)+sizeof(batches)+sizeof(full_pauses));
    distribution("clock_pair",&batches); startup();
    workload("containers",
        "xs=[1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32]; "
        "proc {a=[]; h={}; xs.each {|x| h[x]=('head'+'tail'); a.push([x,h[x]])}; h.rehash; a.length+h.size}",64);
    workload("numeric",
        "proc {n=18446744073709551615; [1,2,3,4,5,6,7,8].each {|x| n=n*n}; n.divmod(97)[1]}",61);
    workload("integer48_boundary",integer48_workload,8);
    workload("float_identity_mix",float_identity_workload,5);
    workload("binding_fiber_enumerator_native",
        "proc {n=0; done=0; b=binding; f=Fiber.new {begin [1,2,3].each {|x| n=n+x; Fiber.yield(n)}; "
        "ensure done=1; end}; e=[4,5,6].each; f.resume; measure_bridge(b); e.next; f.resume; e.next; f.resume; f.resume; n+done}",8);
    workload("keywords_forwarding",
        "class MeasureBase; def f(a:,**r); a+r[:b]; end; end; class MeasureChild<MeasureBase; def f(a:40,**r); super; end; end; "
        "class MeasureEntry; def each(a:,**r); yield(a:a,**r); end; end; def measure_forward(...); MeasureChild.new.f(...); end; "
        "proc {e=MeasureEntry.new.to_enum(:each,a:40,b:2); keys=e.next; f=Fiber.new {|**r| measure_forward(**r)}; "
        "f.resume(**keys)+measure_forward(b:2)}",84);
    workload("prelude_find",prelude_workload,42);
    workload("method_mutation_missing",
        "class MeasureLookup; def value(); 42; end; def method_missing(name,x:,**r); yield(x+r[:k]); end; end; "
        "proc {MeasureLookup.alias_method(:saved,:value); MeasureLookup.remove_method(:saved); "
        "MeasureLookup.alias_method(:saved,:value); MeasureLookup.undef_method(:saved); "
        "MeasureLookup.new.lost(x:40,k:2){|x| x}}",42);
    ancestry_run(); full_collections(); puts("measurement_checks=passed");
}
#ifdef RB_CALL_CACHE_SIZE
static void guard_costs(void) {
    static const char *const names[]={"guard_warm_lookup_4096","guard_uncached_lookup_4096",
        "guard_epoch_invalidate_4096","guard_clear_4096","guard_wrap_4096"};
    rb_state *s; rb_request q={0}; rb_class *klass; rb_method *entry,*body=NULL; rb_ancestor *origin;
    unsigned kind,round,i; uint64_t started;
    CHECK(rb_open(NULL,&s)==RB_OK); clock_init();
    klass=(rb_class *)rb_header_of(s->core[RB_CORE_INTEGER]);
    q.selector=rb_intern(s,"+",1); CHECK(q.selector!=RB_UNDEF); q.receiver=rb_fixnum(1);
    settle(s,NULL);
    printf("guard_costs capacity=%u entry_bytes=%zu state_bytes=%zu operations_per_batch=4096\n",
        (unsigned)RB_CALL_CACHE_SIZE,sizeof(rb_call_cache),sizeof(rb_state));
    for (kind=0;kind<5;++kind) {
        batches.count=batches.dropped=0;
        for (round=0;round<41;++round) {
            CHECK(rb_call_lookup(s,klass,&q,&entry,&origin)); started=clock_ticks();
            for (i=0;i<4096;++i) {
                if (kind==0) body=rb_call_lookup(s,klass,&q,&entry,&origin);
                else if (kind==1) { origin=klass->lookup_head; entry=rb_lookup_chain(&origin,q.selector); body=rb_method_body(entry,&origin); }
                else if (kind==2) rb_lookup_changed(s);
                else if (kind==3) rb_call_cache_clear(s);
                else { s->lookup_epoch=UINT64_MAX; rb_lookup_changed(s); }
            }
            sample(&batches,clock_ticks()-started);
            if (kind<2) CHECK(body && body->builtin_id==B_ADD);
        }
        distribution(names[kind],&batches);
    }
    rb_close(s); puts("guard_cost_checks=passed");
}
#endif
static void fast_run(void) {
    clock_init(); memset(&pauses,0,sizeof(pauses)); memset(&idle_polls,0,sizeof(idle_polls));
    memset(&cycles,0,sizeof(cycles)); memset(&forced_steps,0,sizeof(forced_steps));
    memset(&batches,0,sizeof(batches)); memset(&full_pauses,0,sizeof(full_pauses));
    workload("fast_fixnum_hits","xs=[1,2,3,4,5,6,7,8]; proc {n=0; xs.each {|x| n=n+x; n=n-1; if n>=0; n; end}; n}",28);
    workload("fast_float_rhs_misses","xs=[1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0]; proc {n=0.0; xs.each {|x| n=1+x}; n.to_i}",9);
    workload("fast_overflow_misses","xs=[1,2,3,4,5,6,7,8]; proc {n=0; xs.each {|x| n=(4611686018427387903+x)-4611686018427387903}; n}",8);
    puts("measurement_checks=passed");
}
static void pressure_run(void) {
    rb_state *s; rb_handle_scope scope; rb_handle keep; rb_array *ring; char text[4096];
    unsigned i,j,polls=0,recoveries=0,next_recovery=2048; uint64_t start,cycles_before,last_cycle,longest=0,gap=0;
    size_t baseline,peak=0;
#ifdef RB_TAG_MASK
    uint32_t initial_capacity;
#endif
    clock_init(); memset(text,'p',sizeof(text)); CHECK(rb_open(NULL,&s)==RB_OK); CHECK(rb_scope_open(s,&scope)==RB_OK);
    ring=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*ring),RB_CORE_ARRAY); CHECK(ring);
    CHECK(rb_handle_push(&scope,rb_heap_value(ring),&keep)==RB_OK);
    ring->items=rb_mem(s,NULL,0,512*sizeof(*ring->items)); CHECK(ring->items);
    ring->length=ring->capacity=512; for (j=0;j<512;++j) ring->items[j]=RB_NIL;
    settle(s,NULL); baseline=(size_t)s->gc.allocated_bytes; cycles_before=last_cycle=s->collections;
#ifdef RB_TAG_MASK
    initial_capacity=s->value_capacity;
#endif
    memset(&s->gc.metrics,0,sizeof(s->gc.metrics)); reset_observation(); batches.count=batches.dropped=0;
    observe(1);
    for (i=0;i<65536;++i) {
        rb_value value=rb_string_new(s,text,i%32 ? 32 : sizeof(text)); CHECK(value!=RB_UNDEF);
        rb_gc_store(s,&ring->h,&ring->items[i%512],value);
        /* Deliver each injection at a marking opportunity, not at a single
         * iteration which may consistently coincide with idle or sweep. */
        if (i>=next_recovery && rb_gc_marking(s)) { s->gc.overflow=1; ++recoveries; next_recovery+=4096; }
        start=clock_ticks(); rb_gc_poll(s); sample(&batches,clock_ticks()-start); ++polls; ++gap;
        if (s->collections!=last_cycle) { if (gap>longest) longest=gap; gap=0; last_cycle=s->collections; }
        if (s->gc.allocated_bytes>peak) peak=(size_t)s->gc.allocated_bytes;
        CHECK(gap<8192 && peak<baseline+2u*1024u*1024u);
    }
    while (s->gc.phase!=RB_GC_IDLE) { CHECK(++polls<100000); rb_gc_poll(s); }
    observe(0);
    for (j=0;j<512;++j) {
        rb_string *value=(rb_string *)rb_header_of(ring->items[j]);
        CHECK(value->h.type==RB_T_STRING && value->bytes[0]=='p');
        rb_gc_store(s,&ring->h,&ring->items[j],RB_NIL);
    }
    printf("pressure replacements=65536 polls=%u cycles=%" PRIu64 " recovery_injections=%u recovery_units=%" PRIu64
        " longest_poll_gap=%" PRIu64 " baseline=%zu peak=%zu max_step=%u\n",polls,s->collections-cycles_before,
        recoveries,s->gc.metrics.recovery,longest,baseline,peak,s->gc.metrics.max_step);
    distribution("whole_gc_poll",&batches); distribution("active_gc_step",&pauses);
    CHECK(recoveries==16 && s->gc.metrics.recovery && s->collections>cycles_before && s->gc.metrics.max_step<=256);
    distribution("completed_cycle_wall",&cycles);
    settle(s,NULL);
#ifdef RB_TAG_MASK
    CHECK(s->gc.allocated_bytes==baseline+(size_t)(s->value_capacity-initial_capacity)*sizeof(*s->value_slots));
    printf("pressure_retained_slots=%zu requested_after_release=%" PRIu64 "\n",
        (size_t)(s->value_capacity-initial_capacity)*sizeof(*s->value_slots),s->gc.allocated_bytes);
#else
    CHECK(s->gc.allocated_bytes==baseline);
#endif
    CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s); puts("pressure_checks=passed");
}
#include "frontend.h"
int main(int argc, char **argv) {
    if (argc==2 && !strcmp(argv[1],"fast")) { fast_run(); return 0; }
#ifdef RB_CALL_CACHE_SIZE
    if (argc==2 && !strcmp(argv[1],"guard-costs")) { guard_costs(); return 0; }
#endif
    int memory=argc==3 && !strcmp(argv[1],"memory"), timing=argc==2 && !strcmp(argv[1],"timing");
    int process=argc==3 && !strcmp(argv[1],"process-startup");
    int allocations=argc==2 && !strcmp(argv[1],"allocations");
    int pressure=argc==2 && !strcmp(argv[1],"pressure");
    int frontend=argc>=3 && !strcmp(argv[1],"frontend");
    if ((!memory && !timing && !process && !allocations && !pressure && !frontend) ||
        ((memory || frontend) && strcmp(argv[2],"crt") && strcmp(argv[2],"winheap"))) {
        fputs("usage: ruby-measure memory crt|winheap | frontend crt|winheap [source.rb ...] | timing | allocations | pressure | process-startup CLI-path\n",stderr); return 2;
    }
#ifndef _WIN32
    if ((memory || frontend) && !strcmp(argv[2],"winheap")) {
        fputs("winheap requires Windows; use crt on this platform\n",stderr); return 2;
    }
#endif
#ifdef RB_MEASURE_GC
    puts("gc_observer=enabled");
#else
    puts("gc_observer=disabled");
#endif
#ifdef __VERSION__
    printf("compiler=%s\n",__VERSION__);
#endif
    if (frontend) frontend_run(!strcmp(argv[2],"winheap"),argc-3,argv+3);
    else if (memory) {
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__linux__)
        puts("usable_capacity=unavailable_requested_fallback");
#endif
        printf("profile=%s boot_heap_walk=%s runtime_heap_walk=%s\n",argv[2],
            !strcmp(argv[2],"winheap") ? "every_allocation_and_free" : "unavailable",
            !strcmp(argv[2],"winheap") ? "every_allocation_and_free_including_resize_overlap" : "unavailable");
        memory_run(!strcmp(argv[2],"winheap"));
    } else if (pressure) pressure_run();
    else if (allocations) {
        workload_allocations("prelude_find",prelude_workload,42);
        workload_allocations("integer48_boundary",integer48_workload,8);
        workload_allocations("float_identity_mix",float_identity_workload,5);
    }
    else if (process) process_startup(argv[2]);
    else { puts("profile=default_allocator_no_heap_walk"); timing_run(); }
    return 0;
}
