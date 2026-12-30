#include "../src/rb_internal.h"
#include <stdio.h>

/* Optional reference: spec/reference_object_model.rb. Routine tests are C-only. */
#define OM(c) do { if (!(c)) { fprintf(stderr,"%s:%d: object model: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union om_allocation { rb_test_alignment align; size_t bytes; } om_allocation;
typedef struct om_tracker { size_t bytes,calls,deny; int transient,no_alloc; } om_tracker;
static void *om_alloc(void *context, void *old, size_t before, size_t after) {
    om_tracker *t=context; om_allocation *a=old ? (om_allocation *)old-1 : NULL,*b;
    OM(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    OM(!t->no_alloc); ++t->calls;
    if (t->deny && t->calls>=t->deny) { if (t->transient) t->deny=0; return NULL; }
    b=malloc(sizeof(*b)+after); OM(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *om_open(om_tracker *t, rb_handle_scope *scope) {
    rb_config config={om_alloc,t,32u*1024u*1024u}; rb_state *s;
    OM(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; OM(rb_scope_open(s,scope)==RB_OK); return s;
}
static rb_value om_value(rb_handle_scope *scope, rb_handle h) { rb_value v; OM(rb_handle_get(scope,h,&v)==RB_OK); return v; }
static rb_handle om_root(rb_handle_scope *scope, rb_value v) { rb_handle h; OM(rb_handle_push(scope,v,&h)==RB_OK); return h; }
static void om_collect(rb_state *s, om_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void om_idle(rb_state *s) {
    rb_fiber *f=s->current;
    OM(f==s->main_fiber && !f->frame_count && !f->value_count && !f->cont_count && !f->open_upvalues);
    OM(f->status==RB_FIBER_RUNNING && f->transfer.kind==RB_X_NONE && f->handled_exception==RB_NIL);
}
static void om_close(om_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; om_idle(s); OM(t->bytes==s->gc.allocated_bytes);
    OM(rb_scope_close(scope)==RB_OK); rb_close(s); OM(!t->bytes);
}
static rb_handle om_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h; rb_status status=rb_eval(scope,source,strlen(source),binding,&h);
    if (status!=RB_OK) {
        rb_value v=om_value(scope,h);
        fprintf(stderr,"object-model status %u: %s\n",(unsigned)status,source);
        if (rb_type(v,RB_T_EXCEPTION) && rb_type(((rb_exception *)rb_header_of(v))->message,RB_T_STRING)) {
            rb_string *message=(rb_string *)rb_header_of(((rb_exception *)rb_header_of(v))->message);
            fprintf(stderr,"%.*s\n",(int)message->length,message->bytes);
        }
    }
    OM(status==RB_OK); return h;
}
static void om_true(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    if (om_value(scope,om_eval(scope,source,binding))!=RB_TRUE) { fprintf(stderr,"object-model false: %s\n",source); OM(0); }
}
static void om_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle h=om_eval(scope,source,binding); int64_t value; OM(rb_get_integer(scope,h,&value)==RB_OK && value==expected);
}
static rb_class *om_class(rb_handle_scope *scope, const char *name) { return (rb_class *)rb_header_of(om_value(scope,om_eval(scope,name,NULL))); }
static void om_semantics(void) {
    unsigned i;
    static const char *const cases[]={
#define OM_CASE(source) source,
#include "dispatch_cases.inc"
#undef OM_CASE
#define HOOK_CASE(label,source) source,
#include "method_notification_cases.inc"
#undef HOOK_CASE
        "class FootBase; def self.exception(msg); RuntimeError.new(msg); end; end; class FootChild<FootBase; end; "
        "begin; raise(FootChild,'exact'); false; rescue RuntimeError=>e; e.message=='exact'; end",
        "class FootBase; def self.exception(); RuntimeError.new('old'); end; end; class FootChild<FootBase; end; "
        "class << FootChild; undef :exception; end; begin; raise(FootChild); false; rescue TypeError; true; end",
        "Exception.singleton_class.superclass==Object.singleton_class && Fiber.singleton_class.superclass==Object.singleton_class && "
        "SyntaxError.singleton_class.superclass==ScriptError.singleton_class",
        "class FootCold<IndexError; end; IndexError.singleton_class===FootCold",
        "class FootOuter; class Inner; end; end; a=Object.name; h={a=>9}; h.keys[0]==a && h[a]==9 && a.frozen? && "
        "Enumerable.name.frozen? && FootOuter::Inner.name.frozen? && FootOuter::Inner.name=='FootOuter::Inner'",
        "class FootParent<StandardError; def self.to_str(); 'tail'; end; end; class FootChild<FootParent; end; 'head'+FootChild=='headtail'",
        "class FootHome; def self.value(); 40; end; end; class FootParent<FootHome; def self.value(); Fiber.yield(1); super+2; end; end; "
        "class FootLeft<FootParent; end; class FootRight<FootParent; end; f=Fiber.new {FootLeft.value}; g=Fiber.new {FootRight.value}; "
        "a=f.resume; b=g.resume; class FootLeft; def self.value(); 7; end; end; a==1 && b==1 && f.resume==42 && g.resume==42 && FootLeft.value==7",
        "module M; def value(); 42; end; end; class C; include(M); end; C.new.value==42 && M===C.new && C.include?(M) && M.include?(M)==false",
        "module M; class Inner; def value(); 42; end; end; def value(); Inner.new.value; end; end; class C; include(M); end; C.new.value==42 && M::Inner.name=='M::Inner'",
        "module M; end; class C; include(M); end; module M; def value(); 42; end; end; C.new.value==42 && M.class==Module && C.class==Class",
        "module A; end; module B; include(A); end; module C; include(A); end; class D; include(B,C); end; a=D.ancestors; a[0]==D && a[1]==B && a[2]==C && a[3]==A && a[4]==Object",
        "module A; end; module B; include(A); end; module C; include(A); end; class D; prepend(B,C); end; a=D.ancestors; a[0]==B && a[1]==C && a[2]==A && a[3]==D",
        "module A; end; module B; include(A); end; class Base; include(A); end; class C<Base; include(B); end; a=C.ancestors; a[0]==C && a[1]==B && a[2]==Base && a[3]==A",
        "module A; end; module B; include(A); end; class Base; include(A); end; class C<Base; prepend(B); end; a=C.ancestors; a[0]==B && a[1]==A && a[2]==C && a[3]==Base && a[4]==A",
        "module A; end; module B; include(A); end; class C; include(B); prepend(B); end; a=C.ancestors; a[0]==B && a[1]==A && a[2]==C && a[3]==B && a[4]==A",
        "module A; end; module B; include(A); end; class C; prepend(B); include(B); end; a=C.ancestors; a[0]==B && a[1]==A && a[2]==C && a[3]==Object",
        "module A; end; module B; include(A); end; module C; include(A); end; class D; include(B,C); end; module Later; end; B.include(Later); a=D.ancestors; a[0]==D && a[1]==B && a[2]==Later && a[3]==C && a[4]==A",
        "module M; end; module X; end; module Y; end; class C; include(M); end; M.prepend(X); M.prepend(Y); a=C.ancestors; a[0]==C && a[1]==Y && a[2]==X && a[3]==M",
        "module M; end; module X; end; module Y; end; class C; include(M); end; M.prepend(X); M.prepend(Y); X.include(Y); a=C.ancestors; a[0]==C && a[1]==Y && a[2]==X && a[3]==Y && a[4]==M",
        "module A; end; module B; end; A.include(B); begin; B.prepend(A); false; rescue ArgumentError; B.ancestors==[B] && A.ancestors==[A,B]; end",
        "module M; end; begin; M.include(M); false; rescue ArgumentError; M.ancestors==[M]; end",
        "module M; end; class C; end; begin; C.include(M,1); false; rescue TypeError; C.include?(M)==false; end",
        "class C; end; begin; C.include(Object); false; rescue TypeError; true; end",
        "module M; end; begin; class M; end; false; rescue TypeError; true; end",
        "class M; end; begin; module M; end; false; rescue TypeError; true; end",
        "module M; def value(x); super(x)+2; end; end; class B; def value(x); x; end; end; class C<B; include(M); end; C.new.value(40)==42",
        "module M; def value(x); super+2; end; end; class B; def value(x); x; end; end; class C<B; prepend(M); end; C.new.value(40)==42",
        "class B; def value(x); x+2; end; end; class C<B; def value(x); x=40; super; end; end; C.new.value(7)==42",
        "class B; def value(); 40; end; end; class C<B; def value(x); super()+x; end; end; C.new.value(2)==42",
        "class B; def value(x); yield(x); end; end; class C<B; def value(x); super; end; end; C.new.value(40){|x| x+2}==42",
        "class B; def value(x); yield(x); end; end; class C<B; def value(x); super(x){|n| n+2}; end; end; C.new.value(40){99}==42",
        "class B; def value(x); yield(x); end; end; class C<B; def value(x); super {|n| n+2}; end; end; C.new.value(40)==42",
        "class B; private; def value(x); x; end; end; class C<B; def value(x); super+2; end; end; C.new.value(40)==42",
        "class B; def value(x); x+2; end; end; class C<B; def value(x); x=40; proc {super}; end; end; p=C.new.value(7); p.call==42",
        "class B; def value(x); x+2; end; end; class C<B; def value(x); binding; end; end; b=C.new.value(7); b.eval('x=40; super')==42",
        "class B; def value(x); x+2; end; end; class C<B; def value(x); [1].each {return super(x)}; end; end; C.new.value(40)==42",
        "begin; super; false; rescue NoMethodError; true; end",
        "class C; def value(); super(); end; end; begin; C.new.value; false; rescue NoMethodError; true; end",
        "module M; protected; def value(); 42; end; public; def read(other); other.value; end; end; class C; include(M); end; C.new.read(C.new)==42",
        "module M; private; def value(); 42; end; end; class C; include(M); public(:value); end; C.new.value==42",
        "module M; def value(); 42; end; end; class C; prepend(M); end; begin; C.private(:value); false; rescue NoMethodError; true; end",
        "module M; def value(); 42; end; end; class C; prepend(M); begin; private(:value); rescue NameError; end; end; C.new.value==42",
        "class C; def value(); 1; end; end; module M; def value(); 42; end; end; C.prepend(M); class C; private(:value); end; C.new.value==42",
        "class B; def value(); 1; end; end; class C<B; private(:value); public(:value); end; module M; def value(); 42; end; end; B.prepend(M); C.new.value==42",
        "o=Object.new; def o.value(); 42; end; o.value==42 && o.class==Object && o.singleton_class.superclass==Object",
        "class B; def self.value(x); x+2; end; end; class C<B; end; C.value(40)==42",
        "class B; end; class C<B; end; def B.value(); 42; end; C.value==42",
        "class B; def self.value(x); x+2; end; end; class C<B; def self.value(x); super; end; end; C.value(40)==42",
        "o=Object.new; class << o; def value(); 42; end; end; o.value==42 && o.singleton_class==o.singleton_class",
        "module M; def value(); 42; end; end; o=Object.new; class << o; include(M); end; o.value==42 && M===o",
        "class C; private; def self.value(); 42; end; end; C.value==42",
        "o=Object.new; class << o; def initialize(); 42; end; end; o.initialize==42",
        "module A; end; module B; include(A); prepend(A); end; class C; include(B); end; a=C.ancestors; a[0]==C && a[1]==A && a[2]==B && a[3]==Object",
        "module M; def value(); super()+1; end; end; class B; def value(); 40; end; end; class C<B; include(M); prepend(M); end; C.new.value==42",
        "class C; def prepare(); class << self; def value(); 42; end; end; end; end; o=C.new; o.prepare; o.value==42",
        "nil.singleton_class==nil.class && true.singleton_class==true.class && false.singleton_class==false.class",
        "begin; 1.singleton_class; false; rescue TypeError; true; end",
        "begin; :a.singleton_class; false; rescue TypeError; true; end",
        "module M; def self.append_features(host); 9; end; end; class C; include(M); end; C.include?(M)==false",
        "module M; def value(); 42; end; def self.included(host); raise('hook'); end; end; class C; end; begin; C.include(M); false; rescue RuntimeError; C.new.value==42; end"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope);
        om_true(&scope,cases[i],NULL); om_idle(s); om_collect(s,&t); om_close(&t,&scope);
    }
}
typedef struct om_native { rb_handle binding; const char *action; unsigned count,relocate; int64_t events[32]; } om_native;
static rb_status om_event(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *context) {
    om_native *n=context; rb_state *s=scope->state; rb_fiber *f=s->current; const char *action=n->action; rb_status status;
    (void)self; OM(argc==1 && n->count<32); OM(rb_get_integer(scope,args[0],&n->events[n->count++])==RB_OK); n->action=NULL;
    if (n->relocate) { --n->relocate; status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1); if (status!=RB_OK) return status; }
    rb_collect(s);
    return action ? rb_eval(scope,action,strlen(action),&n->binding,out) : rb_handle_push(scope,RB_TRUE,out);
}
static void om_callbacks(void) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope); om_native n={0}; rb_handle b,park;
    OM(rb_define_native(s,"om_event",om_event,&n)==RB_OK);
    om_true(&scope,"module A; def self.append_features(h); om_event(1); super(h); om_event(2); end; def self.included(h); om_event(3); end; end; "
        "module B; def self.prepend_features(h); om_event(4); super(h); om_event(5); end; def self.prepended(h); om_event(6); end; end; "
        "class C; end; C.include(A); C.prepend(B); C.include(A); C.ancestors[0]==B",NULL);
    OM(n.count==9 && n.events[0]==1 && n.events[1]==2 && n.events[2]==3 && n.events[3]==4 && n.events[4]==5 && n.events[5]==6 && n.events[6]==1);
    n.count=0; n.relocate=4;
    b=om_eval(&scope,"module Late; def value(); 42; end; end; module Main; def self.included(host); om_event(7); end; end; class Host; end; binding",NULL);
    n.binding=b; n.action="Main.include(Late); Host.new.value";
    om_true(&scope,"Host.include(Main)==Host && Host.new.value==42",&b); OM(n.count==1);
    b=om_eval(&scope,"module Wait; def value(); 42; end; def self.included(host); local=7; Fiber.yield(binding); om_event(local); end; end; "
        "class Waiting; end; f=Fiber.new {Waiting.include(Wait)}; binding",NULL);
    park=om_eval(&scope,"f.resume",&b); om_number(&scope,"Waiting.new.value",&b,42);
    (void)om_eval(&scope,"local=42",&park); om_collect(s,&t); om_true(&scope,"f.resume==Waiting",&b); OM(n.events[n.count-1]==42);
    n.count=0;
    om_true(&scope,"o=Object.new; def o.singleton_method_added(name); if name==:value; om_event(8); end; end; def o.value(); 42; end; o.value==42",NULL);
    OM(n.count==1 && n.events[0]==8);
    om_close(&t,&scope);
}
static void om_suspension(void) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope); rb_handle b,park;
    b=om_eval(&scope,"module M; def value(x); Fiber.yield(binding); super; end; end; class B; def value(x); x; end; end; "
        "class C<B; include(M); end; f=Fiber.new {C.new.value(1)}; binding",NULL);
    park=om_eval(&scope,"f.resume",&b); (void)om_eval(&scope,"x=40",&park);
    (void)om_eval(&scope,"module Later; def value(x); super+2; end; end; M.include(Later)",&b);
    om_collect(s,&t); om_number(&scope,"f.resume",&b,42);
    b=om_eval(&scope,"class PB; def value(); 40; end; end; class PC<PB; def value(); Fiber.yield(binding); super()+2; end; end; "
        "f=Fiber.new {PC.new.value}; binding",NULL);
    park=om_eval(&scope,"f.resume",&b); (void)park;
    (void)om_eval(&scope,"module Ahead; def value(); 99; end; end; PC.prepend(Ahead)",&b);
    om_collect(s,&t); om_number(&scope,"f.resume",&b,42); om_number(&scope,"PC.new.value",&b,99);
    b=om_eval(&scope,"class EB; def value(x); x; end; end; class EC<EB; def value(x); proc {super}; end; end; "
        "p=EC.new.value(40); class EC; def value(x); 99; end; end; module Extra; def value(x); super+2; end; end; EB.prepend(Extra); binding",NULL);
    om_collect(s,&t); om_number(&scope,"p.call",&b,42);
    om_close(&t,&scope);
}
static size_t om_fault(unsigned mode, size_t fail) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope); rb_handle b,p,park,out;
    rb_class *m,*x,*left,*right; rb_ancestor *origin; rb_status status; size_t start,calls; int present;
    b=om_eval(&scope,"module Ret; def value(); local=2; Fiber.yield(binding); local+super(); end; end; "
        "module Extra; def value(); 1; end; end; class Base; def value(); 0; end; end; "
        "class Left<Base; include(Ret); end; class Right<Base; prepend(Ret); end; class S0; end; class S1<S0; end; class S2<S1; end; "
        "n=0; done=0; reader=proc {n}; obj=Left.new; o=Object.new; f=Fiber.new {begin; value=obj.value; n=n+value; ensure; done=9; end}; binding",NULL);
    park=om_eval(&scope,"f.resume",&b); m=om_class(&scope,"Ret"); x=om_class(&scope,"Extra");
    left=om_class(&scope,"Left"); right=om_class(&scope,"Right"); origin=rb_own_origin(m);
    p=om_eval(&scope,mode==0 ? "proc {Ret.include(Extra)}" : mode==1 ? "proc {Ret.prepend(Extra)}" :
        mode==2 ? "proc {o.singleton_class}" : "proc {S2.singleton_class}",&b);
    om_collect(s,&t); start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    OM(status==(fail ? RB_OOM : RB_OK)); om_idle(s);
    present=rb_class_has(m,x); OM(rb_class_has(left,x)==present && rb_class_has(right,x)==present);
    OM(rb_own_origin(m)==origin); om_collect(s,&t); t.deny=0;
    OM(rb_call(&scope,p,"call",0,NULL,&out)==RB_OK);
    if (mode==3) om_true(&scope,"S2.singleton_class.superclass==S1.singleton_class",&b);
    om_number(&scope,"done",&b,0); (void)om_eval(&scope,"n=40",&b);
    (void)om_eval(&scope,mode==0 ? "local=1" : "local=2",&park); om_collect(s,&t);
    om_number(&scope,"f.resume",&b,42); om_number(&scope,"reader.call",&b,42); om_number(&scope,"done",&b,9);
    om_close(&t,&scope); return calls;
}
static size_t om_compiler_fault(size_t fail, int transient) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope); rb_handle text; rb_code *code;
    size_t start,calls; rb_status status;
    const char *source="module M; def value(x); super+2; end; def self.included(host); host; end; end; "
        "class B; def value(x); x; end; end; class C<B; prepend(M); alias saved value; def gone(); 0; end; undef :gone; end; o=C.new; class << o; def extra(); value(40); end; end; o.extra";
    text=om_root(&scope,rb_string_new(s,source,strlen(source))); om_collect(s,&t); start=t.calls;
    t.transient=transient; if (fail) t.deny=start+fail;
    status=rb_compile_text(s,om_value(&scope,text),NULL,&code); calls=t.calls-start;
    OM(status==(fail ? RB_OOM : RB_OK)); om_collect(s,&t); t.deny=0;
    om_number(&scope,source,NULL,42); om_close(&t,&scope); return calls;
}
static void om_malformed(void) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope); unsigned i; rb_handle out;
    static const char *const sources[]={"module lowercase; end", "module M < Object; end", "module M;", "class <<; end",
        "def self.; end", "def self.x(1); end", "module M; end; M::", "module M; end; M::lowercase",
        "class C; def x(); super(,1); end; end", "class << Object.new; def x(); 42; end"};
    for (i=0;i<sizeof(sources)/sizeof(*sources);++i) {
        OM(rb_eval(&scope,sources[i],strlen(sources[i]),NULL,&out)==RB_EXCEPTION);
        OM(rb_header_of(om_value(&scope,out))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYNTAX_ERROR]));
        om_idle(s); om_collect(s,&t); om_number(&scope,"40+2",NULL,42);
    }
    om_close(&t,&scope);
}
static void om_deep_and_sweep(void) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope);
    char source[24000]; size_t used=0; unsigned i; rb_handle host,module;
    rb_class *dead,*target,*feature; rb_ancestor *dangling; rb_fiber *f=s->current;
    used+=(size_t)snprintf(source+used,sizeof(source)-used,"class DeepBase; def value(); 42; end; end; module Deep0; def value(); super(); end; end; ");
    for (i=1;i<130;++i) {
        int n=snprintf(source+used,sizeof(source)-used,"module Deep%u; include(Deep%u); def value(); super(); end; end; ",i,i-1);
        OM(n>0 && (size_t)n<sizeof(source)-used); used+=(size_t)n;
    }
    OM(snprintf(source+used,sizeof(source)-used,"class Deep<DeepBase; include(Deep129); end; Deep.new.value")>0);
    om_number(&scope,source,NULL,42); om_true(&scope,"Deep.ancestors.size==134",NULL); om_collect(s,&t);
    used=(size_t)snprintf(source,sizeof(source),"class Side0; def self.value(); 42; end; end; ");
    for (i=1;i<130;++i) {
        int n=snprintf(source+used,sizeof(source)-used,"class Side%u<Side%u; end; ",i,i-1);
        OM(n>0 && (size_t)n<sizeof(source)-used); used+=(size_t)n;
    }
    OM(snprintf(source+used,sizeof(source)-used,"Side129.value")>0);
    om_number(&scope,source,NULL,42); om_collect(s,&t);
    host=om_eval(&scope,"class SweepHost; end; SweepHost",NULL);
    module=om_eval(&scope,"module SweepFeature; end; SweepFeature",NULL);
    target=(rb_class *)rb_header_of(om_value(&scope,host)); feature=(rb_class *)rb_header_of(om_value(&scope,module));
    om_collect(s,&t); OM(rb_stack_reserve(s,16,2,2)==RB_OK);
    rb_root_store(s,&f->values[0],om_value(&scope,host)); f->value_count=1;
    rb_root_store(s,&f->request.receiver,om_value(&scope,module));
    rb_root_store(s,&f->request.selector,rb_intern(s,"append_features",15));
    f->request.args_base=0; f->request.argc=1; f->request.destination=RB_NO_INDEX; f->request.call_flags=4;
    OM(rb_start_call(s)==RB_OK);
    dead=(rb_class *)rb_object_new(s,RB_T_CLASS,sizeof(*dead),RB_CORE_CLASS); OM(dead);
    dead->attached=dead->name=RB_NIL;
    rb_gc_link(s,&dead->h,rb_header_of(s->core[RB_CORE_OBJECT])); dead->superclass=(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
    OM(rb_class_prepare(s,dead)==RB_OK); dangling=dead->lookup_head;
    while (s->gc.phase!=RB_GC_SWEEP) rb_gc_step(s,1);
    OM(s->gc.unswept==&dangling->h); rb_gc_step(s,1);
    OM(s->gc.unswept==&dead->h && dead->h.epoch!=s->gc.epoch);
    /* The unswept dead host contains a freed lookup_head. Publication must
     * ignore it while still updating every live dependant during sweeping. */
    OM(rb_object_step(s,0,B_APPEND_FEATURES)==RB_STEP_TRANSFER);
    OM(rb_class_has(target,feature));
    f->frame_count=f->value_count=f->cont_count=0; f->transfer.kind=RB_X_NONE;
    rb_root_store(s,&f->transfer.value,RB_NIL); rb_request_clear(s);
    om_collect(s,&t); om_close(&t,&scope);
}
static size_t om_dispatch_fault(unsigned mode, size_t fail, int transient) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope);
    rb_handle b,park,p,out; rb_status status; size_t start,calls; om_native n={0};
    OM(rb_define_native(s,"om_event",om_event,&n)==RB_OK);
    b=om_eval(&scope,"class DispatchBase; def value(x); x; end; end; "
        "class DispatchHost<DispatchBase; def value(x); Fiber.yield(binding); super+2; end; "
        "def method_missing(name,x,k:,&b); om_event(8); b.call(x+k); end; "
        "def self.method_added(name); if name==:saved; om_event(1); end; end; "
        "def self.method_removed(name); om_event(2); end; def self.method_undefined(name); om_event(3); end; end; "
        "n=0; done=0; reader=proc {n}; obj=DispatchHost.new; f=Fiber.new {begin n=obj.value(1); ensure done=9; end}; "
        "e=[40,42].each; e.next; binding",NULL);
    park=om_eval(&scope,"f.resume",&b); n.binding=b; n.relocate=1;
    p=om_eval(&scope,mode==0 ? "proc {DispatchHost.alias_method(:saved,:value)}" :
        mode==1 ? "proc {DispatchHost.remove_method(:value)}" : mode==2 ? "proc {DispatchHost.undef_method(:value)}" :
        "proc {obj.lost(40,k:2){|v| [v].find {|x| x==42}}}",&b);
    om_collect(s,&t); start=t.calls; t.transient=transient; if (fail) t.deny=start+fail;
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    OM(status==(fail ? RB_OOM : RB_OK)); om_idle(s); om_collect(s,&t); t.deny=0;
    (void)om_eval(&scope,"x=40",&park); om_number(&scope,"f.resume",&b,42);
    om_number(&scope,"reader.call+done",&b,51); om_number(&scope,"e.next",&b,42);
    om_number(&scope,"obj.lost(40,k:2){|v| v}",&b,42);
    om_collect(s,&t); om_close(&t,&scope); return calls;
}
static void om_dispatch_retained(void) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope); rb_handle b,park;
    b=om_eval(&scope,"class HookPark; def f(); 42; end; "
        "def self.method_added(name); if name==:g; local=1; Fiber.yield(binding); local; end; end; end; "
        "f=Fiber.new {HookPark.alias_method(:g,:f)}; binding",NULL);
    park=om_eval(&scope,"f.resume",&b); om_number(&scope,"HookPark.new.g",&b,42);
    (void)om_eval(&scope,"local=42",&park); om_collect(s,&t); om_true(&scope,"f.resume==:g",&b);
    b=om_eval(&scope,"class AliasBase; def f(x); x; end; end; class AliasHost<AliasBase; "
        "def f(x); Fiber.yield(binding); super+2; end; alias g f; end; "
        "f=Fiber.new {AliasHost.new.g(1)}; binding",NULL);
    park=om_eval(&scope,"f.resume",&b);
    (void)om_eval(&scope,"class AliasHost; remove_method(:f,:g); end",&b);
    (void)om_eval(&scope,"x=40",&park); om_collect(s,&t); om_number(&scope,"f.resume",&b,42);
    om_close(&t,&scope);
}
static size_t om_first_raise(size_t deny, int transient) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope); rb_handle p,out;
    rb_class *klass; size_t before,calls; rb_status status;
    p=om_eval(&scope,"class FootFault<IndexError; end; proc {FootFault.singleton_class; begin; raise(FootFault); rescue FootFault; 42; end}",NULL);
    klass=om_class(&scope,"FootFault"); OM(klass->h.klass->attached!=rb_heap_value(klass));
    om_collect(s,&t); before=t.calls; if (deny) { t.deny=before+deny; t.transient=transient; }
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-before;
    OM(status==(deny ? RB_OOM : RB_OK)); om_idle(s); om_collect(s,&t); t.deny=0;
    OM(rb_call(&scope,p,"call",0,NULL,&out)==RB_OK && om_value(&scope,out)==rb_fixnum(42));
    OM(klass->h.klass->attached==rb_heap_value(klass) && klass->h.klass->superclass==klass->superclass->h.klass);
    om_close(&t,&scope); return calls;
}
static void om_ivars(void) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope);
    rb_array *a; rb_header *first,*second;
    om_true(&scope,
        "class IvarBox; def set(x); @x=x; end; def get(); @x; end; def present(); defined?(@x); end; "
        "def update(); @x ||= 4; @x += 3; end; def copy_block(); proc {@x}; end; end; "
        "a=IvarBox.new; b=IvarBox.new; absent=a.present; v=a.get; a.set(nil); p=a.present; "
        "a.update==7 && a.copy_block.call==7 && b.get==nil && absent==nil && v==nil && p=='instance-variable'",NULL);
    om_true(&scope,
        "class IvarError<RuntimeError; def set(x); @x=x; end; def get(); @x; end; end; "
        "e=IvarError.new('a'); e.set(4); copy=e.exception('b'); copy.set(9); copy.get==9 && e.get==4",NULL);
    om_true(&scope,
        "class Integer; def ivar_write(); @x=1; end; end; "
        "begin; 1.ivar_write; false; rescue FrozenError; true; end",NULL);
    om_true(&scope,
        "a=defined?([@query_ivar]); b=defined?({k: @query_ivar}); @query_ivar=nil; "
        "a==nil && b==nil && defined?([@query_ivar])=='expression' && defined?({k: @query_ivar})=='expression'",NULL);
    a=(rb_array *)rb_header_of(om_value(&scope,om_eval(&scope,
        "a=IvarBox.new; b=IvarBox.new; a.set([1]); b.set([2]); [a,b]",NULL)));
    first=rb_header_of(a->items[0]); second=rb_header_of(a->items[1]);
