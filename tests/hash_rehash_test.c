#include "../src/rb_internal.h"
#include <stdio.h>

/* Pinned reference observations: spec/reference_hash_rehash.rb.
 * Relocation, bounded scans and retained-graph OOM recovery are C fixtures. */
#define HR(c) do { if (!(c)) { fprintf(stderr,"%s:%d: Hash rebuild: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union hr_allocation { rb_test_alignment align; size_t bytes; } hr_allocation;
typedef struct hr_tracker { size_t bytes,calls,deny; int no_alloc; } hr_tracker;
static void *hr_alloc(void *context, void *old, size_t before, size_t after) {
    hr_tracker *t=context; hr_allocation *a=old ? (hr_allocation *)old-1 : NULL,*b;
    HR(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    HR(!t->no_alloc); ++t->calls; if (t->deny && t->calls>=t->deny) return NULL;
    b=malloc(sizeof(*b)+after); HR(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *hr_open(hr_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={hr_alloc,t,32u*1024u*1024u};
    HR(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; HR(rb_scope_open(s,scope)==RB_OK); return s;
}
static rb_value hr_value(rb_handle_scope *scope, rb_handle h) { rb_value v; HR(rb_handle_get(scope,h,&v)==RB_OK); return v; }
static rb_handle hr_root(rb_handle_scope *scope, rb_value v) { rb_handle h; HR(rb_handle_push(scope,v,&h)==RB_OK); return h; }
static rb_hash *hr_hash(rb_handle_scope *scope, rb_handle h) { return (rb_hash *)rb_header_of(hr_value(scope,h)); }
static void hr_collect(rb_state *s, hr_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void hr_idle(rb_state *s) {
    HR(s->current==s->main_fiber && s->current->status==RB_FIBER_RUNNING);
    HR(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    HR(!s->current->open_upvalues && s->current->transfer.kind==RB_X_NONE && s->current->handled_exception==RB_NIL);
}
static void hr_close(hr_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; hr_idle(s); HR(t->bytes==s->gc.allocated_bytes);
    HR(rb_scope_close(scope)==RB_OK); rb_close(s); HR(!t->bytes);
}
static rb_handle hr_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h; rb_status status=rb_eval(scope,source,strlen(source),binding,&h);
    if (status!=RB_OK) fprintf(stderr,"Hash rebuild status %u: %s\n",(unsigned)status,source);
    HR(status==RB_OK); return h;
}
static void hr_true(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    if (hr_value(scope,hr_eval(scope,source,binding))!=RB_TRUE) { fprintf(stderr,"Hash rebuild false: %s\n",source); HR(0); }
}
static void hr_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle h=hr_eval(scope,source,binding); int64_t n; HR(rb_get_integer(scope,h,&n)==RB_OK && n==expected);
}
static rb_handle hr_call(rb_handle_scope *scope, rb_handle self, const char *method, unsigned argc, const rb_handle *args) {
    rb_handle h; HR(rb_call(scope,self,method,argc,args,&h)==RB_OK); return h;
}
static void hr_semantics(void) {
    hr_tracker t={0}; rb_handle_scope scope; rb_state *s=hr_open(&t,&scope); unsigned i;
    static const char *const cases[]={
        "h={}; h.rehash==h && h.compare_by_identity?==false && h.compare_by_identity==h && h.compare_by_identity?",
        "a=[1]; h={a=>42}; a<<2; h.rehash==h && h[[1,2]]==42 && h.keys[0]==a",
        "a=[1]; b=[1,2]; h={a=>1,b=>42}; a<<2; h.rehash; h.size==1 && h.keys[0]==a && h.values==[42]",
        "a=[]; a<<a; b=[]; b<<b; h={a=>42}; h.rehash; h[b]==42",
        "h=Hash.new(7); h[:a]=1; h.rehash; h.compare_by_identity; h[:missing]==7 && h.default_proc==nil",
        "h=Hash.new {|hash,key| hash[key]=42}; h.rehash; h.compare_by_identity; h[:missing]==42",
        "a='key'; b='key'; h={}; h.compare_by_identity; h[a]=1; h[b]=42; h.size==2 && h[a]==1 && h[b]==42 && h['key']==nil && h.keys[0].frozen?==false",
        "a=[1]; b=[1]; h={}.compare_by_identity; h[a]=1; h[b]=42; a<<2; h.rehash; h.size==2 && h[a]==1 && h[b]==42",
        "a='key'; h={a=>1}; stored=h.keys[0]; h.compare_by_identity; h[a]==nil && h[stored]==1 && stored.frozen?",
        "class HRPoison; def hash(); raise('hash called'); end; def eql?(o); raise('eql called'); end; end; a=HRPoison.new; b=HRPoison.new; h={}.compare_by_identity; h[a]=1; h[b]=42; h.rehash; h[a]==1 && h[b]==42 && h.delete(a)==1 && h.key?(b) && h.key?(a)==false",
        "h={nil=>1,false=>2,true=>3,:a=>4,1=>5,1.0=>6}; h.compare_by_identity; h.rehash; h.size==6 && h.values==[1,2,3,4,5,6] && h[1]==5 && h[1.0]==6",
        "h={}.compare_by_identity; h[:a]=1; h.clear; h.rehash; h.compare_by_identity? && h.empty?",
        "h={:a=>1}; e=h.each; h.rehash; e.next==[:a,1]",
        "h={:a=>1}; begin; h.each {h.rehash}; false; rescue RuntimeError=>e; h[:b]=2; e.message=='rehash during iteration'; end",
        "h={:a=>1}; begin; h.each {h.compare_by_identity}; false; rescue RuntimeError=>e; h[:b]=2; e.message=='compare_by_identity during iteration' && h.compare_by_identity?==false; end",
        "h={:a=>1}.compare_by_identity; h.each {h.compare_by_identity}; begin; h.each {h.rehash}; false; rescue RuntimeError=>e; e.message=='rehash during iteration'; end",
        "h={:a=>1}; e=h.each; e.next; h.clear; begin; h.rehash; false; rescue RuntimeError; true; end",
        "h={:a=>1}; h.delete(:a); h.rehash; h[:b]=42; h.keys==[:b]",
        "class HRCode; def to_int(); 19; end; end; class HRConvert; def hash(); HRCode.new; end; end; a=HRConvert.new; h={a=>42}; h.rehash; h[a]==42",
        "class HRBad; def hash(); 7; end; end; h={HRBad.new=>1}; class HRBad; def hash(); 'bad'; end; end; begin; h.rehash; false; rescue TypeError; h.values==[1]; end",
        "class HRBadCode; def to_int(); 'bad'; end; end; class HRBad2; def hash(); 7; end; end; h={HRBad2.new=>1}; class HRBad2; def hash(); HRBadCode.new; end; end; begin; h.rehash; false; rescue TypeError; h.values==[1]; end",
        "class HRChild < Hash; end; h=HRChild.new; h[:a]=42; h.rehash==h && h.compare_by_identity==h && h[:a]==42",
        "begin; {}.rehash(1); false; rescue ArgumentError; true; end",
        "begin; {}.compare_by_identity(1); false; rescue ArgumentError; true; end",
        "begin; {}.compare_by_identity?(1); false; rescue ArgumentError; true; end"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { hr_true(&scope,cases[i],NULL); hr_idle(s); hr_collect(s,&t); }
    hr_true(&scope,"class Hash; def []=(k,v); raise('setter called'); end; end; h={:a=>42}; h.rehash; h.compare_by_identity; h[:a]==42",NULL);
    hr_close(&t,&scope);
}
typedef struct hr_native { rb_handle binding; const char *action; unsigned calls; } hr_native;
static rb_status hr_reenter(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *context) {
    hr_native *n=context; rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status; const char *action=n->action;
    (void)self; (void)argc; (void)args; ++n->calls; n->action=NULL;
    status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status!=RB_OK) return status;
    rb_collect(s);
    return action ? rb_eval(scope,action,strlen(action),&n->binding,out) : rb_handle_push(scope,RB_TRUE,out);
}
static void hr_callbacks(void) {
    hr_tracker t={0}; rb_handle_scope scope; rb_state *s=hr_open(&t,&scope); hr_native n={0}; rb_handle b,h,out;
    unsigned i;
    static const struct { const char *action,*check; int error; } cases[]={
        {"h.clear","h.values==[1]",0},
        {"h.delete(b)","h.values==[1]",0},
        {"h[b]=42","h.values==[1,42]",0},
        {"h[a]=42","h.values==[1,2]",0},
        {"h.delete(a)","h.values==[1,2]",0},
        {"h[:new]=3","h.values==[1,2]",1},
        {"h.rehash","h.values==[1,2]",1},
        {"h.compare_by_identity","h.values==[1,2] && h.compare_by_identity?==false",1},
        {"h[b]=42; raise('stop')","h.values==[1,42]",1},
        {"h.clear; raise('stop')","h.empty?",1}
    };
    HR(rb_define_native(s,"hr_reenter",hr_reenter,&n)==RB_OK);
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        if (i) { memset(&t,0,sizeof(t)); memset(&n,0,sizeof(n)); s=hr_open(&t,&scope);
            HR(rb_define_native(s,"hr_reenter",hr_reenter,&n)==RB_OK); }
        b=hr_eval(&scope,"class HRA; def hash(); 1; end; end; class HRB; def hash(); 2; end; end; a=HRA.new; b=HRB.new; h={a=>1,b=>2}; binding",NULL);
        n.binding=b; n.action=cases[i].action;
        (void)hr_eval(&scope,"class HRA; def hash(); hr_reenter; 1; end; end",NULL);
        h=hr_eval(&scope,"h",&b);
        HR(rb_call(&scope,h,"rehash",0,NULL,&out)==(cases[i].error ? RB_EXCEPTION : RB_OK));
        HR(!hr_hash(&scope,h)->iterators); hr_collect(s,&t); hr_true(&scope,cases[i].check,&b);
        hr_close(&t,&scope);
    }
    memset(&t,0,sizeof(t)); memset(&n,0,sizeof(n)); s=hr_open(&t,&scope);
    HR(rb_define_native(s,"hr_reenter",hr_reenter,&n)==RB_OK);
    b=hr_eval(&scope,"class HRA; def hash(); 1; end; def eql?(o); raise('wrong direction'); end; end; class HRB; def hash(); 2; end; end; a=HRA.new; b=HRB.new; h={a=>1,b=>2}; binding",NULL);
    n.binding=b; n.action="h.clear";
    hr_true(&scope,"class HRB; def hash(); 1; end; def eql?(o); hr_reenter; true; end; end; h.rehash; h.size==1 && h.keys[0]==a && h.values==[2]",&b);
    b=hr_eval(&scope,"h={:a=>1}; binding",NULL); n.binding=b; n.action="h.compare_by_identity";
    hr_true(&scope,"class HRMode; def hash(); hr_reenter; 7; end; end; key=HRMode.new; h[key]=42; h.compare_by_identity? && h[key]==42 && h.size==2",&b);
    b=hr_eval(&scope,"class HRStored; def hash(); 7; end; end; h={HRStored.new=>1}; binding",NULL); n.binding=b; n.action="h.compare_by_identity";
    hr_true(&scope,"class HRQuery; def hash(); 7; end; def eql?(x); hr_reenter; true; end; end; begin; h[HRQuery.new]=42; false; rescue RuntimeError=>e; e.message=='hash representation was changed during iteration' && h.compare_by_identity? && h.size==1; end",&b);
    HR(n.calls); hr_close(&t,&scope);
}
static void hr_retention(void) {
    hr_tracker t={0}; rb_handle_scope scope; rb_state *s=hr_open(&t,&scope); rb_handle b,h,park;
    b=hr_eval(&scope,"class HRPause; def hash(); 7; end; end; key=HRPause.new; h={key=>1,:b=>2}; n=0; done=0; reader=proc {n}; f=Fiber.new {begin; h.rehash; n=n+2; ensure; done=9; end}; binding",NULL);
    (void)hr_eval(&scope,"class HRPause; def hash(); local=7; Fiber.yield(binding); local; end; end",NULL);
    h=hr_eval(&scope,"h",&b); park=hr_eval(&scope,"f.resume",&b); HR(hr_hash(&scope,h)->iterators==1);
    (void)hr_eval(&scope,"local=19",&park); (void)hr_eval(&scope,"n=40; h[:b]=42",&b); hr_collect(s,&t);
    hr_true(&scope,"begin; h[:c]=3; false; rescue RuntimeError; true; end",&b);
    (void)hr_eval(&scope,"f.resume",&b); HR(!hr_hash(&scope,h)->iterators);
    hr_number(&scope,"reader.call",&b,42); hr_number(&scope,"done",&b,9);
    hr_true(&scope,"class HRPause; def hash(); 19; end; end; h[key]==1 && h[:b]==42",&b);
    b=hr_eval(&scope,"class HREqualA; def hash(); 1; end; end; class HREqualB; def hash(); 2; end; end; a=HREqualA.new; b=HREqualB.new; h={a=>1,b=>2}; f=Fiber.new {h.rehash}; binding",NULL);
    (void)hr_eval(&scope,"class HREqualB; def hash(); 1; end; def eql?(x); local=true; Fiber.yield(binding); local; end; end",NULL);
    park=hr_eval(&scope,"f.resume",&b); (void)hr_eval(&scope,"local=false",&park); (void)hr_eval(&scope,"h.clear",&b); hr_collect(s,&t);
    (void)hr_eval(&scope,"f.resume",&b); hr_true(&scope,"h.keys==[a,b] && h.values==[1,2]",&b);
    b=hr_eval(&scope,"class HRToInt; def to_int(); local=7; Fiber.yield(binding); local; end; end; class HRHashInt; def hash(); 1; end; end; key=HRHashInt.new; h={key=>42}; f=Fiber.new {h.rehash}; binding",NULL);
    (void)hr_eval(&scope,"class HRHashInt; def hash(); HRToInt.new; end; end",NULL);
    park=hr_eval(&scope,"f.resume",&b); (void)hr_eval(&scope,"local=19",&park); hr_collect(s,&t);
    (void)hr_eval(&scope,"f.resume",&b); hr_true(&scope,"class HRHashInt; def hash(); 19; end; end; h[key]==42",&b);
    b=hr_eval(&scope,"class HRLook; def hash(); 7; end; def eql?(x); Fiber.yield(:query); true; end; end; stored=Object.new; h={}; binding",NULL);
    (void)hr_eval(&scope,"stored=HRLook.new; h[stored]=1; query=HRLook.new; f=Fiber.new {h[query]}",&b);
    (void)hr_eval(&scope,"f.resume",&b); (void)hr_eval(&scope,"h.rehash; h[stored]=42",&b); hr_collect(s,&t);
    (void)hr_eval(&scope,"class HRLook; def eql?(x); true; end; end",NULL); hr_number(&scope,"f.resume",&b,42);
    hr_close(&t,&scope);
}
static void hr_storage(void) {
    hr_tracker t={0}; rb_handle_scope scope; rb_state *s=hr_open(&t,&scope); rb_handle h,args[2],key,keys;
    unsigned i; uint64_t before; rb_table *old; rb_hash *hash; rb_string *str;
    h=hr_eval(&scope,"{}",NULL); args[1]=hr_root(&scope,rb_fixnum(42));
    for (i=0;i<514;++i) { args[0]=hr_root(&scope,rb_fixnum(i)); (void)hr_call(&scope,h,"[]=",2,args); }
    before=s->instructions; (void)hr_call(&scope,h,"compare_by_identity",0,NULL); HR(s->instructions>before+8);
    for (i=0;i<512;++i) { args[0]=hr_root(&scope,rb_fixnum(i)); (void)hr_call(&scope,h,"delete",1,args); }
    hash=hr_hash(&scope,h); old=hash->table; HR(old->used==514 && old->capacity>=514);
    before=s->instructions; (void)hr_call(&scope,h,"rehash",0,NULL);
    HR(s->instructions>before+4 && hash->table!=old && hash->table->used==2 && hash->table->capacity==4);
    keys=hr_call(&scope,h,"keys",0,NULL); HR(((rb_array *)rb_header_of(hr_value(&scope,keys)))->items[0]==rb_fixnum(512));
    hr_collect(s,&t); hash->table->mutation=UINT64_MAX; (void)hr_call(&scope,h,"rehash",0,NULL);
    args[0]=hr_root(&scope,rb_fixnum(514)); (void)hr_call(&scope,h,"[]=",2,args);
    h=hr_eval(&scope,"{}.compare_by_identity",NULL); key=hr_root(&scope,rb_string_new(s,"abc",3)); args[0]=key;
    (void)hr_call(&scope,h,"[]=",2,args); str=(rb_string *)rb_header_of(hr_value(&scope,key)); str->bytes[0]='z';
    HR(hr_value(&scope,hr_call(&scope,h,"[]",1,&key))==rb_fixnum(42));
    keys=hr_call(&scope,h,"keys",0,NULL); HR(((rb_array *)rb_header_of(hr_value(&scope,keys)))->items[0]==hr_value(&scope,key));
    HR(!(str->h.flags & RB_OBJ_FROZEN)); hr_close(&t,&scope);
}
static void hr_numeric_identity(void) {
    hr_tracker t={0}; rb_handle_scope scope; rb_state *s=hr_open(&t,&scope); rb_handle h,args[2],other;
    static const uint64_t bits[]={0,RB_SIGN,UINT64_C(0x3000000000000000),UINT64_C(0x3000000000000001),
        UINT64_C(0xb000000000000000),UINT64_C(0x3ff8000000000000),UINT64_C(0x4fffffffffffffff),
        UINT64_C(0x5000000000000000),1,UINT64_C(0x7ff0000000000000),UINT64_C(0x7ff8000000000042)};
    unsigned i;
    for (i=0;i<sizeof(bits)/sizeof(*bits);++i) {
        rb_value immediate; int same=bits[i]!=RB_SIGN && bits[i]!=UINT64_C(0x3000000000000000) && rb_try_flonum_bits(bits[i],&immediate);
        h=hr_eval(&scope,"{}.compare_by_identity",NULL);
        args[0]=hr_root(&scope,rb_float_new(s,bits[i])); other=hr_root(&scope,rb_float_new(s,bits[i]));
        HR((hr_value(&scope,args[0])==hr_value(&scope,other))==same);
        args[1]=hr_root(&scope,rb_fixnum(1)); (void)hr_call(&scope,h,"[]=",2,args);
        args[0]=other; args[1]=hr_root(&scope,rb_fixnum(42)); (void)hr_call(&scope,h,"[]=",2,args);
        (void)hr_call(&scope,h,"rehash",0,NULL); hr_collect(s,&t);
        HR(hr_value(&scope,hr_call(&scope,h,"size",0,NULL))==rb_fixnum(same ? 1 : 2));
        HR(hr_value(&scope,hr_call(&scope,h,"[]",1,&other))==rb_fixnum(42));
    }
    hr_true(&scope,"a=18446744073709551615; b=a+1; c=a+1; h={}.compare_by_identity; h[b]=1; h[c]=42; h.rehash; h.size==2 && h[b]==1 && h[c]==42",NULL);
    hr_close(&t,&scope);
}
static size_t hr_fault(unsigned mode, size_t fail) {
    hr_tracker t={0}; rb_handle_scope scope; rb_state *s=hr_open(&t,&scope); hr_native n={0};
    rb_handle b,h,held,park,p,out; rb_table *original; rb_status status; size_t start,calls;
    HR(rb_define_native(s,"hr_reenter",hr_reenter,&n)==RB_OK);
    b=hr_eval(&scope,"class HRFaultA; def hash(); 1; end; end; class HRFaultB; def hash(); 2; end; end; class HRPark; def hash(); 7; end; end; "
        "a=HRFaultA.new; b=HRFaultB.new; h={a=>1,b=>42}; held={HRPark.new=>1}; n=0; done=0; finished=0; reader=proc {n}; "
        "f=Fiber.new {begin; held.rehash; n=n+2; ensure; finished=9; end}; binding",NULL);
    (void)hr_eval(&scope,"class HRPark; def hash(); local=7; Fiber.yield(binding); local; end; end",NULL);
    park=hr_eval(&scope,"f.resume",&b); h=hr_eval(&scope,"h",&b); held=hr_eval(&scope,"held",&b);
    if (mode==2) (void)hr_call(&scope,h,"compare_by_identity",0,NULL);
    (void)hr_eval(&scope,"class HRFaultCode; def to_int(); hr_reenter; 1; end; end; "
        "class HRFaultA; def hash(); HRFaultCode.new; end; end; "
        "class HRFaultB; def hash(); HRFaultCode.new; end; def eql?(o); 'allocation'+'!'; hr_reenter; true; end; end",NULL);
    p=hr_eval(&scope,mode==1 ? "proc {begin; h.compare_by_identity; ensure; done=7; end}" : "proc {begin; h.rehash; ensure; done=7; end}",&b);
    hr_collect(s,&t); original=hr_hash(&scope,h)->table; start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    HR(status==(fail ? RB_OOM : RB_OK)); hr_idle(s);
    HR(!hr_hash(&scope,h)->iterators && hr_hash(&scope,held)->iterators==1);
    if (fail) HR(hr_hash(&scope,h)->table==original && hr_hash(&scope,h)->flags==(mode==2 ? RB_HASH_IDENTITY : 0u));
    hr_collect(s,&t); t.deny=0;
    (void)hr_call(&scope,p,"call",0,NULL); hr_true(&scope,mode ? "h.size==2 && h[a]==1 && h[b]==42 && h.compare_by_identity?" : "h.size==1 && h.keys[0]==a && h[a]==42",&b);
    hr_number(&scope,"done",&b,7); hr_number(&scope,"finished",&b,0); (void)hr_eval(&scope,"n=40",&b);
    (void)hr_eval(&scope,"local=19",&park); hr_collect(s,&t); (void)hr_eval(&scope,"f.resume",&b);
    HR(!hr_hash(&scope,held)->iterators); hr_number(&scope,"reader.call",&b,42); hr_number(&scope,"finished",&b,9);
    hr_close(&t,&scope); return calls;
}
void rb_test_hash_rehash(void) {
    size_t i,n,total=0; unsigned mode;
    hr_semantics(); hr_callbacks(); hr_retention(); hr_storage(); hr_numeric_identity();
    for (mode=0;mode<3;++mode) { n=hr_fault(mode,0); total+=n; for (i=1;i<=n;++i) (void)hr_fault(mode,i); }
    printf("Hash rehash/identity, snapshot callbacks, compaction, retained Binding and %zu persistent failure checks: passed\n",total);
}
