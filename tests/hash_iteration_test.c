#include "../src/rb_internal.h"
#include <stdio.h>

/* Pinned Ruby 3.4.1 observations: spec/reference_hash_iteration.rb.
 * Relocation, partial allocation and retained-graph checks are C-only. */
#define HI(c) do { if (!(c)) { fprintf(stderr,"%s:%d: Hash iteration: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union hi_allocation { rb_test_alignment align; size_t bytes; } hi_allocation;
typedef struct hi_tracker { size_t bytes,calls,deny; int no_alloc; } hi_tracker;
static void *hi_alloc(void *context, void *old, size_t before, size_t after) {
    hi_tracker *t=context; hi_allocation *a=old ? (hi_allocation *)old-1 : NULL,*b;
    HI(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    HI(!t->no_alloc); ++t->calls; if (t->deny && t->calls>=t->deny) return NULL;
    b=malloc(sizeof(*b)+after); HI(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *hi_open(hi_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={hi_alloc,t,32u*1024u*1024u};
    HI(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; HI(rb_scope_open(s,scope)==RB_OK); return s;
}
static rb_value hi_value(rb_handle_scope *scope, rb_handle h) { rb_value v; HI(rb_handle_get(scope,h,&v)==RB_OK); return v; }
static rb_handle hi_root(rb_handle_scope *scope, rb_value value) { rb_handle h; HI(rb_handle_push(scope,value,&h)==RB_OK); return h; }
static rb_hash *hi_hash(rb_handle_scope *scope, rb_handle h) { return (rb_hash *)rb_header_of(hi_value(scope,h)); }
static void hi_collect(rb_state *s, hi_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void hi_idle(rb_state *s) {
    HI(s->current==s->main_fiber && s->current->status==RB_FIBER_RUNNING);
    HI(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    HI(!s->current->open_upvalues && s->current->transfer.kind==RB_X_NONE && s->current->handled_exception==RB_NIL);
}
static void hi_close(hi_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; hi_idle(s); HI(t->bytes==s->gc.allocated_bytes);
    HI(rb_scope_close(scope)==RB_OK); rb_close(s); HI(!t->bytes);
}
static rb_handle hi_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h; rb_status status=rb_eval(scope,source,strlen(source),binding,&h);
    if (status!=RB_OK) {
        char message[256]; size_t n; fprintf(stderr,"Hash iteration status %u: %s\n",(unsigned)status,source);
        if (rb_copy_string(scope,h,message,sizeof(message),&n)==RB_OK) fprintf(stderr,"%.*s\n",(int)n,message);
    }
    HI(status==RB_OK); return h;
}
static void hi_true(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    if (hi_value(scope,hi_eval(scope,source,binding))!=RB_TRUE) { fprintf(stderr,"Hash iteration false: %s\n",source); HI(0); }
}
static void hi_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle h=hi_eval(scope,source,binding); int64_t n; HI(rb_get_integer(scope,h,&n)==RB_OK && n==expected);
}
static rb_handle hi_call(rb_handle_scope *scope, rb_handle self, const char *method, unsigned argc, const rb_handle *args) {
    rb_handle h; HI(rb_call(scope,self,method,argc,args,&h)==RB_OK); return h;
}
static void hi_semantics(void) {
    hi_tracker t={0}; rb_handle_scope scope; rb_state *s=hi_open(&t,&scope); unsigned i;
    static const char *const cases[]={
        "h={:a=>40,:b=>2}; a=[]; h.each {|k,v| a<<[k,v]}==h && a==[[:a,40],[:b,2]]",
        "h={:a=>nil,:b=>false}; a=[]; h.each_pair {|pair| a<<pair}==h && a==[[:a,nil],[:b,false]]",
        "h={:a=>1}; a=[]; h.each {|k,v,extra| a<<[k,v,extra]}; a==[[:a,1,nil]]",
        "h={:a=>40,:b=>2}; a=[]; h.each_key {|k| a<<k}==h && a==[:a,:b]",
        "h={:a=>40,:b=>2}; a=[]; h.each_value {|v| a<<v}==h && a==[40,2]",
        "h={}; n=0; h.each {n=1}==h && n==0 && h.each.size==0",
        "h={:a=>40,:b=>2}; e=h.each; [e.size,e.next_values,e.next]==[2,[[:a,40]],[:b,2]]",
        "h={:a=>40}; e=h.each_pair; e.feed(99); e.next; begin; e.next; false; rescue StopIteration=>done; done.result==h && e.size==1; end",
        "h={:a=>1}; e=h.each_key; h[:b]=2; [e.size,e.next,e.next]==[2,:a,:b]",
        "h={:a=>1,:b=>2}; e=h.each_value; e.next==1 && e.peek_values==[2] && e.next==2",
        "h={:a=>1,:b=>2}; e=h.to_enum; e.size==nil && e.next==[:a,1]",
        "h={:a=>1,:b=>2,:c=>3}; seen=[]; h.each {|k,v| seen<<[k,v]; h.delete(k); if k==:a; h[:c]=42; end}; seen==[[:a,1],[:b,2],[:c,42]] && h.empty?",
        "h={:a=>1,:b=>2,:c=>3}; seen=[]; h.each {|k,v| seen<<k; if k==:a; h.delete(:b); end}; seen==[:a,:c]",
        "h={:a=>1,:b=>2}; seen=[]; h.each {|k,v| seen<<k; h.clear}; seen==[:a] && h.empty?",
        "h={:a=>1}; seen=nil; h.each {|pair| pair.pop; pair<<42; seen=pair}; seen==[:a,42] && h[:a]==1",
        "h={:a=>1}; begin; h.each {h[:b]=2}; false; rescue RuntimeError=>x; h[:b]=42; x.message==\"can't add a new key into hash during iteration\" && h[:b]==42; end",
        "h={:a=>1}; caught=false; h.each {begin; h.delete(:a); h[:a]=2; rescue RuntimeError; caught=true; end}; h[:a]=42; caught && h[:a]==42",
        "h={:a=>1}; caught=false; h.each {h.clear; begin; h[:b]=2; rescue RuntimeError; caught=true; end}; h[:b]=42; caught && h[:b]==42",
        "h={:a=>1}; h.each {next 99}; h[:b]=42; h[:b]==42",
        "h={:a=>1}; result=h.each {break 42}; h[:b]=2; result==42 && h[:b]==2",
        "def hi_return(h); h.each {return 42}; 0; end; h={:a=>1}; r=hi_return(h); h[:b]=2; r==42 && h[:b]==2",
        "h={:a=>1}; begin; h.each {raise('stop')}; rescue; end; h[:b]=42; h[:b]==42",
        "h={:a=>1}; caught=false; h.each {h.each {break}; begin; h[:b]=2; rescue RuntimeError; caught=true; end}; h[:b]=42; caught && h[:b]==42",
        "h={:a=>1}; e=h.each; e.next; caught=false; begin; h[:b]=2; rescue RuntimeError; caught=true; end; begin; e.next; rescue StopIteration; end; h[:b]=42; caught && h[:b]==42",
        "h={:a=>1,:b=>2}; e=h.each; e.next; h.delete(:b); begin; e.next; rescue StopIteration; end; h[:c]=42; h[:c]==42",
        "h={:a=>1,:b=>2}; e=h.each; e.next; h.clear; begin; e.next; rescue StopIteration; end; h[:c]=42; h[:c]==42",
        "h={:a=>1}; e=h.each; e.next; e.rewind; begin; h[:b]=2; false; rescue RuntimeError; e.next==[:a,1]; end",
        "h={:a=>1}; e=h.each; e.next; begin; e.next; rescue StopIteration; end; e.rewind; h[:b]=2; e.size==2 && e.next==[:a,1]",
        "h={:a=>1,:b=>2}; e=h.each; e.next; a=[]; e.each {|k,v| a<<k}; a==[:a,:b] && e.next==[:b,2]",
        "class HIChild < Hash; end; h=HIChild.new; h[:a]=42; h.each.next==[:a,42]",
        "class HIReplace < Hash; end; h=HIReplace.new; h[:a]=1; e=h.each_pair; class HIReplace; def each_pair(); yield(:changed); end; end; e.next==:changed",
        "begin; {}.each(1); false; rescue ArgumentError; true; end"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { hi_true(&scope,cases[i],NULL); hi_idle(s); hi_collect(s,&t); }
    hi_true(&scope,"class Proc; def call(); raise('wrong dispatch'); end; end; h={:a=>42}; h.each_value.next==42",NULL);
    hi_true(&scope,"class Hash; def size(); 99; end; end; h={:a=>1}; h.each.size==1",NULL);
    hi_close(&t,&scope);
}
typedef struct hi_native { rb_handle binding; unsigned action,calls; } hi_native;
static rb_status hi_reenter(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *context) {
    hi_native *native=context; rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status;
    const char *source="h[:c]=42; h.delete(:b); 42";
    (void)self; (void)argc; (void)args; ++native->calls;
    status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status!=RB_OK) return status;
    rb_collect(s);
    if (!native->action) return rb_handle_push(scope,rb_fixnum(42),out);
    native->action=0; return rb_eval(scope,source,strlen(source),&native->binding,out);
}
static rb_status hi_enum(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *context) {
    rb_value value; rb_status status;
    (void)self; (void)argc; (void)args;
    status=rb_handle_get(scope,*(rb_handle *)context,&value);
    return status==RB_OK ? rb_handle_push(scope,value,out) : status;
}
static void hi_callbacks_and_retention(void) {
    hi_tracker t={0}; rb_handle_scope scope; rb_state *s=hi_open(&t,&scope); hi_native native={0}; rb_handle b,h,park,e;
    HI(rb_define_native(s,"hi_reenter",hi_reenter,&native)==RB_OK);
    b=hi_eval(&scope,"h={:a=>1,:b=>2,:c=>3}; binding",NULL); native.binding=b; native.action=1;
    hi_true(&scope,"a=[]; h.each {|k,v| a<<[k,v]; hi_reenter}; a==[[:a,1],[:c,42]]",&b);
    h=hi_eval(&scope,"h",&b); HI(!hi_hash(&scope,h)->iterators && native.calls==2);
    b=hi_eval(&scope,"h={:a=>1,:b=>2}; n=0; done=0; reader=proc {n}; f=Fiber.new {begin; h.each {|k,v| local=v; Fiber.yield(binding); n=n+local}; ensure; done=9; end}; binding",NULL);
    h=hi_eval(&scope,"h",&b); park=hi_eval(&scope,"f.resume",&b); HI(hi_hash(&scope,h)->iterators==1);
    (void)hi_eval(&scope,"n=40; h[:b]=42",&b); (void)hi_eval(&scope,"local=2",&park); hi_collect(s,&t);
    hi_true(&scope,"begin; h[:c]=3; false; rescue RuntimeError; true; end",&b);
    park=hi_eval(&scope,"f.resume",&b); hi_number(&scope,"reader.call",&b,42); hi_number(&scope,"local",&park,42);
    hi_number(&scope,"done",&b,0); (void)hi_eval(&scope,"f.resume",&b); hi_number(&scope,"reader.call",&b,84);
    hi_number(&scope,"done",&b,9); HI(!hi_hash(&scope,h)->iterators);
    hi_number(&scope,"h[:c]=42",&b,42);
    b=hi_eval(&scope,"h={:a=>1}; e=h.each; binding",NULL); h=hi_eval(&scope,"h",&b); e=hi_eval(&scope,"e",&b);
    (void)hi_call(&scope,e,"next",0,NULL); HI(hi_hash(&scope,h)->iterators==1);
    (void)hi_call(&scope,e,"rewind",0,NULL); hi_collect(s,&t); HI(hi_hash(&scope,h)->iterators==1);
    hi_true(&scope,"begin; h[:b]=2; false; rescue RuntimeError; true; end",&b);
    b=hi_eval(&scope,"h={:a=>1}; e=h.each_key; binding",NULL); e=hi_eval(&scope,"e",&b);
    HI(rb_define_native(s,"hi_enum",hi_enum,&e)==RB_OK);
    hi_true(&scope,"class HIStart; def hash(); hi_enum.next; 7; end; end; begin; h[HIStart.new]=2; false; rescue RuntimeError; h.size==1; end",&b);
    h=hi_eval(&scope,"h",&b); HI(hi_hash(&scope,h)->iterators==1);
    hi_true(&scope,"class HIFinish; def hash(); begin; hi_enum.next; rescue StopIteration; end; 7; end; end; h[HIFinish.new]=42; h.size==2",&b);
    HI(!hi_hash(&scope,h)->iterators);
    b=hi_eval(&scope,"class HIStored; def hash(); 7; end; end; h={HIStored.new=>1}; e=h.each; binding",NULL); e=hi_eval(&scope,"e",&b);
    hi_true(&scope,"class HIQuery; def hash(); 7; end; def eql?(x); hi_enum.next; false; end; end; begin; h[HIQuery.new]=2; false; rescue RuntimeError; h.size==1; end",&b);
    hi_close(&t,&scope);
}
static void hi_tombstones_and_limit(void) {
    hi_tracker t={0}; rb_handle_scope scope; rb_state *s=hi_open(&t,&scope);
    rb_handle b,h,key,args[2],e,out,p; unsigned i; uint64_t before;
    b=hi_eval(&scope,"h={}; p=proc {h.each {break 42}}; binding",NULL); h=hi_eval(&scope,"h",&b); p=hi_eval(&scope,"p",&b);
    args[1]=hi_root(&scope,rb_fixnum(42));
    for (i=0;i<514;++i) { key=hi_root(&scope,rb_fixnum(i)); args[0]=key; (void)hi_call(&scope,h,"[]=",2,args); }
    for (i=0;i<513;++i) { key=hi_root(&scope,rb_fixnum(i)); (void)hi_call(&scope,h,"delete",1,&key); }
    hi_collect(s,&t); before=s->instructions; e=hi_call(&scope,h,"each",0,NULL); out=hi_call(&scope,e,"next",0,NULL);
    HI(((rb_array *)rb_header_of(hi_value(&scope,out)))->items[0]==rb_fixnum(513)); HI(s->instructions>before+4);
    HI(rb_call(&scope,e,"next",0,NULL,&out)==RB_EXCEPTION); HI(!hi_hash(&scope,h)->iterators);
    hi_hash(&scope,h)->iterators=UINT32_MAX;
    HI(rb_call(&scope,p,"call",0,NULL,&out)==RB_EXCEPTION);
    HI(rb_header_of(hi_value(&scope,out))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_RANGE_ERROR]));
    HI(hi_hash(&scope,h)->iterators==UINT32_MAX); hi_hash(&scope,h)->iterators=0;
    HI(hi_value(&scope,hi_call(&scope,p,"call",0,NULL))==rb_fixnum(42)); HI(!hi_hash(&scope,h)->iterators);
    hi_close(&t,&scope);
}
static size_t hi_fault(unsigned mode, size_t fail) {
    hi_tracker t={0}; rb_handle_scope scope; rb_state *s=hi_open(&t,&scope); hi_native native={0};
    rb_handle b,h,held,parked,p,out,e,operation; size_t start,calls; rb_status status;
    HI(rb_define_native(s,"hi_reenter",hi_reenter,&native)==RB_OK);
    b=hi_eval(&scope,"h={:a=>1,:b=>2}; held={:x=>2}; n=0; done=0; finished=0; reader=proc {n}; "
        "f=Fiber.new {begin; held.each {|k,v| Fiber.yield(binding); n=n+v}; ensure; finished=9; end}; "
        "p=proc {begin; h.each {|k,v| hi_reenter}; ensure; done=7; end}; e=h.each; binding",NULL);
    parked=hi_eval(&scope,"f.resume",&b); h=hi_eval(&scope,"h",&b); p=hi_eval(&scope,"p",&b); e=hi_eval(&scope,"e",&b);
    held=hi_eval(&scope,"held",&b);
    operation=mode==2 ? hi_eval(&scope,"proc {begin; h.each {h[:new]=42}; ensure; done=7; end}",&b) : p;
    hi_collect(s,&t); start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,mode==1 ? e : operation,mode==1 ? "next" : "call",0,NULL,&out); calls=t.calls-start;
    HI(status==(fail ? RB_OOM : mode==2 ? RB_EXCEPTION : RB_OK)); hi_idle(s); hi_collect(s,&t); t.deny=0;
    HI(hi_hash(&scope,held)->iterators==1);
    if (mode!=1 || fail) HI(!hi_hash(&scope,h)->iterators);
    if (mode==1) {
        if (fail) (void)hi_call(&scope,e,"next",0,NULL);
        (void)hi_call(&scope,e,"next",0,NULL);
        HI(rb_call(&scope,e,"next",0,NULL,&out)==RB_EXCEPTION); HI(!hi_hash(&scope,h)->iterators);
    }
    (void)hi_call(&scope,p,"call",0,NULL); HI(!hi_hash(&scope,h)->iterators); hi_number(&scope,"h[:c]=42",&b,42);
    hi_number(&scope,"done",&b,7); hi_number(&scope,"finished",&b,0); (void)hi_eval(&scope,"n=40",&b);
    hi_number(&scope,"v",&parked,2); hi_collect(s,&t); (void)hi_eval(&scope,"f.resume",&b);
    hi_number(&scope,"reader.call",&b,42); hi_number(&scope,"finished",&b,9);
    HI(!hi_hash(&scope,held)->iterators);
    hi_true(&scope,"held[:y]=42; held[:y]==42",&b); hi_close(&t,&scope); return calls;
}
void rb_test_hash_iteration(void) {
    size_t i,n,total=0; unsigned mode;
    hi_semantics(); hi_callbacks_and_retention(); hi_tombstones_and_limit();
    for (mode=0;mode<3;++mode) { n=hi_fault(mode,0); total+=n; for (i=1;i<=n;++i) (void)hi_fault(mode,i); }
    printf("Hash iteration/Enumerators, mutation guards, unwind/native/Binding retention, and %zu persistent failure checks: passed\n",total);
}