#if RB_IVAR_SHAPES
    OM((first->ivars->h.flags & RB_TABLE_SHAPED) && first->ivars->shape==second->ivars->shape);
#else
    OM((first->ivars->h.flags & RB_TABLE_PAIRS) && (second->ivars->h.flags & RB_TABLE_PAIRS));
#endif
    om_collect(s,&t);
    OM(rb_type(rb_ivar_get(a->items[0],rb_intern(s,"@x",2)),RB_T_ARRAY));
    om_close(&t,&scope);
}

#if RB_IVAR_SHAPES
static void om_shape_limits(void) {
    om_tracker t={0}; rb_handle_scope scope, live; rb_state *s=om_open(&t,&scope);
    rb_value name=rb_intern(s,"@field",6), object;
    rb_header *owner; unsigned i;
    (void)om_root(&scope,name);
    OM(rb_scope_open(s,&live)==RB_OK);
    owner=rb_object_new(s,RB_T_OBJECT,sizeof(*owner),RB_CORE_OBJECT); OM(owner);
    object=rb_heap_value(owner); (void)om_root(&live,object);
    t.transient=1; t.deny=t.calls+2; /* New table succeeds, optional registry fails. */
    OM(rb_ivar_set(s,object,name,RB_TRUE)==RB_OK && !s->shape_chunk_count && s->pending_error==RB_NIL);
    for (i=0;i<RB_SHAPE_LIMIT+2;++i) {
        char key[32]; int length=snprintf(key,sizeof(key),"@shape%u",i);
        rb_value sym=rb_intern(s,key,(size_t)length);
        OM(length>0 && rb_is_symbol(sym));
        owner=rb_object_new(s,RB_T_OBJECT,sizeof(*owner),RB_CORE_OBJECT); OM(owner);
        object=rb_heap_value(owner); (void)om_root(&live,object);
        if (i==1) {
            t.deny=t.calls+1;
            OM(rb_ivar_set(s,object,sym,RB_TRUE)==RB_OOM && !owner->ivars);
            rb_root_store(s,&s->pending_error,RB_NIL);
        }
        OM(rb_ivar_set(s,object,sym,RB_TRUE)==RB_OK && s->pending_error==RB_NIL);
        OM(((owner->ivars->h.flags & RB_TABLE_SHAPED)!=0u)==(i<RB_SHAPE_LIMIT));
        OM(owner->ivars->h.bytes==sizeof(rb_table));
    }
    owner=rb_object_new(s,RB_T_OBJECT,sizeof(*owner),RB_CORE_OBJECT); OM(owner);
    object=rb_heap_value(owner); (void)om_root(&live,object);
    OM(rb_ivar_set(s,object,name,RB_TRUE)==RB_OK && (owner->ivars->h.flags & RB_TABLE_PAIRS));
    OM(rb_scope_close(&live)==RB_OK); om_collect(s,&t);
    for (i=0;i<RB_SHAPE_LIMIT;++i) {
        rb_shape *sh=rb_shape_by_id(s,(uint16_t)(i+1));
        OM(sh && !sh->references);
    }

    owner=rb_object_new(s,RB_T_OBJECT,sizeof(*owner),RB_CORE_OBJECT); OM(owner);
    object=rb_heap_value(owner); (void)om_root(&scope,object);
    OM(rb_ivar_set(s,object,name,RB_TRUE)==RB_OK);
    for (i=1;i<RB_SHAPE_FIELDS;++i) {
        char key[]="@a"; key[1]=(char)('a'+i);
        OM(rb_ivar_set(s,object,rb_intern(s,key,2),rb_fixnum(i))==RB_OK);
    }
    {
        rb_value extra=rb_intern(s,"@extra",6);
        t.deny=t.calls+1;
        OM(rb_ivar_set(s,object,extra,RB_TRUE)==RB_OOM);
        OM((owner->ivars->h.flags & RB_TABLE_SHAPED) && rb_shape_count(owner->ivars)==RB_SHAPE_FIELDS);
        OM(rb_ivar_get(object,name)==RB_TRUE && rb_ivar_get(object,extra)==RB_UNDEF);
        OM(rb_ivar_set(s,object,extra,RB_TRUE)==RB_OK);
        OM((owner->ivars->h.flags & RB_TABLE_PAIRS) && rb_ivar_get(object,extra)==RB_TRUE);
        OM(owner->ivars->h.bytes==sizeof(rb_table));
        OM(rb_ivar_pair_get(s,owner->ivars,extra)==RB_TRUE);
        owner->flags|=RB_OBJ_FROZEN;
        OM(rb_ivar_set(s,object,extra,RB_FALSE)==RB_EXCEPTION);
        OM(rb_ivar_pair_get(s,owner->ivars,extra)==RB_TRUE);
        rb_root_store(s,&s->pending_error,RB_NIL);
    }
    om_collect(s,&t); OM(rb_ivar_get(object,name)==RB_TRUE);
    om_close(&t,&scope);
}

