#include "../src/rb_internal.h"
#include <stdio.h>

/* Ruby 3.4.1 observations: spec/reference_hash_structure.rb.
 * Indexed relocation, recursive work and retained-graph OOM are C fixtures. */
#define HS(c) do { if (!(c)) { fprintf(stderr,"%s:%d: Hash structure: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union hs_allocation { rb_test_alignment align; size_t bytes; } hs_allocation;
typedef struct hs_tracker { size_t bytes,calls,deny; int no_alloc; } hs_tracker;
static void *hs_alloc(void *context, void *old, size_t before, size_t after) {
    hs_tracker *t=context; hs_allocation *a=old ? (hs_allocation *)old-1 : NULL,*b;
    HS(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    HS(!t->no_alloc); ++t->calls; if (t->deny && t->calls>=t->deny) return NULL;
    b=malloc(sizeof(*b)+after); HS(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *hs_open(hs_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={hs_alloc,t,32u*1024u*1024u};
    HS(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; HS(rb_scope_open(s,scope)==RB_OK); return s;
}
static rb_value hs_value(rb_handle_scope *scope, rb_handle h) { rb_value v; HS(rb_handle_get(scope,h,&v)==RB_OK); return v; }
static rb_handle hs_root(rb_handle_scope *scope, rb_value v) { rb_handle h; HS(rb_handle_push(scope,v,&h)==RB_OK); return h; }
static rb_hash *hs_hash(rb_handle_scope *scope, rb_handle h) { return (rb_hash *)rb_header_of(hs_value(scope,h)); }
static void hs_collect(rb_state *s, hs_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void hs_idle(rb_state *s) {
    HS(s->current==s->main_fiber && s->current->status==RB_FIBER_RUNNING);
    HS(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    HS(!s->current->open_upvalues && s->current->transfer.kind==RB_X_NONE && s->current->handled_exception==RB_NIL);
}
static void hs_close(hs_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; hs_idle(s); HS(t->bytes==s->gc.allocated_bytes);
    HS(rb_scope_close(scope)==RB_OK); rb_close(s); HS(!t->bytes);
}
static rb_handle hs_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h; rb_status status=rb_eval(scope,source,strlen(source),binding,&h);
    if (status!=RB_OK) fprintf(stderr,"Hash structure status %u: %s\n",(unsigned)status,source);
    HS(status==RB_OK); return h;
}
static void hs_true(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    if (hs_value(scope,hs_eval(scope,source,binding))!=RB_TRUE) { fprintf(stderr,"Hash structure false: %s\n",source); HS(0); }
}
static void hs_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle h=hs_eval(scope,source,binding); int64_t n; HS(rb_get_integer(scope,h,&n)==RB_OK && n==expected);
}
static rb_handle hs_call(rb_handle_scope *scope, rb_handle self, const char *method, unsigned argc, const rb_handle *args) {
    rb_handle h; HS(rb_call(scope,self,method,argc,args,&h)==RB_OK); return h;
}
static void hs_semantics(void) {
    hs_tracker t={0}; rb_handle_scope scope; rb_state *s=hs_open(&t,&scope); unsigned i;
    static const char *const cases[]={
        "a={:a=>1,:b=>2}; b={:b=>2,:a=>1}; a==b && a.eql?(b) && a.hash==b.hash && a!=nil",
        "a=Hash.new(7); b=Hash.new {|h,k| raise('default called')}; a==b && a.eql?(b) && a.hash==b.hash",
        "({:a=>nil}=={:b=>nil})==false && ({:a=>false}=={:a=>nil})==false && {:a=>nil}=={:a=>nil}",
        "{:a=>1}=={:a=>1.0} && {:a=>1}.eql?({:a=>1.0})==false && ({1=>1}=={1.0=>1})==false",
        "a={:a=>[{:x=>1}]}; b={:a=>[{:x=>1}]}; a==b && a.eql?(b) && a.hash==b.hash && {a=>42}[b]==42",
        "a={:a=>1,:b=>2}; b={:b=>2,:a=>1}; h={a=>1,b=>42}; h.size==1 && h[a]==42",
        "a={:x=>1}; h={a=>42}; a[:x]=2; h.rehash; h[{:x=>2}]==42",
        "a={}.compare_by_identity; b={}; a==b && a.eql?(b) && a.hash==b.hash",
        "a={:x=>1}.compare_by_identity; b={:x=>1}; (a==b)==false && (b==a)==false && a.eql?(b)==false && a.hash==b.hash",
        "k='key'; a={}.compare_by_identity; b={}.compare_by_identity; a[k]=42; b[k]=42; a==b && a.eql?(b) && a.hash==b.hash",
        "a={}.compare_by_identity; b={}.compare_by_identity; a['key']=42; b['key']=42; (a==b)==false && a.eql?(b)==false",
        "class HSChild < Hash; end; a=HSChild.new(7); a[:x]=42; b={:x=>42}; a==b && b==a && a.eql?(b) && a.hash==b.hash",
        "class HSProxy; def to_hash(); raise('conversion called'); end; def ==(x); :truthy; end; def eql?(x); false; end; end; {}==HSProxy.new && {}.eql?(HSProxy.new)==false",
        "class HSNoProxy; def ==(x); raise('wrong equality'); end; def eql?(x); raise('wrong equality'); end; end; ({}==HSNoProxy.new)==false && {}.eql?(HSNoProxy.new)==false",
        "class HSValue; def ==(x); true; end; def eql?(x); false; end; end; a={:x=>HSValue.new}; b={:x=>HSValue.new}; a==b && a.eql?(b)==false",
        "class HSSame; def ==(x); raise('same == called'); end; def eql?(x); raise('same eql called'); end; end; v=HSSame.new; {:x=>v}=={:x=>v} && {:x=>v}.eql?({:x=>v})",
        "class HSLeftKey; def hash(); 7; end; def eql?(x); true; end; end; class HSRightKey; def hash(); 7; end; def eql?(x); raise('wrong direction'); end; end; {HSLeftKey.new=>42}=={HSRightKey.new=>42}",
        "class HSBadHash; def hash(); 'bad'; end; end; begin; {:x=>HSBadHash.new}.hash; false; rescue TypeError; true; end",
        "class HSHashCode; def to_int(); 18446744073709551615; end; end; class HSConverted; def hash(); HSHashCode.new; end; def eql?(x); true; end; end; a={:x=>HSConverted.new}; b={:x=>HSConverted.new}; a.eql?(b) && a.hash==b.hash",
        "class HSBadCode; def to_int(); nil; end; end; class HSBadValue; def hash(); HSBadCode.new; end; end; begin; {:x=>HSBadValue.new}.hash; false; rescue TypeError; true; end",
        "a={}; a[:x]=a; b={}; b[:x]=b; a==b && a.eql?(b) && a.hash==b.hash && {a=>42}[b]==42",
        "a={}; a[:x]=a; b={}; c={}; b[:x]=c; c[:x]=b; a==b && a.eql?(b) && a.hash==b.hash && [a].hash==[b].hash",
        "a={}; a[:x]=a; a[:n]=1; b={}; b[:x]=b; b[:n]=2; (a==b)==false && a.eql?(b)==false",
        "a={}; aa=[a]; a[:x]=aa; b={}; bb=[b]; b[:x]=bb; a.eql?(b) && a.hash==b.hash && aa.hash==bb.hash && {aa=>42}[bb]==42",
        "a=[]; a<<a; b=[]; b<<b; h={:x=>a}; j={:x=>[b]}; h.eql?(j) && h.hash==j.hash",
        "a={}.compare_by_identity; a[a]=42; a.hash==a.hash && a.eql?(a)",
        "a={:a=>1,:b=>2}; a.delete(:a); a[:a]=1; b={:a=>1,:b=>2}; a.eql?(b) && a.hash==b.hash",
        "begin; {}.hash(1); false; rescue ArgumentError; true; end",
        "begin; {}.eql?; false; rescue ArgumentError; true; end"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { hs_true(&scope,cases[i],NULL); hs_idle(s); hs_collect(s,&t); }
    hs_true(&scope,"class HSBypass < Hash; def [](k); raise('index called'); end; def key?(k); raise('key called'); end; def default(k); raise('default called'); end; def size(); 99; end; def each(); raise('each called'); end; end; b=HSBypass.new; b[:x]=42; a={:x=>42}; a==b && a.eql?(b) && a.hash==b.hash && ({:y=>nil}==b)==false",NULL);
    hs_true(&scope,"class Hash; def ==(x); false; end; end; a={:x=>1}; b={:x=>1}; a.eql?(b) && (a===b)==false",NULL);
    hs_close(&t,&scope);
}
typedef struct hs_native { rb_handle binding; const char *action; unsigned calls,relocate; } hs_native;
static rb_status hs_reenter(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *context) {
    hs_native *n=context; rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status; const char *action=n->action;
    (void)self; (void)argc; (void)args; ++n->calls; n->action=NULL;
    if (n->relocate) {
        --n->relocate; status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
        if (status!=RB_OK) return status;
    }
    rb_collect(s);
    return action ? rb_eval(scope,action,strlen(action),&n->binding,out) : rb_handle_push(scope,RB_TRUE,out);
}
static void hs_callbacks(void) {
    unsigned i,mode;
    static const struct { const char *action; int error,result; } cases[]={
        {"a[:new]=3",1,0},{"b[:new]=3",0,1},{"a.clear",0,1},{"b.clear",0,0},
        {"a.delete(:y)",0,1},{"b.delete(:y)",0,0},{"a[:x]=99",0,1},{"b[:x]=99",0,1},
        {"a.rehash",1,0},{"b.rehash",0,1},{"a.compare_by_identity",1,0},{"b.compare_by_identity",0,1},
        {"raise('callback')",1,0}
    };
    for (mode=0;mode<3;++mode) for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        hs_tracker t={0}; rb_handle_scope scope; rb_state *s=hs_open(&t,&scope); hs_native native={0};
        rb_handle binding,a,b,out; rb_status status;
        HS(rb_define_native(s,"hs_reenter",hs_reenter,&native)==RB_OK);
        binding=hs_eval(&scope,"class HSCallback; def ==(x); hs_reenter; true; end; def eql?(x); hs_reenter; true; end; def hash(); hs_reenter; 7; end; end; a={:x=>HSCallback.new,:y=>2}; b={:x=>HSCallback.new,:y=>2}; binding",NULL);
        a=hs_eval(&scope,"a",&binding); b=hs_eval(&scope,"b",&binding); native.binding=binding;
        native.action=cases[i].action; native.relocate=3;
        status=rb_call(&scope,a,mode==2 ? "hash" : mode ? "eql?" : "==",mode==2 ? 0u : 1u,mode==2 ? NULL : &b,&out);
        HS(status==(cases[i].error ? RB_EXCEPTION : RB_OK));
        if (!cases[i].error && mode!=2) HS(hs_value(&scope,out)==(cases[i].result ? RB_TRUE : RB_FALSE));
        HS(!hs_hash(&scope,a)->iterators && !hs_hash(&scope,b)->iterators && native.calls);
        hs_idle(s); hs_collect(s,&t); hs_number(&scope,"a[:after]=42",&binding,42); hs_close(&t,&scope);
    }
}
static void hs_retention(void) {
    hs_tracker t={0}; rb_handle_scope scope; rb_state *s=hs_open(&t,&scope); rb_handle binding,a,b,park;
    binding=hs_eval(&scope,"class HSPause; def ==(x); local=true; Fiber.yield(binding); local; end; end; a={:x=>HSPause.new,:y=>2}; b={:x=>HSPause.new,:y=>2}; n=0; done=0; reader=proc {n}; f=Fiber.new {begin; result=a==b; n=n+2; result; ensure; done=9; end}; binding",NULL);
    a=hs_eval(&scope,"a",&binding); b=hs_eval(&scope,"b",&binding); park=hs_eval(&scope,"f.resume",&binding);
    HS(hs_hash(&scope,a)->iterators==1 && !hs_hash(&scope,b)->iterators);
    (void)hs_eval(&scope,"local=false",&park); (void)hs_eval(&scope,"n=40; b[:new]=3",&binding); hs_collect(s,&t);
    hs_true(&scope,"f.resume==false",&binding); hs_number(&scope,"reader.call",&binding,42); hs_number(&scope,"done",&binding,9);
    HS(!hs_hash(&scope,a)->iterators);
    binding=hs_eval(&scope,"class HSProbePause; def hash(); 7; end; def eql?(x); local=true; Fiber.yield(binding); local; end; end; a={HSProbePause.new=>42}; b={HSProbePause.new=>42}; f=Fiber.new {a.eql?(b)}; binding",NULL);
    park=hs_eval(&scope,"f.resume",&binding); (void)hs_eval(&scope,"b.clear",&binding); hs_collect(s,&t);
    hs_true(&scope,"f.resume==false",&binding); hs_true(&scope,"local",&park);
    binding=hs_eval(&scope,"class HSPauseCode; def to_int(); local=7; Fiber.yield(binding); local; end; end; class HSPauseHash; def hash(); HSPauseCode.new; end; end; h={:x=>HSPauseHash.new}; f=Fiber.new {h.hash}; binding",NULL);
    park=hs_eval(&scope,"f.resume",&binding); (void)hs_eval(&scope,"local=19",&park); hs_collect(s,&t);
    (void)hs_eval(&scope,"result=f.resume; class HSPauseHash; def hash(); 19; end; end",&binding);
    hs_true(&scope,"result==h.hash",&binding);
    binding=hs_eval(&scope,"class HSHashPause; def hash(); local=7; Fiber.yield(binding); local; end; end; h={:x=>HSHashPause.new}; f=Fiber.new {h.hash}; binding",NULL);
    park=hs_eval(&scope,"f.resume",&binding); (void)hs_eval(&scope,"local=19",&park); (void)hs_eval(&scope,"h.clear",&binding); hs_collect(s,&t);
    (void)hs_eval(&scope,"result=f.resume; class HSHashPause; def hash(); 19; end; end",&binding);
    hs_true(&scope,"result=={:x=>HSHashPause.new}.hash && h.empty?",&binding);
    hs_close(&t,&scope);
}
static void hs_pair_snapshot(void) {
    hs_tracker t={0}; rb_handle_scope scope; rb_state *s=hs_open(&t,&scope); hs_native native={0}; rb_handle binding;
    HS(rb_define_native(s,"hs_reenter",hs_reenter,&native)==RB_OK);
    binding=hs_eval(&scope,"class HSSnapshotKey; def hash(); hs_reenter; 7; end; end; class HSOld; def hash(); 19; end; end; class HSNew; def hash(); 42; end; end; key=HSSnapshotKey.new; a={key=>HSOld.new}; replacement=HSNew.new; expected=a.hash; binding",NULL);
    native.binding=binding; native.action="a[key]=replacement; hs_reenter"; native.relocate=3;
    hs_true(&scope,"a.hash==expected && a[key]==replacement",&binding); hs_collect(s,&t);
    hs_close(&t,&scope);
}
static void hs_work_and_limits(void) {
    hs_tracker t={0}; rb_handle_scope scope; rb_state *s=hs_open(&t,&scope); rb_handle a,b,args[2],out; unsigned i;
    uint64_t before;
    a=hs_eval(&scope,"{}",NULL); b=hs_eval(&scope,"{}",NULL); args[1]=hs_root(&scope,rb_fixnum(42));
    for (i=0;i<514;++i) { args[0]=hs_root(&scope,rb_fixnum(i)); (void)hs_call(&scope,a,"[]=",2,args); }
    for (i=0;i<513;++i) { args[0]=hs_root(&scope,rb_fixnum(i)); (void)hs_call(&scope,a,"delete",1,args); }
    args[0]=hs_root(&scope,rb_fixnum(513)); (void)hs_call(&scope,b,"[]=",2,args);
    before=s->instructions; HS(hs_value(&scope,hs_call(&scope,a,"eql?",1,&b))==RB_TRUE); HS(s->instructions>before+4);
    HS(hs_value(&scope,hs_call(&scope,a,"hash",0,NULL))==hs_value(&scope,hs_call(&scope,b,"hash",0,NULL)));
    hs_hash(&scope,a)->iterators=UINT32_MAX;
    HS(rb_call(&scope,a,"hash",0,NULL,&out)==RB_EXCEPTION);
    HS(rb_header_of(hs_value(&scope,out))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_RANGE_ERROR]));
    HS(rb_call(&scope,a,"==",1,&b,&out)==RB_EXCEPTION && hs_hash(&scope,a)->iterators==UINT32_MAX);
    hs_hash(&scope,a)->iterators=0;
    /* Deep Hash containers cross the 64-frame recursion-scan budget. */
    for (i=0;i<96;++i) {
        rb_handle aa=hs_eval(&scope,"{}",NULL),bb=hs_eval(&scope,"{}",NULL);
        args[0]=hs_root(&scope,rb_fixnum(0)); args[1]=a; (void)hs_call(&scope,aa,"[]=",2,args);
        args[1]=b; (void)hs_call(&scope,bb,"[]=",2,args); a=aa; b=bb;
    }
    hs_collect(s,&t); HS(hs_value(&scope,hs_call(&scope,a,"eql?",1,&b))==RB_TRUE);
    HS(hs_value(&scope,hs_call(&scope,a,"hash",0,NULL))==hs_value(&scope,hs_call(&scope,b,"hash",0,NULL)));
    hs_close(&t,&scope);
}
static size_t hs_fault(unsigned mode, size_t fail) {
    hs_tracker t={0}; rb_handle_scope scope; rb_state *s=hs_open(&t,&scope); hs_native native={0};
    rb_handle binding,a,held,park,p,out; size_t start,calls; rb_status status;
    HS(rb_define_native(s,"hs_reenter",hs_reenter,&native)==RB_OK);
    binding=hs_eval(&scope,"class HSFaultCode; def to_int(); hs_reenter; 7; end; end; class HSFaultKey; def hash(); HSFaultCode.new; end; def eql?(x); hs_reenter; true; end; end; "
        "class HSFaultValue; def ==(x); 'equal'+'!'; hs_reenter; true; end; def eql?(x); 'eql'+'!'; hs_reenter; true; end; def hash(); HSFaultCode.new; end; end; "
        "class HSHeld; def hash(); local=7; Fiber.yield(binding); local; end; end; a={HSFaultKey.new=>HSFaultValue.new}; b={HSFaultKey.new=>HSFaultValue.new}; "
        "held={:held=>HSHeld.new}; n=0; done=0; finished=0; reader=proc {n}; f=Fiber.new {begin; held.hash; n=n+2; ensure; finished=9; end}; binding",NULL);
    a=hs_eval(&scope,"a",&binding); held=hs_eval(&scope,"held",&binding); park=hs_eval(&scope,"f.resume",&binding);
    p=hs_eval(&scope,mode==2 ? "proc {begin; a.hash; ensure; done=7; end}" : mode ? "proc {begin; a.eql?(b); ensure; done=7; end}" : "proc {begin; a==b; ensure; done=7; end}",&binding);
    hs_collect(s,&t); native.relocate=3; start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    HS(status==(fail ? RB_OOM : RB_OK)); hs_idle(s); hs_collect(s,&t); t.deny=0;
    HS(!hs_hash(&scope,a)->iterators && hs_hash(&scope,held)->iterators==1);
    (void)hs_call(&scope,p,"call",0,NULL); hs_number(&scope,"done",&binding,7); hs_number(&scope,"finished",&binding,0);
    (void)hs_eval(&scope,"n=40",&binding); (void)hs_eval(&scope,"local=19",&park); hs_collect(s,&t);
    (void)hs_eval(&scope,"f.resume",&binding); hs_number(&scope,"reader.call",&binding,42); hs_number(&scope,"finished",&binding,9);
    HS(!hs_hash(&scope,held)->iterators); hs_close(&t,&scope); return calls;
}
void rb_test_hash_structure(void) {
    size_t i,n,total=0; unsigned mode;
    hs_semantics(); hs_callbacks(); hs_retention(); hs_pair_snapshot(); hs_work_and_limits();
    for (mode=0;mode<3;++mode) { n=hs_fault(mode,0); total+=n; for (i=1;i<=n;++i) (void)hs_fault(mode,i); }
    printf("Hash structural equality/hash, mixed cycles, private probes, retained Binding and %zu persistent failure checks: passed\n",total);
}
