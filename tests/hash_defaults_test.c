#include "../src/rb_internal.h"
#include <stdio.h>

/* Pinned behavior: spec/reference_hash_defaults.rb. Compiler failure and
 * retained-graph relocation/OOM checks are independent C fixtures. */
#define HD(c) do { if (!(c)) { fprintf(stderr,"%s:%d: Hash defaults/fetch: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union hd_allocation { rb_test_alignment align; size_t bytes; } hd_allocation;
typedef struct hd_tracker { size_t bytes,calls,deny; int no_alloc,transient; } hd_tracker;
static void *hd_alloc(void *context, void *old, size_t before, size_t after) {
    hd_tracker *t=context; hd_allocation *a=old ? (hd_allocation *)old-1 : NULL,*b;
    HD(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    HD(!t->no_alloc); ++t->calls;
    if (t->deny && t->calls>=t->deny) { if (t->transient) t->deny=0; return NULL; }
    b=malloc(sizeof(*b)+after); HD(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *hd_open(hd_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={hd_alloc,t,32u*1024u*1024u};
    HD(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; HD(rb_scope_open(s,scope)==RB_OK); return s;
}
static rb_value hd_value(rb_handle_scope *scope, rb_handle h) { rb_value v; HD(rb_handle_get(scope,h,&v)==RB_OK); return v; }
static rb_handle hd_root(rb_handle_scope *scope, rb_value v) { rb_handle h; HD(rb_handle_push(scope,v,&h)==RB_OK); return h; }
static void hd_collect(rb_state *s, hd_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void hd_idle(rb_state *s) {
    HD(s->current==s->main_fiber && s->current->status==RB_FIBER_RUNNING);
    HD(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    HD(!s->current->open_upvalues && s->current->transfer.kind==RB_X_NONE && s->current->handled_exception==RB_NIL);
}
static void hd_close(hd_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; hd_idle(s); HD(t->bytes==s->gc.allocated_bytes);
    HD(rb_scope_close(scope)==RB_OK); rb_close(s); HD(!t->bytes);
}
static rb_handle hd_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h; rb_status status=rb_eval(scope,source,strlen(source),binding,&h);
    if (status!=RB_OK) fprintf(stderr,"Hash defaults status %u: %s\n",(unsigned)status,source);
    HD(status==RB_OK); return h;
}
static void hd_true(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    if (hd_value(scope,hd_eval(scope,source,binding))!=RB_TRUE) { fprintf(stderr,"Hash defaults false: %s\n",source); HD(0); }
}
static void hd_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle h=hd_eval(scope,source,binding); int64_t n; HD(rb_get_integer(scope,h,&n)==RB_OK && n==expected);
}
static rb_handle hd_call(rb_handle_scope *scope, rb_handle self, const char *method, unsigned argc, const rb_handle *args) {
    rb_handle h; HD(rb_call(scope,self,method,argc,args,&h)==RB_OK); return h;
}
static void hd_semantics(void) {
    hd_tracker t={0}; rb_handle_scope scope; rb_state *s=hd_open(&t,&scope); unsigned i;
    static const char *const cases[]={
        "h={}; (h.default=42)==42 && h.default==42 && h.default_proc==nil && h[:x]==42 && h.empty?",
        "h=Hash.new {|hash,key| 7}; h.default=false; h[:x]==false && h.default_proc==nil",
        "h=Hash.new(7); p=proc {|hash,key| hash[key]=42}; (h.default_proc=p)==p && h.default==nil && h.default_proc==p && h[:x]==42 && h.size==1",
        "h=Hash.new(7); h.default_proc=nil; h.default==nil && h.default_proc==nil && h[:x]==nil",
        "h={}; h.default_proc=proc {|hash,key,extra| [hash==h,key,extra]}; h[:x]==[true,:x,nil] && h.default==nil",
        "class HDConvert; def to_proc(); proc {|h,k| 42}; end; end; h=Hash.new(7); x=HDConvert.new; (h.default_proc=x)==x && h[:x]==42 && h.default==nil",
        "h=Hash.new(7); begin; h.default_proc=Object.new; false; rescue TypeError; h.default==7 && h.default_proc==nil; end",
        "class HDBad; def to_proc(); nil; end; end; h=Hash.new(7); begin; h.default_proc=HDBad.new; false; rescue TypeError; h.default==7; end",
        "class HDBad2; def to_proc(); 42; end; end; h=Hash.new(7); begin; h.default_proc=HDBad2.new; false; rescue TypeError; h.default==7; end",
        "h={:a=>1}; h.each {h.default=42}; h.default==42 && h[:a]==1",
        "h={:a=>1}; h.each {h.default_proc=proc {|a,b| 42}}; h[:missing]==42",
        "h={:a=>nil,:b=>false,:c=>42}; h.fetch(:a,7)==nil && h.fetch(:b){99}==false && h.fetch(:c){raise('block')}==42",
        "h=Hash.new {|a,k| raise('default called')}; h.fetch(:x,42)==42 && h.fetch(:x){|k| k}==:x && h.empty?",
        "{}.fetch(:x,7){|k| 42}==42",
        "{}.fetch([40,2]){|a,b| a+b}==42",
        "{}.fetch(:x){break 42}==42 && {}.fetch(:x){next 42}==42",
        "def hd_return(); {}.fetch(:x){return 42}; 0; end; hd_return==42",
        "class HDEmpty; def hash(); raise('hash called'); end; end; {}.fetch(HDEmpty.new,42)==42",
        "a='key'; b='key'; h={}.compare_by_identity; h[a]=42; h.fetch(a)==42 && h.fetch(b,7)==7",
        "class HDChild < Hash; end; h=HDChild.new; h.default=7; h.default_proc=proc {|a,k| 42}; h[:x]==42 && h.fetch(:x,9)==9",
        "h={}; key=[1,2]; begin; h.fetch(key); false; rescue KeyError=>e; e.key==key && e.receiver==h && IndexError===e && e.exception('changed').key==key; end",
        "h={}; begin; raise('cause'); rescue=>original; begin; h.fetch(:x); false; rescue KeyError=>e; e.cause==original && e.key==:x; end; end",
        "begin; KeyError.new.key; false; rescue ArgumentError=>e; e.message=='no key is available'; end",
        "begin; KeyError.new.receiver; false; rescue ArgumentError=>e; e.message=='no receiver is available'; end",
        "begin; {}.fetch; false; rescue ArgumentError; true; end",
        "begin; {}.fetch(1,2,3); false; rescue ArgumentError; true; end",
        "class HDSetter; def value=(x); 99; end; end; o=HDSetter.new; (o.value=42)==42",
        "class HDPrivate; private; def value=(x); 99; end; public; def run(); self.value=42; end; end; HDPrivate.new.run==42",
        "class HDOrder; def value=(x); x; end; end; trace=[]; obj=HDOrder.new; recv=proc {trace<<1; obj}; rhs=proc {trace<<2; 42}; result=(recv.call.value=rhs.call); trace==[1,2] && result==42",
        "h={}; p=proc {h.default=42}; p.call; h[:x]==42 && ((h.default=40)+2)==42"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { hd_true(&scope,cases[i],NULL); hd_idle(s); hd_collect(s,&t); }
    hd_true(&scope,"class Proc; def call(); raise('call dispatched'); end; end; h={}; h.default_proc=proc {|a,k| 42}; h.default(:x)==42 && h.fetch(:x){42}==42",NULL);
    hd_true(&scope,"class Hash; def [](k); raise('index called'); end; def default(k); raise('default called'); end; end; {:x=>42}.fetch(:x)==42 && {}.fetch(:x,42)==42",NULL);
    hd_true(&scope,"class KeyError; def initialize(); raise('initializer called'); end; end; begin; {}.fetch(:x); false; rescue KeyError=>e; e.key==:x; end",NULL);
    hd_close(&t,&scope);
}
typedef struct hd_native { rb_handle binding; const char *action; unsigned calls,relocate; } hd_native;
static rb_status hd_reenter(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *context) {
    hd_native *n=context; rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status; const char *action=n->action;
    (void)self; (void)argc; (void)args; ++n->calls; n->action=NULL;
    if (n->relocate) { --n->relocate; status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
        if (status!=RB_OK) return status; }
    rb_collect(s);
    return action ? rb_eval(scope,action,strlen(action),&n->binding,out) : rb_handle_push(scope,RB_TRUE,out);
}
static void hd_callbacks_and_retention(void) {
    hd_tracker t={0}; rb_handle_scope scope; rb_state *s=hd_open(&t,&scope); hd_native native={0}; rb_handle b,h,x,converted,park,error;
    HD(rb_define_native(s,"hd_reenter",hd_reenter,&native)==RB_OK);
    b=hd_eval(&scope,"h=Hash.new(7); class HDNative; def to_proc(); hd_reenter; proc {|a,k| 42}; end; end; x=HDNative.new; binding",NULL);
    h=hd_eval(&scope,"h",&b); x=hd_eval(&scope,"x",&b); native.binding=b; native.action="h.default=9"; native.relocate=3;
    converted=hd_call(&scope,h,"default_proc=",1,&x);
    HD(rb_type(hd_value(&scope,converted),RB_T_PROC) && hd_value(&scope,converted)!=hd_value(&scope,x));
    hd_true(&scope,"h.default==nil && h[:x]==42",&b);
    native.action="h.default=19; raise('conversion')";
    HD(rb_call(&scope,h,"default_proc=",1,&x,&error)==RB_EXCEPTION); hd_number(&scope,"h.default",&b,19);
    b=hd_eval(&scope,"h=Hash.new(7); n=0; done=0; reader=proc {n}; class HDPause; def to_proc(); local=7; Fiber.yield(binding); proc {|a,k| local}; end; end; x=HDPause.new; f=Fiber.new {begin; h.default_proc=x; n=n+2; ensure; done=9; end}; binding",NULL);
    park=hd_eval(&scope,"f.resume",&b); hd_number(&scope,"h.default",&b,7);
    (void)hd_eval(&scope,"h.default=99; n=40",&b); (void)hd_eval(&scope,"local=42",&park); hd_collect(s,&t);
    (void)hd_eval(&scope,"f.resume",&b); hd_number(&scope,"reader.call",&b,42); hd_number(&scope,"h[:missing]",&b,42); hd_number(&scope,"done",&b,9);
    b=hd_eval(&scope,"h={}; n=0; done=0; reader=proc {n}; f=Fiber.new {begin; h.fetch([40,2]){|a,b| Fiber.yield(binding); n=n+a+b}; ensure; done=9; end}; binding",NULL);
    park=hd_eval(&scope,"f.resume",&b); (void)hd_eval(&scope,"a=1; b=1",&park); (void)hd_eval(&scope,"n=40; h.default=99",&b); hd_collect(s,&t);
    hd_number(&scope,"f.resume",&b,42); hd_number(&scope,"reader.call",&b,42); hd_number(&scope,"done",&b,9);
    b=hd_eval(&scope,"class HDKey; def hash(); 7; end; def eql?(x); Fiber.yield(:compare); true; end; end; key=HDKey.new; probe=HDKey.new; h={key=>1}; f=Fiber.new {h.fetch(probe,42)}; binding",NULL);
    (void)hd_eval(&scope,"f.resume",&b); (void)hd_eval(&scope,"h.clear",&b); hd_collect(s,&t); hd_number(&scope,"f.resume",&b,42);
    b=hd_eval(&scope,"h={}; key=[42]; saved=nil; begin; h.fetch(key); rescue KeyError=>e; saved=e.exception('copy'); end; h=nil; key=nil; binding",NULL);
    hd_collect(s,&t); hd_true(&scope,"saved.key==[42] && saved.receiver.empty?",&b);
    hd_close(&t,&scope);
}
static size_t hd_compile_fault(size_t fail, int transient) {
    hd_tracker t={0}; rb_handle_scope scope; rb_state *s=hd_open(&t,&scope); rb_code *code; rb_handle text;
    rb_status status; size_t start,calls; rb_value result;
    const char *source="class HDCompile; def value=(x); x+1; end; end; h={}; rhs=proc {40}; h.default=HDCompile.new.value=rhs.call; h.default+2";
    text=hd_root(&scope,rb_string_new(s,source,strlen(source))); hd_collect(s,&t); start=t.calls;
    t.transient=transient; if (fail) t.deny=start+fail;
    status=rb_compile_text(s,hd_value(&scope,text),NULL,&code); calls=t.calls-start;
    HD(status==(fail ? RB_OOM : RB_OK)); hd_collect(s,&t); t.deny=0;
    hd_number(&scope,source,NULL,42); result=hd_value(&scope,hd_eval(&scope,"binding",NULL)); HD(rb_type(result,RB_T_BINDING));
    hd_close(&t,&scope); return calls;
}
static void hd_syntax(void) {
    hd_tracker t={0}; rb_handle_scope scope; rb_state *s=hd_open(&t,&scope); rb_handle out; unsigned i;
    static const char *const malformed[]={
        "h.default=", "1+h.default=42", "h.default(1)=42", "h.default=1,2",
        "h.default=(42", "class HD; def value?=(x); x; end; end",
        "class HD; def value=(1); 42; end; end", "h.default_proc=proc {|x|"
    };
    for (i=0;i<sizeof(malformed)/sizeof(*malformed);++i) {
        HD(rb_eval(&scope,malformed[i],strlen(malformed[i]),NULL,&out)==RB_EXCEPTION);
        HD(rb_header_of(hd_value(&scope,out))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYNTAX_ERROR]));
        hd_idle(s); hd_collect(s,&t); hd_number(&scope,"h={}; h.default=42; h.default",NULL,42);
    }
    hd_close(&t,&scope);
}
static size_t hd_fault(unsigned mode, size_t fail) {
    hd_tracker t={0}; rb_handle_scope scope; rb_state *s=hd_open(&t,&scope); hd_native native={0};
    rb_handle b,h,p,park,out; size_t start,calls; rb_status status;
    HD(rb_define_native(s,"hd_reenter",hd_reenter,&native)==RB_OK);
    b=hd_eval(&scope,"h=Hash.new(7); n=0; done=0; finished=0; reader=proc {n}; held={}; f=Fiber.new {begin; held.fetch(:held){|key| local=2; Fiber.yield(binding); n=n+local}; ensure; finished=9; end}; "
        "class HDConvertFault; def to_proc(); hd_reenter; 'allocate'+'!'; proc {|a,k| 42}; end; end; x=HDConvertFault.new; binding",NULL);
    park=hd_eval(&scope,"f.resume",&b); h=hd_eval(&scope,"h",&b);
    p=hd_eval(&scope,mode==0 ? "proc {begin; h.default_proc=x; ensure; done=7; end}" :
        mode==1 ? "proc {begin; h.fetch('missing'+'key'); ensure; done=7; end}" :
        "proc {begin; h.fetch(:missing){hd_reenter; 'result'+'!'}; ensure; done=7; end}",&b);
    hd_collect(s,&t); native.relocate=3; start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    HD(status==(fail ? RB_OOM : mode==1 ? RB_EXCEPTION : RB_OK)); hd_idle(s); hd_collect(s,&t); t.deny=0;
    if (fail && mode==0) HD(((rb_hash *)rb_header_of(hd_value(&scope,h)))->default_value==rb_fixnum(7));
    status=rb_call(&scope,p,"call",0,NULL,&out); HD(status==(mode==1 ? RB_EXCEPTION : RB_OK));
    if (mode==1) { rb_handle receiver=hd_call(&scope,out,"receiver",0,NULL); HD(hd_value(&scope,receiver)==hd_value(&scope,h)); }
    if (!mode) hd_number(&scope,"h[:x]",&b,42);
    hd_number(&scope,"done",&b,7); hd_number(&scope,"finished",&b,0); (void)hd_eval(&scope,"n=40",&b);
    (void)hd_eval(&scope,"local=2",&park); hd_collect(s,&t); hd_number(&scope,"f.resume",&b,42);
    hd_number(&scope,"reader.call",&b,42); hd_number(&scope,"finished",&b,9); hd_close(&t,&scope); return calls;
}
void rb_test_hash_defaults(void) {
    size_t i,n,total=0,compiler; unsigned mode;
    hd_semantics(); hd_callbacks_and_retention(); hd_syntax(); compiler=hd_compile_fault(0,0);
    for (i=1;i<=compiler;++i) { (void)hd_compile_fault(i,0); (void)hd_compile_fault(i,1); }
    for (mode=0;mode<3;++mode) { n=hd_fault(mode,0); total+=n; for (i=1;i<=n;++i) (void)hd_fault(mode,i); }
    printf("Hash defaults/fetch, attribute setters, KeyError retention, and %zu compiler + %zu execution failures: passed\n",2*compiler,total);
}