static void om_shape_active_conversion(unsigned embedded_fields) {
    om_tracker t={0}; rb_handle_scope scope; rb_state *s=om_open(&t,&scope);
    rb_header *owner,*later,*incoming,*h;
    rb_table *table;
    rb_value object, tail=RB_UNDEF, extra, later_value, incoming_value;
    unsigned i,steps=0, fields=embedded_fields ? embedded_fields : RB_SHAPE_FIELDS;
    size_t bytes=sizeof(rb_table)+(fields-RB_SHAPE_FIELDS)*sizeof(rb_value);
    if (embedded_fields) {
        s->flags &= ~RB_STRESS;
        object=om_value(&scope,om_eval(&scope,fields==RB_SHAPE_FIELDS ?
            "class InlineFields; def initialize(v); @a=v; @a=1; @b=v; @c=v; @d=v; end; end; "
            "def build(v); InlineFields.new(v); end; build(1); build(2); build(3)" :
            "class InlineFields; def initialize(v); @a=v; @b=v; @c=v; @d=v; @e=v; @f=v; @g=v; @h=v; @i=v; @j=v; @k=v; @l=v; @m=v; @n=v; end; end; "
            "def build(v); InlineFields.new(v); end; build(1); build(2); build(3)",NULL));
        owner=rb_header_of(object);
        OM(owner->type==RB_T_OBJECT && owner->ivars==(rb_table *)owner && owner->bytes==bytes);
    } else {
        owner=rb_object_new(s,RB_T_OBJECT,sizeof(*owner),RB_CORE_OBJECT); OM(owner);
        object=rb_heap_value(owner); (void)om_root(&scope,object);
    }
    om_collect(s,&t);
    later=rb_object_new(s,RB_T_OBJECT,sizeof(*later),RB_CORE_OBJECT); OM(later);
    incoming=rb_object_new(s,RB_T_OBJECT,sizeof(*incoming),RB_CORE_OBJECT); OM(incoming);
    later_value=rb_heap_value(later); incoming_value=rb_heap_value(incoming);
    extra=rb_intern(s,"@new_edge",9); OM(rb_is_symbol(extra));
    for (i=0;i<fields;++i) {
        char name[]="@a"; name[1]=(char)('a'+i);
        tail=rb_intern(s,name,2); OM(rb_is_symbol(tail));
        OM(rb_ivar_set(s,object,tail,i==fields-1 ? later_value : RB_TRUE)==RB_OK);
    }
    table=owner->ivars;
    OM((table->h.flags & RB_TABLE_SHAPED) && rb_shape_count(table)==fields);
    s->gc.debt=4096;
    do { OM(++steps<100000); rb_gc_step(s,1); } while (s->gc.active!=&table->h || s->gc.scan_cursor!=4);
    OM(later->epoch!=s->gc.epoch && incoming->epoch!=s->gc.epoch);
    OM(s->symbols[rb_symbol_index(extra)].name->epoch!=s->gc.epoch);
    t.transient=1; t.deny=t.calls+1;
    OM(rb_ivar_set(s,object,extra,incoming_value)==RB_OOM);
    OM(s->gc.active==&table->h && s->gc.scan_cursor==4 && (table->h.flags & RB_TABLE_SHAPED));
    OM(rb_ivar_get(object,tail)==later_value && rb_ivar_get(object,extra)==RB_UNDEF);
    rb_root_store(s,&s->pending_error,RB_NIL);
    OM(rb_ivar_set(s,object,extra,incoming_value)==RB_OK);
    OM(owner->ivars==table && table->h.bytes==bytes && (table->h.flags & RB_TABLE_PAIRS));
    OM(s->gc.active==&table->h && s->gc.scan_cursor==4);
    OM(incoming->epoch==s->gc.epoch && s->symbols[rb_symbol_index(extra)].name->epoch==s->gc.epoch);
    om_collect(s,&t);
    for (h=s->gc.objects;h && rb_heap_value(h)!=later_value;h=h->alloc_next) {}
    OM(h && rb_ivar_get(object,tail)==later_value);
    for (h=s->gc.objects;h && rb_heap_value(h)!=incoming_value;h=h->alloc_next) {}
    OM(h && rb_ivar_get(object,extra)==incoming_value);
    om_close(&t,&scope);
}
#endif

