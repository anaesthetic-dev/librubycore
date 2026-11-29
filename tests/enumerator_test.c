#include "../src/rb_internal.h"
#include <stdio.h>

/* Ruby 3.4.1 Enumerator/StopIteration contracts. Composite relocation,
 * retained-graph and allocator-failure expectations are project fixtures. */
#define ET(c) do { if (!(c)) { fprintf(stderr,"%s:%d: Enumerator: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union et_allocation { rb_test_alignment align; size_t bytes; } et_allocation;
typedef struct et_tracker { size_t bytes,calls,deny; int no_alloc; } et_tracker;
static void *et_alloc(void *context, void *old, size_t before, size_t after) {
    et_tracker *t=context; et_allocation *a=old ? (et_allocation *)old-1 : NULL,*b;
    ET(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    ET(!t->no_alloc); ++t->calls; if (t->deny && t->calls>=t->deny) return NULL;
    b=malloc(sizeof(*b)+after); ET(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *et_open(et_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={et_alloc,t,32u*1024u*1024u};
    ET(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; ET(rb_scope_open(s,scope)==RB_OK); return s;
}
static void et_idle(rb_state *s) {
    ET(s->current==s->main_fiber && s->current->status==RB_FIBER_RUNNING);
    ET(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    ET(!s->current->open_upvalues && s->current->transfer.kind==RB_X_NONE && s->current->handled_exception==RB_NIL);
}
static void et_collect(rb_state *s, et_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void et_close(et_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; et_idle(s); ET(s->gc.allocated_bytes==t->bytes);
    ET(rb_scope_close(scope)==RB_OK); rb_close(s); ET(!t->bytes);
}
static rb_value et_value(rb_handle_scope *scope, rb_handle h) {
    rb_value v; ET(rb_handle_get(scope,h,&v)==RB_OK); return v;
}
static rb_handle et_root(rb_handle_scope *scope, rb_value v) {
    rb_handle h; ET(rb_handle_push(scope,v,&h)==RB_OK); return h;
}
static rb_handle et_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h; rb_status status=rb_eval(scope,source,strlen(source),binding,&h);
    if (status!=RB_OK) {
        char message[256]; size_t n; fprintf(stderr,"Enumerator status %u: %s\n",(unsigned)status,source);
        if (rb_copy_string(scope,h,message,sizeof(message),&n)==RB_OK) fprintf(stderr,"%.*s\n",(int)n,message);
    }
    ET(status==RB_OK); return h;
}
static void et_true(rb_handle_scope *scope, const char *source) {
    if (et_value(scope,et_eval(scope,source,NULL))!=RB_TRUE) { fprintf(stderr,"Enumerator false: %s\n",source); ET(0); }
}
static void et_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle h=et_eval(scope,source,binding); int64_t n; ET(rb_get_integer(scope,h,&n)==RB_OK && n==expected);
}
static rb_handle et_call(rb_handle_scope *scope, rb_handle self, const char *method, unsigned argc, const rb_handle *args) {
    rb_handle h; ET(rb_call(scope,self,method,argc,args,&h)==RB_OK); return h;
}
static void et_semantics(void) {
    et_tracker t={0}; rb_handle_scope scope; rb_state *s=et_open(&t,&scope); unsigned i;
    static const char *const cases[]={
        "e=[40,2].each; Enumerator===e && e.next+e.next==42",
        "a=[1,2]; e=a.each; x=e.size; a<<3; [x,e.size,e.next,e.next,e.next]==[2,3,1,2,3]",
        "e=[1,2].each; [e.peek,e.peek,e.next,e.peek,e.next]==[1,1,1,2,2]",
        "e=[nil,false].each; [e.peek,e.next,e.peek,e.next]==[nil,nil,false,false]",
        "a=[1,2]; e=a.each; e.next; e.next; begin; e.next; rescue StopIteration=>x; x.result==a; end",
        "e=[].each; first=nil; begin; e.next; rescue StopIteration=>x; first=x; end; begin; e.peek; false; rescue StopIteration=>x; x==first && x.result==[]; end",
        "e=[1,2].each; e.next; a=[]; r=e.each {|x| a<<x}; a==[1,2] && r==[1,2] && e.next==2 && e.each==e",
        "e=[1,2].each; e.next; e.rewind==e && e.next==1",
        "e=[1].each; e.next; begin; e.next; rescue StopIteration; end; e.rewind; e.next==1",
        "class ETYields; def each(); yield; yield(1); yield(1,2); yield(nil); yield([1,2]); 42; end; end; e=ETYields.new.to_enum; "
          "[e.next_values,e.next_values,e.next_values,e.next_values,e.next_values]==[[],[1],[1,2],[nil],[[1,2]]]",
        "e=ETYields.new.enum_for; [e.next,e.next,e.next,e.next,e.next]==[nil,1,[1,2],nil,[1,2]]",
        "class ETPairs; def each(); yield(1,2); 42; end; end; e=ETPairs.new.to_enum; a=e.peek; a<<3; b=e.peek_values; b.pop; e.next==[1,2]",
        "e=[[1,2]].each; a=e.peek; a<<3; e.next==[1,2,3]",
        "class ETFeed; def each(); a=yield(1); b=yield(2); [a,b]; end; end; e=ETFeed.new.to_enum; e.feed(40); x=e.peek; y=e.next; z=e.next; e.feed(2); "
          "begin; e.next; false; rescue StopIteration=>done; [x,y,z,done.result]==[1,1,2,[40,2]]; end",
        "e=ETFeed.new.to_enum; e.next; e.feed(nil); begin; e.feed(1); false; rescue TypeError; e.next==2; end",
        "e=ETFeed.new.to_enum; e.next; e.next; begin; e.next; rescue StopIteration=>done; done.result==[nil,nil]; end",
        "class ETArgs; def generate(a,b); yield(a,b); a+b; end; end; e=ETArgs.new.to_enum(:generate,40); x=e.each(2).next; "
          "sum=0; r=e.each(2) {|a,b| sum=a+b}; x==[40,2] && sum==42 && r==42",
        "ETArgs.new.to_enum('generate',40,2).next==[40,2]",
        "e=[1].to_enum; e.size==nil && e.next==1",
        "n=0; e=ETArgs.new.to_enum(:generate,40,2) {|a,b| n=n+1; a+b}; e.size==42 && e.size==42 && n==2",
        "e=[1,2].each; e.each {|x| break 42}==42 && e.next==1",
        "def et_return(); e=[1,2].each; e.each {|x| return 42}; 0; end; et_return()==42",
        "a=[]; [1,2].each.each {|x| a<<x; next 99}; a==[1,2]",
        "class ETReplace; def each(); yield(1); yield(2); end; end; e=ETReplace.new.to_enum; x=e.next; "
          "class ETReplace; def each(); yield(42); end; end; y=e.next; e.rewind; [x,y,e.next]==[1,2,42]",
        "class ETError; def each(); yield(1); raise('iterator'); end; end; e=ETError.new.to_enum; e.next; "
          "begin; e.next; false; rescue=>x; x.message=='iterator' && e.next==1; end",
        "class ETManual; def each(); Fiber.yield(1,2); yield(3); 42; end; end; e=ETManual.new.to_enum; e.next==[1,2] && e.next==3",
        "class ETNested; def each(); e=[40,2].each; yield(e.next); yield(e.next); end; end; e=ETNested.new.to_enum; e.next+e.next==42",
        "class ETReenter; def each(holder); begin; holder[0].next; rescue FiberError; yield(42); end; end; end; h=[]; e=ETReenter.new.to_enum(:each,h); h<<e; e.next==42",
        "begin; [1].to_enum(3); false; rescue TypeError; true; end",
        "begin; [1].each.next(1); false; rescue ArgumentError; true; end",
        "e=Object.new.to_enum(:missing); begin; e.next; false; rescue NoMethodError; true; end",
        "StopIteration.new.result==nil"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { et_true(&scope,cases[i]); et_idle(s); et_collect(s,&t); }
    et_true(&scope,"class Proc; def call(); raise('must bypass'); end; end; e=[1,2].each; e.next+e.next==3");
    et_true(&scope,"class Fiber; def resume(); raise('must bypass'); end; end; e=[1,2].each; e.next+e.next==3");
    et_close(&t,&scope);
}
static rb_status et_native(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *context) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status; const rb_handle *binding=context;
    (void)self; (void)argc; (void)args;
    rb_collect(s); status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status!=RB_OK) return status;
    return rb_eval(scope,binding ? "e.next" : "40+2",binding ? 6 : 4,binding,out);
}
static void et_callbacks_and_retention(void) {
    et_tracker t={0}; rb_handle_scope scope; rb_state *s=et_open(&t,&scope); rb_handle b,producer,old;
    ET(rb_define_native(s,"et_native",et_native,NULL)==RB_OK);
    et_true(&scope,"class ETNative; def each(); x=et_native; yield(x); end; end; ETNative.new.to_enum.next==42");
    et_true(&scope,"e=[].to_enum {|x| et_native}; e.size==42");
    et_true(&scope,"class ETRewind; def each(); yield(1); end; def rewind(); et_native; end; end; e=ETRewind.new.to_enum; e.next; e.rewind==e && e.next==1");
    b=et_eval(&scope,"e=[1].to_enum {Fiber.yield(:size); 42}; f=Fiber.new {e.size}; binding",NULL);
    ET(rb_is_symbol(et_value(&scope,et_eval(&scope,"f.resume",&b)))); et_collect(s,&t);
    et_number(&scope,"f.resume",&b,42);
    b=et_eval(&scope,"e=[40,2].each; f=Fiber.new {e.next}; binding",NULL);
    et_number(&scope,"f.resume",&b,40); et_collect(s,&t); et_number(&scope,"e.next",&b,2);
    b=et_eval(&scope,"e=[1,2].each; binding",NULL);
    ET(rb_define_native(s,"et_external",et_native,&b)==RB_OK);
    et_true(&scope,"begin; et_external; false; rescue FiberError; true; end");
    et_number(&scope,"e.next",&b,1); et_number(&scope,"e.peek",&b,2);
    et_number(&scope,"et_external",NULL,2); /* Cached read does not switch. */
    b=et_eval(&scope,"class ETRetain; def each(writer,reader); local=1; done=0; begin; x=yield(binding); writer.call(x); "
        "local=reader.call; yield(local); 42; ensure; done=9; end; end; end; "
        "n=0; writer=proc {|x| n=n+x}; reader=proc {n}; e=ETRetain.new.to_enum(:each,writer,reader); binding",NULL);
    producer=et_eval(&scope,"e.next",&b); et_number(&scope,"done",&producer,0);
    (void)et_eval(&scope,"n=40; e.feed(2)",&b); et_collect(s,&t);
    et_number(&scope,"e.next",&b,42); et_number(&scope,"local",&producer,42); et_number(&scope,"done",&producer,0);
    ET(et_value(&scope,et_eval(&scope,"begin; e.next; false; rescue StopIteration=>x; x.result==42; end",&b))==RB_TRUE);
    et_number(&scope,"done",&producer,9); et_number(&scope,"reader.call",&b,42);
    (void)et_eval(&scope,"e.rewind",&b); old=et_eval(&scope,"e.next",&b);
    (void)et_eval(&scope,"e.rewind",&b); et_collect(s,&t);
    et_number(&scope,"local=40; local+2",&old,42); et_number(&scope,"done",&old,0);
    (void)et_eval(&scope,"e.next",&b); et_collect(s,&t);
    et_close(&t,&scope);
}
static void et_large_yield(void) {
    et_tracker t={0}; rb_handle_scope scope; rb_state *s=et_open(&t,&scope);
    char text[4096]; size_t used=0; unsigned i; int n; rb_handle e,out; rb_array *a;
    const char *prefix="class ETMany; def each(); yield(";
    memcpy(text,prefix,strlen(prefix)); used=strlen(prefix);
    for (i=0;i<128;++i) {
        n=snprintf(text+used,sizeof(text)-used,"%s%u",i ? "," : "",i);
        ET(n>0 && (size_t)n<sizeof(text)-used); used+=(size_t)n;
    }
    n=snprintf(text+used,sizeof(text)-used,"); 42; end; end; ETMany.new.to_enum"); ET(n>0 && (size_t)n<sizeof(text)-used);
    e=et_eval(&scope,text,NULL); out=et_call(&scope,e,"next_values",0,NULL); et_collect(s,&t);
    a=(rb_array *)rb_header_of(et_value(&scope,out)); ET(a->length==128);
    for (i=0;i<128;++i) ET(a->items[i]==rb_fixnum(i));
    et_close(&t,&scope);
}
static size_t et_fault(unsigned mode, size_t fail) {
    et_tracker t={0}; rb_handle_scope scope; rb_state *s=et_open(&t,&scope); rb_handle e,p,out,b;
    rb_status status; size_t start,calls; rb_enumerator *object; rb_fiber *parked=NULL;
    const char *source=mode==0 ? "[40,2].each" : mode==1 ?
        "class ETFPair; def each(); local=40; begin; yield(binding,2); 42; ensure; local=local+1; end; end; end; ETFPair.new.to_enum" : "[40].each";
    e=et_eval(&scope,source,NULL);
    if (mode) (void)et_call(&scope,e,mode==1 ? "peek_values" : "next",0,NULL);
    object=(rb_enumerator *)rb_header_of(et_value(&scope,e));
    if (mode==1) parked=object->producer;
    /* An unrelated parked graph must survive every failure in the operation. */
    b=et_eval(&scope,"n=0; done=0; reader=proc {n}; f=Fiber.new {begin; Fiber.yield(1); n=n+2; ensure; done=9; end}; f.resume; binding",NULL);
    p=et_eval(&scope,"reader",&b); et_collect(s,&t); start=t.calls;
    if (fail) t.deny=start+fail;
    status=rb_call(&scope,e,mode==1 ? "peek_values" : "next",0,NULL,&out); calls=t.calls-start;
    ET(status==(fail ? RB_OOM : mode==2 ? RB_EXCEPTION : RB_OK)); et_idle(s); et_collect(s,&t); t.deny=0;
    if (mode==1) {
        ET(object->producer==parked && (object->flags & RB_ENUM_HAVE));
        out=et_call(&scope,e,"next",0,NULL);
        {
            rb_array *a=(rb_array *)rb_header_of(et_value(&scope,out)); rb_handle producer;
            ET(a->length==2 && rb_type(a->items[0],RB_T_BINDING) && a->items[1]==rb_fixnum(2));
            producer=et_root(&scope,a->items[0]); et_number(&scope,"local",&producer,40);
            (void)et_eval(&scope,"local=41",&producer); et_collect(s,&t);
            ET(rb_call(&scope,e,"next",0,NULL,&out)==RB_EXCEPTION);
            et_number(&scope,"local",&producer,42);
        }
    } else if (mode==2) {
        status=rb_call(&scope,e,"next",0,NULL,&out);
        if (status!=RB_EXCEPTION) fprintf(stderr,"end recovery fail=%zu calls=%zu status=%u flags=%u producer=%p\n",fail,calls,(unsigned)status,object->flags,(void *)object->producer);
        ET(status==RB_EXCEPTION);
        ET(rb_type(et_value(&scope,out),RB_T_EXCEPTION));
        ET(rb_type(((rb_exception *)rb_header_of(et_value(&scope,out)))->result,RB_T_ARRAY));
    } else if (fail) ET(et_value(&scope,et_call(&scope,e,"next",0,NULL))==rb_fixnum(40));
    (void)et_eval(&scope,"n=40",&b); et_collect(s,&t); et_number(&scope,"done",&b,0);
    et_number(&scope,"f.resume",&b,42); ET(et_value(&scope,et_call(&scope,p,"call",0,NULL))==rb_fixnum(42));
    et_number(&scope,"done",&b,9); et_close(&t,&scope); return calls;
}
static void et_feed_preparation(void) {
    et_tracker t={0}; rb_handle_scope scope; rb_state *s=et_open(&t,&scope); rb_handle e,arg,out; rb_enumerator *object;
    e=et_eval(&scope,"class ETPrepare; def each(); x=yield(1); yield(x); end; end; ETPrepare.new.to_enum",NULL);
    (void)et_call(&scope,e,"next",0,NULL); arg=et_root(&scope,rb_fixnum(42)); (void)et_call(&scope,e,"feed",1,&arg);
    object=(rb_enumerator *)rb_header_of(et_value(&scope,e));
    s->next_identity=UINT64_MAX-1; ET(rb_call(&scope,e,"next",0,NULL,&out)==RB_EXCEPTION);
    ET(object->flags & RB_ENUM_FEED); ET(object->feed==rb_fixnum(42));
    s->next_identity=UINT64_MAX-1000;
    ET(et_value(&scope,et_call(&scope,e,"next",0,NULL))==rb_fixnum(42));
    ET(!(object->flags & RB_ENUM_FEED)); et_close(&t,&scope);
}
void rb_test_enumerator(void) {
    size_t i,n,total=0; unsigned mode;
    et_semantics(); et_callbacks_and_retention(); et_large_yield(); et_feed_preparation();
    for (mode=0;mode<3;++mode) { n=et_fault(mode,0); total+=n; for (i=1;i<=n;++i) (void)et_fault(mode,i); }
    printf("Enumerator next/peek/feed/rewind, raw yield arity, StopIteration, native/Binding retention, and %zu persistent failure checks: passed\n",total);
}
