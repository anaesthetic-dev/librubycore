/* Instrumented replay uses the same semantic and lifetime fixtures as tests. */
#include "../tests/lookup_test.c"
#include <inttypes.h>
static uint64_t events[RB_CACHE_EVENTS];
void rb_measure_lookup(rb_state *s, unsigned event) { (void)s; CHECK(event<RB_CACHE_EVENTS); ++events[event]; }
int main(void) {
    rb_test_lookup();
    printf("guard capacity=%u entry_bytes=%zu state_bytes=%zu hits=%" PRIu64 " misses=%" PRIu64
        " bypass=%" PRIu64 " collisions=%" PRIu64 " invalidations=%" PRIu64 " clears=%" PRIu64 " wraps=%" PRIu64 "\n",
        (unsigned)RB_CALL_CACHE_SIZE,sizeof(rb_call_cache),sizeof(rb_state),events[RB_CACHE_HIT],events[RB_CACHE_MISS],
        events[RB_CACHE_BYPASS],events[RB_CACHE_COLLISION],events[RB_CACHE_INVALIDATE],events[RB_CACHE_CLEAR],events[RB_CACHE_WRAP]);
#if RB_CALL_CACHE_SIZE
    CHECK(events[RB_CACHE_HIT]>1024 && events[RB_CACHE_COLLISION] && events[RB_CACHE_MISS]);
#else
    CHECK(!events[RB_CACHE_HIT] && !events[RB_CACHE_MISS]);
#endif
    CHECK(events[RB_CACHE_BYPASS] && events[RB_CACHE_WRAP] && events[RB_CACHE_CLEAR]);
    printf("fast enabled=%u hits=%" PRIu64 " guard_misses=%" PRIu64 "\n",(unsigned)RB_FAST_FIXNUM,events[RB_FAST_HIT],events[RB_FAST_MISS]);
    CHECK(RB_FAST_FIXNUM ? events[RB_FAST_HIT] && events[RB_FAST_MISS] : !events[RB_FAST_HIT]);
    puts("guard_probe_checks=passed"); return 0;
}
