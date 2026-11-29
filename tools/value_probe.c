/* Representation-independent edge/identity checks plus candidate slot checks. */
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "../src/rb_internal.h"
#include <stdio.h>
#include <inttypes.h>
#define V(c) do { if (!(c)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "test_align.h"
typedef union allocation { rb_test_alignment align; size_t bytes; } allocation;
typedef struct tracker { size_t live, peak, calls; } tracker;
static void *allocate(void *context, void *old, size_t before, size_t after) {
    tracker *t=context; allocation *a=old ? (allocation *)old-1 : NULL,*b;
    V(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->live-=before; free(a); } return NULL; }
    b=malloc(sizeof(*b)+after); V(b); b->bytes=after; ++t->calls;
    if (a) { memcpy(b+1,old,before<after ? before : after); free(a); }
    t->live=t->live-before+after; if (t->live>t->peak) t->peak=t->live;
    return b+1;
}
static rb_handle root(rb_handle_scope *scope, rb_value v) {
    rb_handle h; V(v!=RB_UNDEF && rb_handle_push(scope,v,&h)==RB_OK); return h;
}
static rb_value value(rb_handle_scope *scope, rb_handle h) {
    rb_value v; V(rb_handle_get(scope,h,&v)==RB_OK); return v;
}
static rb_handle call(rb_handle_scope *scope, rb_handle h, const char *name, uint32_t argc, rb_handle *args) {
    rb_handle out; V(rb_call(scope,h,name,argc,args,&out)==RB_OK); return out;
}
static void identity(rb_handle_scope *scope, rb_handle a, rb_handle b, int same) {
    rb_handle hash,args[2],out;
    /* The admitted API exposes identity Hashes; equal? remains staged. */
    V(rb_eval(scope,"{}.compare_by_identity",22,NULL,&hash)==RB_OK);
    args[0]=a; args[1]=root(scope,rb_fixnum(42)); (void)call(scope,hash,"[]=",2,args);
    (void)call(scope,hash,"rehash",0,NULL); out=call(scope,hash,"[]",1,&b);
    V(value(scope,out)==(same ? rb_fixnum(42) : RB_NIL));
}
static void floats(rb_state *s) {
    uint32_t sign,e,f; uint64_t total=0;
    for (sign=0;sign<2;++sign) for (e=0;e<2048;++e) for (f=0;f<18;++f) {
        uint64_t fraction=f==16 ? 1 : f==17 ? RB_FRACTION : (uint64_t)f<<48;
        uint64_t bits=((uint64_t)sign<<63)|((uint64_t)e<<52)|fraction,got;
        rb_handle_scope scope; rb_handle h; double out;
        V(rb_scope_open(s,&scope)==RB_OK); h=root(&scope,rb_float_new(s,bits));
        V(rb_float_bits(value(&scope,h),&got) && got==bits);
        V(rb_get_float(&scope,h,&out)==RB_OK); memcpy(&got,&out,8); V(got==bits);
        V(rb_scope_close(&scope)==RB_OK); if (!(++total%256)) rb_collect(s);
    }
    {
        static const uint64_t cases[]={0,RB_SIGN,1,UINT64_C(0x3000000000000000),UINT64_C(0x3000000000000001),
            UINT64_C(0xb000000000000000),UINT64_C(0x3ff8000000000000),UINT64_C(0x4fffffffffffffff),
            UINT64_C(0x5000000000000000),UINT64_C(0x7ff0000000000000),UINT64_C(0xfff0000000000000),
            UINT64_C(0x7ff9000000000042),UINT64_C(0xfffa000000000042)};
        size_t i;
        for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
            rb_handle_scope scope; rb_handle a,b; uint64_t bits=cases[i];
            int same=!bits || (bits!=UINT64_C(0x3000000000000000) && ((bits>>52)&0x7ffu)>=0x300 && ((bits>>52)&0x7ffu)<=0x4ff);
            V(rb_scope_open(s,&scope)==RB_OK); a=root(&scope,rb_float_new(s,bits)); b=root(&scope,rb_float_new(s,bits));
            rb_collect(s); identity(&scope,a,b,same); V(rb_scope_close(&scope)==RB_OK);
        }
    }
    printf("binary64_roundtrips=%" PRIu64 " float_identity_cases=13 passed\n",total);
}
static void integers(rb_state *s) {
    static const int64_t cases[]={INT64_MIN,-INT64_C(4611686018427387905),-INT64_C(4611686018427387904),
        -INT64_C(140737488355329),-INT64_C(140737488355328),-INT64_C(140737488355327),-1,0,1,
        INT64_C(140737488355326),INT64_C(140737488355327),INT64_C(140737488355328),INT64_C(140737488355329),
        INT64_C(4611686018427387903),INT64_C(4611686018427387904),INT64_MAX};
    size_t i;
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        rb_handle_scope scope; rb_handle a,b,out,one; int64_t n=cases[i],got;
        uint64_t magnitude=n<0 ? (uint64_t)(-(n+1))+1 : (uint64_t)n;
        V(rb_scope_open(s,&scope)==RB_OK); a=root(&scope,rb_integer_literal(s,magnitude,n<0));
        b=root(&scope,rb_integer_literal(s,magnitude,n<0)); rb_collect(s);
        V(rb_get_integer(&scope,a,&got)==RB_OK && got==n);
        identity(&scope,a,b,n>=-INT64_C(4611686018427387904) && n<=INT64_C(4611686018427387903));
        one=root(&scope,rb_fixnum(1)); out=call(&scope,a,"+",1,&one); out=call(&scope,out,"-",1,&one);
        V(rb_get_integer(&scope,out,&got)==RB_OK && got==n);
        V(rb_scope_close(&scope)==RB_OK);
    }
    puts("integer_identity_promotion_cases=16 passed");
}
static void symbols(rb_state *s) {
    rb_handle_scope scope; rb_value v,stale; rb_handle h; uint32_t index;
    rb_collect(s); V(rb_scope_open(s,&scope)==RB_OK);
    v=rb_intern(s,"g3-generation-escape",20); V(v!=RB_UNDEF); index=rb_symbol_index(v);
    s->symbols[index].generation=0x10000u; v=rb_symbol(index,0x10000u); h=root(&scope,v);
    V(rb_intern(s,"g3-generation-escape",20)==v); rb_collect(s);
    V(rb_symbol_index(value(&scope,h))==index && rb_symbol_generation(v)==0x10000u);
    stale=v; V(rb_scope_close(&scope)==RB_OK); rb_collect(s); rb_collect(s);
    V(!s->symbols[index].name && s->symbols[index].generation==0x10001u);
    V(rb_scope_open(s,&scope)==RB_OK); v=rb_intern(s,"g3-generation-reuse",19); h=root(&scope,v);
    V(v!=stale); rb_gc_shade_value(s,stale); rb_collect(s); V(rb_is_symbol(value(&scope,h)));
    V(rb_scope_close(&scope)==RB_OK); rb_collect(s);
    puts("symbol_wide_generation_revival_stale_reuse=passed");
}
#ifdef RB_TAG_MASK
static void slots(rb_state *s) {
    rb_header *object; uint32_t index; rb_value stale,fresh; rb_handle_scope scope;
    rb_collect(s); object=rb_object_new(s,RB_T_OBJECT,sizeof(*object),RB_CORE_OBJECT); V(object);
    index=(uint32_t)object->value_token; stale=rb_heap_value(object);
    rb_collect(s); V(!rb_heap_in(s,stale));
    object=rb_object_new(s,RB_T_OBJECT,sizeof(*object),RB_CORE_OBJECT); V(object);
    fresh=rb_heap_value(object); V(fresh!=stale && rb_heap_in(s,fresh)==object);
    V(rb_scope_open(s,&scope)==RB_OK); (void)root(&scope,fresh); rb_collect(s); V(rb_heap_in(s,fresh)==object);
    V(rb_scope_close(&scope)==RB_OK); rb_collect(s);
    object=rb_object_new(s,RB_T_OBJECT,sizeof(*object),RB_CORE_OBJECT); V(object);
    index=(uint32_t)object->value_token; s->value_slots[index].generation=0xffffu;
    object->value_token=(UINT64_C(0xffff)<<32)|index; stale=rb_heap_value(object); rb_collect(s);
    V(!rb_heap_in(s,stale));
    object=rb_object_new(s,RB_T_OBJECT,sizeof(*object),RB_CORE_OBJECT); V(object);
    V((uint32_t)object->value_token!=index);
    {
        static const uint64_t patterns[]={UINT64_C(0x0001800000000040),UINT64_C(0x123456789abc0040),UINT64_C(0xffff800000000040)};
        rb_state fake={0}; rb_value_slot slot={0}; size_t i;
        fake.value_slots=&slot; fake.value_count=1; slot.generation=1;
        for (i=0;i<sizeof(patterns)/sizeof(*patterns);++i) {
            slot.object=(rb_header *)(uintptr_t)patterns[i];
            V((uintptr_t)rb_heap_in(&fake,RB_HEAP_TAG|(UINT64_C(1)<<32))==patterns[i]);
        }
    }
    puts("slot_stale_reuse_retirement_full_pointer_bits=passed (synthetic high pointers, no dereference)");
}
#endif
int main(void) {
    tracker t={0}; rb_config config={allocate,&t,0}; rb_state *s;
    V(rb_open(&config,&s)==RB_OK); printf("boot_requested=%zu\n",t.live);
    floats(s); integers(s); symbols(s);
#ifdef RB_TAG_MASK
    slots(s); printf("slots count=%u capacity=%u bytes=%zu\n",s->value_count,s->value_capacity,(size_t)s->value_capacity*sizeof(*s->value_slots));
#endif
    rb_close(s); V(t.live==0);
    printf("all_states_released=1 positive_allocations=%zu requested_peak=%zu\n",t.calls,t.peak); return 0;
}
