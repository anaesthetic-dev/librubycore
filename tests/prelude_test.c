#include "../src/rb_internal.h"
#include <stdio.h>

extern const unsigned char rb_test_image[];
extern const size_t rb_test_image_size;

#define PF_CHECK(c) do { if (!(c)) { fprintf(stderr,"%s:%d: prelude: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union pf_header { rb_test_alignment align; size_t bytes; } pf_header;
typedef struct pf_tracker { size_t bytes,calls,deny; int transient; } pf_tracker;
static void *pf_alloc(void *ctx, void *old, size_t before, size_t after) {
    pf_tracker *t=ctx; pf_header *a=old ? (pf_header *)old-1 : NULL,*b;
    PF_CHECK(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    ++t->calls;
    if (t->deny && t->calls>=t->deny) { if (t->transient) t->deny=0; return NULL; }
    b=malloc(sizeof(*b)+after); PF_CHECK(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *pf_open(pf_tracker *t, rb_handle_scope *scope) {
    rb_config config={pf_alloc,t,8u*1024u*1024u}; rb_state *s;
    PF_CHECK(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS;
    PF_CHECK(rb_scope_open(s,scope)==RB_OK); return s;
}
static rb_value pf_value(rb_handle_scope *scope, rb_handle h) {
    rb_value v; PF_CHECK(rb_handle_get(scope,h,&v)==RB_OK); return v;
}
static rb_handle pf_eval(rb_handle_scope *scope, const char *text, const rb_handle *binding) {
    rb_handle result; rb_status status=rb_eval(scope,text,strlen(text),binding,&result);
    if (status!=RB_OK) {
        char message[256]; size_t length;
        fprintf(stderr,"prelude status %u: %s\n",(unsigned)status,text);
        if (rb_copy_string(scope,result,message,sizeof(message),&length)==RB_OK)
            fprintf(stderr,"%.*s\n",(int)length,message);
    }
    PF_CHECK(status==RB_OK); return result;
}
static void pf_true(rb_handle_scope *scope, const char *text, const rb_handle *binding) {
    if (pf_value(scope,pf_eval(scope,text,binding))!=RB_TRUE) { fprintf(stderr,"prelude false: %s\n",text); PF_CHECK(0); }
}
static void pf_close(pf_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; rb_fiber *f=s->current; size_t calls=t->calls;
    PF_CHECK(f==s->main_fiber && !f->frame_count && !f->cont_count && !f->value_count && !f->open_upvalues);
    PF_CHECK(f->transfer.kind==RB_X_NONE && f->handled_exception==RB_NIL);
    PF_CHECK(rb_scope_close(scope)==RB_OK); rb_collect(s); rb_collect(s); PF_CHECK(t->calls==calls);
    PF_CHECK(t->bytes==s->gc.allocated_bytes); rb_close(s); PF_CHECK(!t->bytes);
}
static void pf_semantics(void) {
    static const char *const cases[]={
#define PF(text) text,
#include "prelude_cases.inc"
#undef PF
    };
    unsigned i;
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        pf_tracker t={0}; rb_handle_scope scope; rb_state *s=pf_open(&t,&scope);
        rb_class *owner=(rb_class *)rb_header_of(s->core[RB_CORE_ENUMERABLE]);
        rb_method *find=rb_lookup(owner,rb_intern(s,"find",4)),*detect=rb_lookup(owner,rb_intern(s,"detect",6));
        PF_CHECK(find && detect && find!=detect && !find->code && find->builtin_id==detect->builtin_id);
        pf_true(&scope,cases[i],NULL); pf_close(&t,&scope);
    }
    {
        pf_tracker t={0}; rb_handle_scope scope; rb_state *s=pf_open(&t,&scope); rb_value v;
        rb_enumerator *e;
        v=pf_value(&scope,pf_eval(&scope,"[1].detect(nil)",NULL)); e=(rb_enumerator *)rb_header_of(v);
        PF_CHECK(e->method==rb_intern(s,"detect",6) && rb_type(e->arguments,RB_T_ARRAY));
        PF_CHECK(((rb_array *)rb_header_of(e->arguments))->length==1);
        v=pf_value(&scope,pf_eval(&scope,"[1].find",NULL)); e=(rb_enumerator *)rb_header_of(v);
        PF_CHECK(e->method==rb_intern(s,"find",4) && e->arguments==RB_NIL && e->size_proc==RB_NIL);
        v=pf_value(&scope,pf_eval(&scope,"[1].each_with_object(nil)",NULL)); e=(rb_enumerator *)rb_header_of(v);
        PF_CHECK(e->method==rb_intern(s,"each_with_object",16) && (e->flags & RB_ENUM_RECEIVER_SIZE));
        PF_CHECK(rb_type(e->arguments,RB_T_ARRAY) && ((rb_array *)rb_header_of(e->arguments))->length==1);
        PF_CHECK(((rb_array *)rb_header_of(e->arguments))->items[0]==RB_NIL);
        v=pf_value(&scope,pf_eval(&scope,"(1..3).each",NULL)); e=(rb_enumerator *)rb_header_of(v);
        PF_CHECK((e->flags & RB_ENUM_RANGE_SIZE) && e->size_proc==RB_NIL && e->arguments==RB_NIL);
        pf_true(&scope,"def __core_pack__(x); 42; end; __core_pack__(1)==42",NULL);
        pf_close(&t,&scope);
    }
    printf("prelude: %zu semantic groups, shared-body alias and private compiler boundary passed\n",sizeof(cases)/sizeof(*cases));
}
static rb_status pf_bridge(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status;
    (void)receiver; (void)ctx; PF_CHECK(argc==1);
    status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status!=RB_OK) return status;
    rb_collect(s); return rb_eval(scope,"n=n+1; n==42",strlen("n=n+1; n==42"),args,out);
}
static void pf_retained(void) {
    pf_tracker t={0}; rb_handle_scope scope; rb_state *s=pf_open(&t,&scope); rb_handle binding,park;
    PF_CHECK(rb_define_native(s,"pf_bridge",pf_bridge,NULL)==RB_OK);
    binding=pf_eval(&scope,"n=40; done=0; f=Fiber.new {begin; [1,2].find {|x| n=n+x; Fiber.yield(binding); n==42}; ensure; done=done+1; end}; binding",NULL);
    park=pf_eval(&scope,"f.resume",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"pf_bridge(binding)",&park);
    pf_true(&scope,"f.resume==1 && n==42 && done==1",&binding);
    binding=pf_eval(&scope,"class E; include(Enumerable); def each(); n=40; yield(binding); yield(42); end; end; e=E.new.detect; binding",NULL);
    park=pf_eval(&scope,"e.next",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"n==40",&park); pf_eval(&scope,"n=42",&park);
    pf_true(&scope,"e.feed(false); e.next==42",&binding);
    pf_true(&scope,"e.feed(true); begin; e.next; false; rescue StopIteration=>x; x.result==42; end",&binding);
    pf_true(&scope,"def outer(); n=41; [1].find {pf_bridge(binding); return 42}; end; outer==42",NULL);
    binding=pf_eval(&scope,"f=Fiber.new {[1,2].grep(Integer) {|n| Fiber.yield(n); n+40}}; binding",NULL);
    pf_true(&scope,"f.resume==1",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"f.resume==2",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"f.resume==[41,42]",&binding);
    binding=pf_eval(&scope,"class Sized; include(Enumerable); def size(); Fiber.yield(:size); 42; end; def each(); yield(40,2); end; end; memo=[]; e=Sized.new.each_with_object(memo); f=Fiber.new {e.size}; binding",NULL);
    pf_true(&scope,"f.resume==:size && e.next==[[40,2],[]]",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"f.resume==42 && e.rewind.next==[[40,2],[]]",&binding);
    binding=pf_eval(&scope,"h={a:41}; f=Fiber.new {h.any? {|k,v| n=v; Fiber.yield(binding); n==42}}; binding",NULL);
    park=pf_eval(&scope,"f.resume",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"begin; h[:b]=42; false; rescue RuntimeError; true; end",&binding);
    pf_true(&scope,"pf_bridge(binding)",&park);
    pf_true(&scope,"f.resume==true && (h[:b]=42)==42",&binding);
    binding=pf_eval(&scope,"e=(1..2).each; f=Fiber.new {e.each {|n| Fiber.yield(n)}}; binding",NULL);
    pf_true(&scope,"f.resume==1 && e.size==2",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"f.resume==2 && f.resume==(1..2)",&binding);
    binding=pf_eval(&scope,"class RangeStart; def <=>(x); 0; end; def respond_to?(name); Fiber.yield(:size); true; end; end; e=(RangeStart.new..RangeStart.new).each; f=Fiber.new {e.size}; binding",NULL);
    pf_true(&scope,"f.resume==:size",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"f.resume==nil",&binding);
    binding=pf_eval(&scope,"class Range; def each(); n=41; Fiber.yield(binding); yield(n); end; end; r=(1..3); f=Fiber.new {r.to_a}; binding",NULL);
    park=pf_eval(&scope,"f.resume",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"pf_bridge(binding)",&park);
    pf_true(&scope,"f.resume==[42]",&binding);
    binding=pf_eval(&scope,"class C; include(Comparable); def <=>(other); n=41; Fiber.yield(binding); n-other; end; end; f=Fiber.new {C.new==42}; binding",NULL);
    park=pf_eval(&scope,"f.resume",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"pf_bridge(binding)",&park);
    pf_true(&scope,"f.resume==true",&binding);
    binding=pf_eval(&scope,"f=Fiber.new {[41].map {|x| answer=0; 1.times {|i| Fiber.yield(i); answer=x+1}; answer}}; binding",NULL);
    pf_true(&scope,"f.resume==0",&binding); rb_collect(s); rb_collect(s);
    pf_true(&scope,"f.resume==[42]",&binding);
    /* Native reentry retains the same no-Fiber-switch boundary. */
    pf_close(&t,&scope);
    puts("prelude retained Binding/Fiber/Enumerator/native relocation and unwind: passed");
}
static void pf_rehash(unsigned char *bytes, size_t size) {
    size_t i; uint32_t hash=UINT32_C(2166136261),n=(uint32_t)size;
    for (i=16;i<size;++i) hash=(hash ^ bytes[i])*UINT32_C(16777619);
    for (i=0;i<4;++i) { bytes[8+i]=(unsigned char)n; n>>=8; bytes[12+i]=(unsigned char)hash; hash>>=8; }
}
static void pf_images(void) {
    pf_tracker t={0}; rb_handle_scope scope; rb_state *s=pf_open(&t,&scope); rb_code *code;
    unsigned char bytes[RB_IMAGE_LIMIT]; size_t i,accepted=0; rb_status status;
    for (i=0;i<rb_test_image_size;++i) {
        memcpy(bytes,rb_test_image,rb_test_image_size);
        if (i>=16) pf_rehash(bytes,i);
        PF_CHECK(rb_image_load(s,bytes,i,&code)==RB_EXCEPTION && !code);
        rb_collect(s);
    }
    for (i=0;i<rb_test_image_size;++i) {
        memcpy(bytes,rb_test_image,rb_test_image_size); bytes[i]^=0xff;
        if (i>=16) pf_rehash(bytes,rb_test_image_size);
        status=rb_image_load(s,bytes,rb_test_image_size,&code);
        PF_CHECK(status==RB_OK || (status==RB_EXCEPTION && !code));
        accepted+=status==RB_OK; rb_collect(s);
    }
    memcpy(bytes,rb_test_image,rb_test_image_size); bytes[16]^=1;
    PF_CHECK(rb_image_load(s,bytes,rb_test_image_size,&code)==RB_EXCEPTION && !code);
    {
        rb_handle keep,out; rb_target home={0,0};
        memcpy(bytes,rb_test_image,rb_test_image_size);
        PF_CHECK(rb_image_load(s,bytes,rb_test_image_size,&code)==RB_OK && code);
        PF_CHECK(rb_handle_push(&scope,rb_heap_value(code),&keep)==RB_OK);
        memset(bytes,0,sizeof(bytes)); rb_collect(s); rb_collect(s);
        PF_CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
        PF_CHECK(rb_api_drive(s,&out)==RB_OK);
        PF_CHECK(pf_value(&scope,out)==rb_fixnum(42));
    }
    pf_true(&scope,"[42].find {true}==42",NULL); pf_close(&t,&scope);
    printf("prelude image: %zu truncations + %zu rechecksummed mutations (%zu valid variants), checksum/recovery passed\n",
        rb_test_image_size,rb_test_image_size,accepted);
}
static void pf_failures(void) {
    static const char *const setups[]={
        "proc {[1,2,42].find {|x| x==42}}",
        "proc {e=[1,2].detect(->(){42}); e.next; e.feed(false); e.next; e.feed(false); begin; e.next; rescue StopIteration=>x; x.result; end}",
        "def pf_parts((a,*r), k:); n=a; pf_bridge(binding); s=\"#{n}:#{r[0]}\"; case s; when '40:2' then n+k; end; end; proc {pf_parts [39,2], k: 2}",
        "proc {[1,2,3,4,41].grep(Integer) {|n| n+1}[4]}",
        "proc {a=[]; e=[40,2].each_with_object(a); e.each {|n,m| m<<n}; a[0]+a[1]+e.size-2}",
        "proc {result=@pf_hash.any? {|k,v| v==40}; if result; 42; else; 0; end}",
        "proc {e=(1..4611686018427387904).each; e.size; e.next+(40..41).to_a[1]}",
        "proc {e=(4611686018427387903..4611686018427387904).each; e.next; e.next; (1..).each.size; 42}",
        "proc {e=[19,21].collect; a=e.each {|n| n+1}; a[0]+a[1]}",
        "class PFMap; include(Enumerable); def each(); yield(40,2); end; end; proc {PFMap.new.collect.each {|a,b| a+b}[0]}",
        "proc {e=4611686018427387904.times; e.size; result=41; 1.times {|n| result=result+n+1}; result}",
        "class PFCompare; include(Comparable); def initialize(n); @n=n; end; def value(); @n; end; def <=>(other); [@n,other.value][0]-other.value; end; end; proc {PFCompare.new(42).clamp(PFCompare.new(1),PFCompare.new(100)).value}"
    };
    size_t total=0; unsigned which,transient;
    for (which=0;which<sizeof(setups)/sizeof(*setups);++which) {
        size_t calls=0,i;
        for (transient=0;transient<2;++transient) for (i=0;i<=calls;++i) {
            pf_tracker t={0}; rb_handle_scope scope; rb_state *s=pf_open(&t,&scope); rb_handle proc,out,retained; rb_status status;
             size_t before;
             if (which==2) PF_CHECK(rb_define_native(s,"pf_bridge",pf_bridge,NULL)==RB_OK);
            retained=pf_eval(&scope,"n=40; p=proc {n}; f=Fiber.new {Fiber.yield(2); n+2}; f.resume; e=[42].each; e.peek; @pf_hash={a:40,b:2}; binding",NULL);
            proc=pf_eval(&scope,setups[which],NULL); rb_collect(s); rb_collect(s);
            before=t.calls;
            if (i) { t.deny=before+i; t.transient=(int)transient; }
            status=rb_call(&scope,proc,"call",0,NULL,&out);
            if (!i) calls=t.calls-before;
            PF_CHECK(status==RB_OK || status==RB_OOM); t.deny=0;
            if (status==RB_OK) PF_CHECK(pf_value(&scope,out)==rb_fixnum(42));
            rb_collect(s); rb_collect(s);
            pf_true(&scope,"p.call==40 && f.resume==42 && e.next==42 && (@pf_hash[:after]=42)==42",&retained);
            pf_true(&scope,"[42].find {true}==42",NULL);
            pf_close(&t,&scope); if (i) ++total;
        }
    }
    printf("prelude execution failures: %zu transient/persistent points, retained replay and release passed\n",total);
}
static void pf_boot(void) {
    size_t i,calls; pf_tracker t={0}; rb_config config={pf_alloc,&t,1024u*1024u}; rb_state *s;
    PF_CHECK(rb_open(&config,&s)==RB_OK); calls=t.calls; rb_close(s); PF_CHECK(!t.bytes);
    for (i=1;i<=calls;++i) {
        rb_status status;
        memset(&t,0,sizeof(t)); t.deny=i; t.transient=1; s=NULL;
        status=rb_open(&config,&s);
        PF_CHECK(status==RB_OK || status==RB_OOM);
        PF_CHECK(status==RB_OK ? s!=NULL : s==NULL);
        rb_close(s); PF_CHECK(!t.bytes);
    }
    printf("prelude boot: %zu transient failures, unpublished output and complete release passed\n",calls);
}
void rb_test_prelude(void) { pf_semantics(); pf_retained(); pf_images(); pf_failures(); pf_boot(); }