void rb_test_object_model(void) {
    size_t i,n,compiler,total=0; unsigned mode;
    om_semantics(); om_callbacks(); om_suspension(); om_malformed(); om_deep_and_sweep(); compiler=om_compiler_fault(0,0);
    om_ivars();
#if RB_IVAR_SHAPES
    om_shape_limits();
    om_shape_active_conversion(0);
#if RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE>=16
    om_shape_active_conversion(RB_SHAPE_FIELDS);
    om_shape_active_conversion(RB_INLINE_FIELDS);
#endif
#endif
    for (i=1;i<=compiler;++i) { (void)om_compiler_fault(i,0); (void)om_compiler_fault(i,1); }
    for (mode=0;mode<4;++mode) { n=om_fault(mode,0); total+=n; for (i=1;i<=n;++i) (void)om_fault(mode,i); }
    printf("Modules/singletons, include/prepend/super, stable origins, hooks/Binding recovery, and %zu compiler + %zu execution failures: passed\n",2*compiler,total);
    total=0; om_dispatch_retained();
    for (mode=0;mode<4;++mode) {
        n=om_dispatch_fault(mode,0,0); total+=2*n;
        for (i=1;i<=n;++i) { (void)om_dispatch_fault(mode,i,0); (void)om_dispatch_fault(mode,i,1); }
    }
    printf("Dispatch: 41 pinned groups, retained aliases/hooks/missing/native/Enumerator, %zu allocation failures passed\n",total);
    n=om_first_raise(0,0); OM(n>=2);
    for (i=1;i<=n;++i) { (void)om_first_raise(i,0); (void)om_first_raise(i,1); }
    printf("First class-side raise: inherited lookup, lazy singleton allocation and retry at %zu denial points passed\n",2*n);
}
