#include "../src/rb_internal.h"
#include <stdio.h>

#define AR(c) do { if (!(c)) { fprintf(stderr,"%s:%d: arguments: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
#include "packed_word.h"
typedef union ar_allocation { rb_test_alignment alignment; size_t bytes; } ar_allocation;
typedef struct ar_tracker { size_t bytes,calls,deny; int transient,no_alloc; } ar_tracker;
static void *ar_alloc(void *context, void *old, size_t before, size_t after) {
    ar_tracker *t=context; ar_allocation *a=old ? (ar_allocation *)old-1 : NULL,*b;
    AR(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    AR(!t->no_alloc); ++t->calls;
    if (t->deny && t->calls>=t->deny) { if (t->transient) t->deny=0; return NULL; }
    b=malloc(sizeof(*b)+after); AR(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *ar_open(ar_tracker *t, rb_handle_scope *scope) {
    rb_config config={ar_alloc,t,32u*1024u*1024u}; rb_state *s;
    AR(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; AR(rb_scope_open(s,scope)==RB_OK); return s;
}
static rb_value ar_value(rb_handle_scope *scope, rb_handle h) { rb_value v; AR(rb_handle_get(scope,h,&v)==RB_OK); return v; }
static void ar_idle(rb_state *s) {
    rb_fiber *f=s->current;
    AR(f==s->main_fiber && !f->frame_count && !f->value_count && !f->cont_count && !f->open_upvalues);
    AR(f->transfer.kind==RB_X_NONE && f->handled_exception==RB_NIL);
}
static void ar_collect(rb_state *s, ar_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void ar_close(ar_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; ar_idle(s); AR(t->bytes==s->gc.allocated_bytes);
    AR(rb_scope_close(scope)==RB_OK); rb_close(s); AR(!t->bytes);
}
static rb_handle ar_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h; rb_status status=rb_eval(scope,source,strlen(source),binding,&h);
    if (status!=RB_OK) {
        rb_value v=ar_value(scope,h);
        fprintf(stderr,"argument status %u: %s\n",(unsigned)status,source);
        if (rb_type(v,RB_T_EXCEPTION) && rb_type(((rb_exception *)rb_header_of(v))->message,RB_T_STRING)) {
            rb_string *message=(rb_string *)rb_header_of(((rb_exception *)rb_header_of(v))->message);
            fprintf(stderr,"%.*s\n",(int)message->length,message->bytes);
        }
    }
    AR(status==RB_OK); return h;
}
static void ar_true(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    if (ar_value(scope,ar_eval(scope,source,binding))!=RB_TRUE) { fprintf(stderr,"argument false: %s\n",source); AR(0); }
}
static void ar_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle h=ar_eval(scope,source,binding); int64_t value; AR(rb_get_integer(scope,h,&value)==RB_OK && value==expected);
}
static void ar_semantics(void) {
    unsigned i;
    static const char *const cases[]={
        "def f(a=40,b=a+2); [a,b]; end; f==[40,42] && f(1)==[1,3] && f(nil,false)==[nil,false]",
        "def f(a,b=40,z); [a,b,z]; end; f(1,2)==[1,40,2] && f(1,2,3)==[1,2,3]",
        "def f(a=40,*r,z,&b); [a,r,z,b]; end; f(2)==[40,[],2,nil] && f(1,2,3,4)==[1,[2,3],4,nil]",
        "def f(a,*r,z,w); [a,r,z,w]; end; f(1,2,3)==[1,[],2,3] && f(1,2,3,4,5)==[1,[2,3],4,5]",
        "def f(*r); r; end; a=f; a<<1; f==[] && f(40,2)==[40,2]",
        "def f(a=(local=40),b=local+2); [a,b,local]; end; f==[40,42,40]",
        "def f(a=(yield),*r,&b); [a,r,b.call]; end; f {42}==[42,[],42]",
        "def f(a=[]); a<<42; end; f==[42] && f==[42]",
        "def f(a=raise('missing')); a; end; f(nil)==nil",
        "def f(a=1,z); end; begin; f; false; rescue ArgumentError; true; end",
        "def f(a=1); end; begin; f(1,2); false; rescue ArgumentError; true; end",
        "def f(a,b=raise('default'),z); end; begin; f(1); false; rescue ArgumentError; true; end",
        "def f(a=a); a; end; f==nil",
        "proc {|a=1,b| [a,b]}.call==[1,nil] && proc {|a=1,b| [a,b]}.call(4)==[1,4]",
        "proc {|a=1,b| [a,b]}.call(4,5,6)==[4,5]",
        "proc {|a,b,*r,c,d| [a,b,r,c,d]}.call(1,2,3)==[1,2,[],3,nil]",
        "proc {|a=1,*r| [a,r]}.call([2,3])==[[2,3],[]] && proc {|*r| r}.call([2,3])==[[2,3]]",
        "proc {|a,*r| [a,r]}.call([1,2])==[1,[2]] && proc {|*r,z| [r,z]}.call([1,2])==[[1],2]",
        "proc {|a=1,b=2| [a,b]}.call([3,4])==[3,4]",
        "p=proc {|a=40,&b| b.call(a)}; p.call {|x| x+2}==42",
        "def outer(); proc {|&b| [yield(),b.call]}; end; p=outer {40}; p.call {2}==[40,2]",
        "def f(&b); b; end; p=proc {42}; f(&p)==p && f(&nil)==nil",
        "def f(&b); b=proc {99}; yield(); end; f {42}==42",
        "def f(*r,&b); [r,b.call]; end; f(1,*[2,3],4,*nil,&proc {42})==[[1,2,3,4],42]",
        "def f(*r); r; end; f(*40,*false,*nil)==[40,false]",
        "class A; private; def to_a(); [40,2]; end; end; def f(*r); r; end; f(*A.new)==[40,2]",
        "class A; def to_a(); nil; end; end; def f(*r); r; end; a=A.new; f(*a)==[a]",
        "class A; def to_a(); 42; end; end; def f(*r); r; end; begin; f(*A.new); false; rescue TypeError; true; end",
        "class A; def to_ary(); [40,2]; end; end; def f(*r); r; end; a=A.new; f(*a)==[a]",
        "class A; private; def to_proc(); proc {42}; end; end; def f(&b); b.call; end; f(&A.new)==42",
        "def f(*r); r; end; class Array; def to_a(); raise('replacement'); end; def <<(x); raise('append'); end; end; f(*[40,2])==[40,2]",
        "class A; def to_proc(); nil; end; end; def f(); 1; end; begin; f(&A.new); false; rescue TypeError; true; end",
        "def f(); 1; end; begin; f(&42); false; rescue TypeError; true; end",
        "class Proc; def to_proc(); raise('replacement'); end; def call(); 99; end; end; def f(); yield(40); end; p=proc {|x| x+2}; f(&p)==42",
        "def f(*r); r; end; a=[1]; f(*a,a<<99)==[1,[1,99]]",
        "def f(*r); yield(*r); end; f(40,2){|a,b| a+b}==42",
        "def f(); yield(); end; f {break 42}==42",
        "def f(&b); g(&b); end; def g(); yield(); end; f {break 42}==42",
        "def f(&b); b; end; p=f {break 42}; begin; p.call; false; rescue LocalJumpError; true; end",
        "class B; def f(*r,&b); [r,b.call]; end; end; class C<B; def f(a=40,*r,z,&b); b=proc {99}; super; end; end; C.new.f(2){42}==[[40,2],42]",
        "class B; def f(*r); r; end; end; class C<B; def f(a=40,*r,z); a=1; r<<2; z=3; super; end; end; C.new.f(7)==[1,2,3]",
        "class B; def f(*r); r; end; end; class C<B; def f(*r); r=nil; super; end; end; C.new.f(1)==[]",
        "class B; def f(*r); r; end; end; class C<B; def f(*r); r=42; super; end; end; C.new.f==[42]",
        "class A; def to_a(); [40,2]; end; end; class B; def f(*r); r; end; end; class C<B; def f(*r); r=A.new; super; end; end; C.new.f==[40,2]",
        "class B; def f(*r); r; end; end; class C<B; def f(a=super,b=42); a; end; end; C.new.f==[nil,nil]",
        "class B; def f(*r); r; end; end; class C<B; def f(a=40,*r,z); proc {super}; end; end; p=C.new.f(2); p.call==[40,2]",
        "class B; def f(*r); r; end; end; class C<B; def f(a=40,*r,z); binding; end; end; b=C.new.f(2); b.eval('r=[1]; super')==[40,1,2]",
        "class B; def f(*r,&b); [r,b]; end; end; class C<B; def f(*r); super(*r,&nil); end; end; C.new.f(42){99}==[[42],nil]",
        "class B; def f(x); yield(x); end; end; class C<B; def f(a=40); super {|x| x+2}; end; end; C.new.f==42",
        "class C; def initialize(a=40,*r,&b); b.call(a,r); end; end; n=0; C.new(40,2){|a,r| n=a+r[0]}; n==42",
        "class B; end; class C<B; end; def B.to_a(); [40,2]; end; def f(*r); r; end; f(*C)==[40,2]"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope);
        ar_true(&scope,cases[i],NULL); ar_collect(s,&t); ar_close(&t,&scope);
    }
}
typedef struct ar_native { unsigned calls; } ar_native;
static rb_status ar_reenter(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *context) {
    ar_native *n=context; rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status;
    (void)self; AR(argc==1); ++n->calls;
    status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status!=RB_OK) return status;
    rb_collect(s);
    return rb_eval(scope,"a=40; r=[2]; 42",strlen("a=40; r=[2]; 42"),args,out);
}
static void ar_suspension(void) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,park; ar_native n={0};
    AR(rb_define_native(s,"ar_reenter",ar_reenter,&n)==RB_OK);
    ar_true(&scope,"def f(a=ar_reenter(binding),*r); [a,r]; end; f==[42,[2]]",NULL); AR(n.calls==1);
    ar_true(&scope,"class NativeArray; def to_a(); a=1; r=[]; ar_reenter(binding); [a,r[0]]; end; end; "
        "def take(a,b); a+b; end; take(*NativeArray.new)==42",NULL);
    ar_true(&scope,"class NativeBlock; def to_proc(); a=1; r=[]; ar_reenter(binding); proc {a+r[0]}; end; end; "
        "def call_block(); yield(); end; call_block(&NativeBlock.new)==42",NULL); AR(n.calls==3);
    b=ar_eval(&scope,"class B; def f(a,*r,z,&b); a+r[0]+z+b.call; end; end; class C<B; "
        "def f(a=(Fiber.yield(binding)),*r,z,&b); a=40; super; end; end; f=Fiber.new {C.new.f(0){0}}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); (void)ar_eval(&scope,"r=[2]; z=0",&park); ar_collect(s,&t);
    ar_number(&scope,"f.resume",&b,42);
    b=ar_eval(&scope,"class Conv; def to_a(); a=40; r=[2]; Fiber.yield(binding); [a,r[0]]; end; end; "
        "def sum(a,*r); a+r[0]; end; f=Fiber.new {sum(*Conv.new)}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); (void)ar_eval(&scope,"a=39; r=[3]",&park); ar_collect(s,&t);
    ar_number(&scope,"f.resume",&b,42);
    b=ar_eval(&scope,"class BC; def to_proc(); a=40; Fiber.yield(binding); proc {|x| a+x}; end; end; "
        "def use(&b); b.call(2); end; f=Fiber.new {use(&BC.new)}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_number(&scope,"f.resume",&b,42);
    b=ar_eval(&scope,"class SC; def to_a(); a=40; Fiber.yield(binding); [a,2]; end; end; "
        "class SB; def value(a,b); a+b; end; end; class SD<SB; def value(*r); r=SC.new; super; end; end; "
        "f=Fiber.new {SD.new.value}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); (void)park; ar_collect(s,&t); ar_number(&scope,"f.resume",&b,42);
    ar_close(&t,&scope);
}
static void ar_large(void) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope);
    char source[16000]; size_t used; unsigned i;
    used=(size_t)snprintf(source,sizeof(source),"a=[];");
    for (i=0;i<260;++i) used+=(size_t)snprintf(source+used,sizeof(source)-used,"a<<%u;",i);
    AR(snprintf(source+used,sizeof(source)-used,"class B; def f(*r); r; end; end; class C<B; def f(*r); super; end; end; "
        "x=C.new.f(*a); def pass(*r); yield(*r); end; y=pass(*a){|*r| r}; "
        "l=->(first,*r,last) {first+r.size+last}; z=pass(*a,&l); "
        "x.size==260 && x[259]==259 && y==x && C.new.f(*[42])==[42] && l.call(*a)==517 && z==517")>0);
    ar_true(&scope,source,NULL); ar_collect(s,&t); ar_close(&t,&scope);
}
static size_t ar_fault(unsigned mode, size_t fail) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,p,park,out;
    rb_status status; size_t start,calls;
    b=ar_eval(&scope,"n=0; done=0; reader=proc {n}; class Base; def value(a,*r,z,&b); a+r[0]+z+b.call; end; end; "
        "class Child<Base; def value(a=Fiber.yield(binding),*r,z,&b); a=40; super; end; end; "
        "f=Fiber.new {begin; value=Child.new.value(0){0}; n=n+value; ensure; done=9; end}; "
        "class Convert; def to_a(); [40,2]; end; def to_proc(); proc {|x| x+2}; end; end; "
        "def sum(a=40,*r,&b); if b; b.call(a); else; a+r[0]; end; end; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b);
    p=ar_eval(&scope,mode==0 ? "proc {sum(40,2)}" : mode==1 ? "proc {sum(*Convert.new)}" :
        mode==2 ? "proc {sum(&Convert.new)}" : "proc {Child.new.value(40,2,0){0}}",&b);
    ar_collect(s,&t); start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    AR(status==(fail ? RB_OOM : RB_OK));
    ar_idle(s); ar_collect(s,&t); t.deny=0;
    AR(rb_call(&scope,p,"call",0,NULL,&out)==RB_OK);
    (void)ar_eval(&scope,"r=[2]; z=0",&park); ar_collect(s,&t);
    ar_number(&scope,"f.resume",&b,42); ar_number(&scope,"reader.call",&b,42); ar_number(&scope,"done",&b,9);
    ar_close(&t,&scope); return calls;
}
static size_t ar_direct_fault(size_t fail) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle o,arg,out; rb_status status; size_t start,calls;
    o=ar_eval(&scope,"class Direct; def value(*r); r[0]; end; end; Direct.new",NULL);
    AR(rb_handle_push(&scope,rb_fixnum(42),&arg)==RB_OK); ar_collect(s,&t); start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,o,"value",1,&arg,&out); calls=t.calls-start;
    AR(status==(fail ? RB_OOM : RB_OK)); ar_idle(s); ar_collect(s,&t); t.deny=0;
    AR(rb_call(&scope,o,"value",1,&arg,&out)==RB_OK); AR(ar_value(&scope,out)==rb_fixnum(42));
    ar_close(&t,&scope); return calls;
}
static size_t ar_compile_fault(const char *source,size_t fail, int transient) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle text; rb_code *code;
    rb_status status; size_t start,calls;
    AR(rb_handle_push(&scope,rb_string_new(s,source,strlen(source)),&text)==RB_OK); ar_collect(s,&t);
    start=t.calls; t.transient=transient; if (fail) t.deny=start+fail;
    status=rb_compile_text(s,ar_value(&scope,text),NULL,&code); calls=t.calls-start;
    AR(status==(fail ? RB_OOM : RB_OK)); ar_collect(s,&t); t.deny=0;
    ar_number(&scope,source,NULL,42); ar_close(&t,&scope); return calls;
}
static size_t ar_compiler_fault(size_t fail, int transient) {
    return ar_compile_fault("class B; def value(a=40,*r,z,&b); a+r[0]+z+b.call; end; end; "
        "class C<B; def value(a=40,*r,z,&b); super; end; end; C.new.value(*[40,2,0],&proc {0})",fail,transient);
}
static void ar_malformed(void) {
    static const char *const sources[]={"def f(a,a); end","def f(a=1,a=2); end","def f(*r,*s); end",
        "def f(&b,a); end","def f(*r,a=1); end","def f(a=1,z,b=2); end","def f(*r=1); end",
        "def f(&b=1); end","f(&nil){42}","f(&nil,1)","yield(&nil)",
        "f(*)","def f(a=); end","proc {|a=1,z,b=2| 1}"};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); unsigned i; rb_handle out,root; rb_code *code;
    for (i=0;i<sizeof(sources)/sizeof(*sources);++i) {
        AR(rb_eval(&scope,sources[i],strlen(sources[i]),NULL,&out)==RB_EXCEPTION);
        AR(rb_header_of(ar_value(&scope,out))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYNTAX_ERROR]));
        ar_idle(s); ar_collect(s,&t);
    }
    root=ar_eval(&scope,"proc {|a=40,*r,&b| a}",NULL); code=((rb_proc *)rb_header_of(ar_value(&scope,root)))->code;
    code->argmap_offset=code->metadata_bytes;
    AR(rb_call(&scope,root,"call",0,NULL,&out)==RB_EXCEPTION); ar_idle(s); ar_collect(s,&t);
    ar_number(&scope,"40+2",NULL,42); ar_close(&t,&scope);
}
void rb_test_argument_summary(void) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope);
    rb_code code={0}; rb_parameters p; rb_target home={0,0}; unsigned i;
    rb_parameter map[3]={{2,RB_PARAM_PRE,0,RB_META_PARAMETER},{0,RB_PARAM_OPTIONAL,0,RB_META_PARAMETER},
                         {1,RB_PARAM_POST,0,RB_META_PARAMETER}};
    for (i=0;i<3;++i) {
        code.flags=code.local_count=i==2 ? 65535u : i*3u;
        AR(rb_parameters_read(s,&code,&p)==RB_OK && p.pre==code.local_count);
        AR(!p.optional && !p.post && !p.keyreq && !p.key && !p.nokey &&
           p.rest==RB_NO_INDEX && p.block==RB_NO_INDEX && p.keyrest==RB_NO_INDEX);
    }
    code.flags=C_ARGMAP|3u; code.local_count=3; code.metadata=(unsigned char *)map; code.metadata_bytes=sizeof(map);
    AR(rb_parameters_read(s,&code,&p)==RB_OK && p.pre==1 && p.optional==1 && p.post==1);
    for (i=0;i<8;++i) {
        rb_parameter saved=map[1];
        if (i==0) code.flags=4; else if (i==1) map[1].local=2;
        else if (i==2) map[1].flags=0; else if (i==3) map[1].default_pc=1;
        else if (i==4) map[1].kind=RB_PARAM_BLOCK; else if (i==5) map[1].kind=255;
        else if (i==6) map[1].local=3; else code.argmap_offset=code.metadata_bytes;
        AR(rb_parameters_read(s,&code,&p)==RB_EXCEPTION);
        AR(rb_push_code(s,&code,NULL,NULL,RB_NIL,home,0,0,RB_NO_INDEX)==RB_EXCEPTION);
        AR(rb_header_of(s->pending_error)->klass==(rb_class *)rb_header_of(s->core[RB_CORE_RUNTIME_ERROR]));
        { rb_string *m=(rb_string *)rb_header_of(((rb_exception *)rb_header_of(s->pending_error))->message);
          AR(m->length==26 && !memcmp(m->bytes,"invalid parameter metadata",26)); }
        map[1]=saved; code.flags=C_ARGMAP|3u; code.argmap_offset=0; ar_idle(s); ar_collect(s,&t);
    }
    /* Duplicate rejection on both bitmap words and the sparse fallback. */
    code.local_count=129;
    for (i=0;i<4;++i) {
        static const uint32_t slots[]={63,64,127,128};
        map[0].local=map[1].local=slots[i];
        AR(rb_parameters_read(s,&code,&p)==RB_EXCEPTION);
        ar_idle(s); ar_collect(s,&t);
    }
    map[0].local=63; map[1].local=127; map[2].local=128;
    AR(rb_parameters_read(s,&code,&p)==RB_OK);
    ar_true(&scope,"def plain(a,b); [a,b]; end; plain(40,2)==[40,2] && begin; plain([40,2]); false; rescue ArgumentError; true; end",NULL);
    ar_true(&scope,"p=proc {|a,b| [a,b]}; p.call([40,2])==[40,2] && p.call(40)==[40,nil] && p.call(40,2,9)==[40,2]",NULL);
    ar_true(&scope,"def emit(); yield([40,2]); end; emit {|a,b| a+b}==42 && begin; emit(&->(a,b) {a+b}); false; rescue ArgumentError; true; end",NULL);
    ar_true(&scope,"n=0; def mapped(a,b=raise('default'),z); end; begin; mapped(1); rescue ArgumentError; n=1; end; n==1",NULL);
    ar_true(&scope,"n=0; l=->(a=(n=n+1),z) {42}; begin; l.call; rescue ArgumentError; end; n==0 && l.call(0)==42 && n==1",NULL);
    ar_close(&t,&scope); puts("Argument summary: 5 valid/12 invalid metadata cases and 5 binding cases: passed");
}
#include "trailing_comma_cases.inc"
#include "underscore_cases.inc"
#include "fixed_block_cases.inc"
#include "head_rest_cases.inc"
#include "multi_rest_cases.inc"
#include "rest_post_cases.inc"
#include "middle_rest_cases.inc"
#include "wide_post_cases.inc"
#include "optional_head_cases.inc"
#include "wide_optional_cases.inc"
#include "two_defaults_cases.inc"
#include "default_chain_cases.inc"
#include "optional_only_cases.inc"
void rb_test_arguments(void) {
    size_t compiler,total=0,n,i; unsigned mode;
    rb_test_argument_summary(); tc_tests(); us_tests(); fb_tests(); hr_tests(); mr_tests(); rp_tests(); mid_tests(); wp_tests(); oh_tests(); wo_tests(); td_tests(); dc_tests(); oo_tests(); ar_semantics(); ar_suspension(); ar_large(); ar_malformed(); compiler=ar_compiler_fault(0,0);
    for (i=1;i<=compiler;++i) { (void)ar_compiler_fault(i,0); (void)ar_compiler_fault(i,1); }
    for (mode=0;mode<4;++mode) { n=ar_fault(mode,0); total+=n; for (i=1;i<=n;++i) (void)ar_fault(mode,i); }
    n=ar_direct_fault(0); total+=n; for (i=1;i<=n;++i) (void)ar_direct_fault(i);
    printf("Optional/rest/post/block arguments, splat conversions, super/default suspension, and %zu compiler + %zu execution failures: passed\n",2*compiler,total);
}

static void ar_lambda_semantics(void) {
    static const char *const cases[]={
        "l=-> {42}; l.lambda? && l.call==42 && l.arity==0 && l.parameters==[]",
        "l=->() {42}; l.call==42 && l.to_proc==l && l[]==42 && l.yield==42",
        "l=->(a=40,*r,z,&b) {b.call(a+r[0]+z)}; l.call(40,2,0){|n| n}==42",
        "l=-> a=40,*r,z {a+r.size+z}; l.call(2)==42",
        "l=->(a=40) do; return a+2; end; l.call==42",
        "l=lambda {|a=40| a+2}; l.lambda? && l.call==42",
        "l=lambda() do |a=40,*r,z| a+r.size+z; end; l.call(2)==42",
        "l=proc do |a=40| a+2; end; l.lambda?==false && l.call==42",
        "l=->(a=40) {a}; l.call(nil)==nil && l.call(false)==false",
        "begin; ->(a,b) {a+b}.call([40,2]); false; rescue ArgumentError; true; end",
        "begin; -> {42}.call(1); false; rescue ArgumentError; true; end",
        "begin; lambda {|a| a}.call; false; rescue ArgumentError; true; end",
        "begin; ->(a=40) {a}.call(1,2); false; rescue ArgumentError; true; end",
        "n=0; l=->(a,b=(n=n+1),z) {42}; begin; l.call(1); rescue ArgumentError; end; n==0",
        "l=->(a=40,*r) {[a,r]}; l.call([1,2])==[[1,2],[]]",
        "l=->(a,b=2,z) {[a,b,z]}; l.call(1,3)==[1,2,3] && l.call(1,2,3)==[1,2,3]",
        "l=->(a=(x=40),b=x+2,*r,z,&block) {b}; l.call(0)==42 && l.parameters==[[:opt,:a],[:opt,:b],[:rest,:r],[:req,:z],[:block,:block]]",
        "lambda {|a,b=1,*r,z,&b1| 42}.arity==-3 && proc {|a,b=1,*r,z,&b1| 42}.arity==-3",
        "lambda {|a,b=1,&b1| 42}.parameters==[[:req,:a],[:opt,:b],[:block,:b1]] && proc {|a,b=1,&b1| 42}.parameters==[[:opt,:a],[:opt,:b],[:block,:b1]]",
        "proc {|a,b=1| 42}.arity==1 && proc {|a=1| 42}.arity==0 && ->(a,b=1) {42}.arity==-2",
        "l=->(a) {a}; p=l.parameters; p<<:changed; l.parameters==[[:req,:a]]",
        "l=-> {42}; lambda(&l)==l",
        "p=proc {42}; begin; lambda(&p); false; rescue ArgumentError; p.lambda?==false; end",
        "def relay(&b); lambda(&b); end; begin; relay {42}; false; rescue ArgumentError; true; end",
        "begin; lambda; false; rescue ArgumentError; true; end",
        "begin; lambda(1){42}; false; rescue ArgumentError; true; end",
        "def lambda(&b); b; end; lambda {42}.lambda?==false && -> {42}.lambda?",
        "def lambda(&b); yield(); end; lambda {break 42}==42",
        "class L; def lambda(); super; end; end; begin; L.new.lambda {42}; false; rescue ArgumentError; true; end",
        "class Convert; def to_proc(); -> {42}; end; end; lambda(&Convert.new).call==42",
        "def make(); -> {return 42}; end; l=make; l.call==42 && l.call==42",
        "def make(); lambda {break 42}; end; l=make; l.call==42 && l.call==42",
        "def outer(); l=lambda {return 1}; l.call; 42; end; outer==42",
        "-> {proc {return 42}.call; 99}.call==42",
        "l=-> {proc {return 42}}; p=l.call; begin; p.call; false; rescue LocalJumpError; true; end",
        "-> {begin; proc {break 42}.call; false; rescue LocalJumpError; true; end}.call",
        "-> {n=[1].each {break 40}; return n+2}.call==42",
        "l=nil; l=->(n) {if n==0; return 40; else; l.call(n-1)+1; end}; l.call(2)==42",
        "n=0; l=-> {begin; return 42; ensure; n=n+1; end}; l.call==42 && n==1",
        "n=0; l=-> {begin; break 42; ensure; n=n+1; end}; l.call==42 && n==1",
        "l=-> {begin; return 99; ensure; break 42; end}; l.call==42",
        "l=-> {begin; break 99; ensure; next 42; end}; l.call==99",
        "l=-> {begin; return 99; ensure; next 42; end}; l.call==99",
        "l=-> {begin; next 99; ensure; next 42; end}; l.call==42",
        "l=-> {begin; 99; ensure; next 42; end}; l.call==42",
        "l=-> {begin; raise('old'); ensure; next 42; end}; begin; l.call; false; rescue RuntimeError => e; e.message=='old'; end",
        "l=-> {begin; return 99; ensure; begin; next 42; ensure; next 3; end; end}; l.call==99",
        "l=-> {begin; return 99; ensure; begin; raise('inner'); rescue; next 42; end; end}; l.call==42",
        "l=-> {begin; return 99; ensure; begin; next 42; ensure; break 3; end; end}; l.call==3",
        "l=proc {begin; raise('old'); ensure; next 42; end}; begin; l.call; false; rescue RuntimeError => e; e.message=='old'; end",
        "l=-> {begin; raise('old'); rescue RuntimeError; return 42; ensure; end}; l.call==42 && $!==nil",
        "def invoke(&b); yield(40); 42; end; invoke(&->(a) {return a})==42",
        "def invoke(&b); yield(40); 42; end; invoke(&->(a) {break a})==42",
        "def invoke(); yield([40,2]); end; begin; invoke(&->(a,b) {a+b}); false; rescue ArgumentError; true; end",
        "n=0; [40,2].each(&->(x) {n=n+x; break 99}); n==42",
        "n=0; [1,2].each(&lambda {|x| n=n+x; return 99}); n==3",
        "begin; {:x=>42}.each(&->(k,v) {v}); false; rescue ArgumentError; true; end",
        "n=0; {:x=>42}.each(&->(pair) {n=pair[1]; break 99}); n==42",
        "{}.fetch(:x,&->(k) {return 42})==42",
        "l=->(x) {return x+2}; Fiber.new(&l).resume(40)==42 && Fiber.new(&l).resume(40)==42",
        "l=->(x) {break x+2}; Fiber.new(&l).resume(40)==42",
        "l=->(x) {x}; f=Fiber.new(&l); begin; f.resume; false; rescue ArgumentError; true; end",
        "def outer(); ->(&b) {[yield(),b.call]}; end; l=outer {40}; l.call {2}==[40,2]",
        "class B; def f(a); a+2; end; end; class C<B; def f(a=40); -> {super}; end; end; l=C.new.f; l.call==42",
        "class B; def f(a); yield(a); end; end; class C<B; def f(a=40); ->(&b) {super}; end; end; l=C.new.f {|x| x+2}; l.call {99}==42",
        "-> {binding.eval('return 42'); 99}.call==42",
        "b=-> {binding}.call; begin; b.eval('return 42'); false; rescue LocalJumpError; true; end",
        "-> {begin; binding.eval('break 42'); false; rescue SyntaxError; true; end}.call",
        "-> {begin; binding.eval('next 42'); false; rescue SyntaxError; true; end}.call",
        "l=->(h,k) {42}; h=Hash.new(&l); h.default_proc==l && h[:x]==42",
        "l=->(h,k=0) {42}; h={}; h.default_proc=l; h[:x]==42",
        "l=->(h,k,*r) {42}; h={}; h.default_proc=l; h[:x]==42",
        "l=->(h=1) {42}; h=Hash.new(&l); begin; h[:x]; false; rescue ArgumentError; h.default_proc==l; end",
        "l=->(a,b,c) {42}; h=Hash.new(9); begin; h.default_proc=l; false; rescue TypeError; h.default==9 && h.default_proc==nil; end",
        "begin; Hash.new(&->(a) {42}); false; rescue TypeError; true; end",
        "l=->(a,b,c,*r) {42}; h={}; begin; h.default_proc=l; false; rescue TypeError; h.default_proc==nil; end",
        "h={}; old=->(a,b) {40}; h.default_proc=old; begin; h.default_proc=->(a) {42}; false; rescue TypeError; h.default_proc==old && h[:x]==40; end",
        "class Conv; def to_proc(); ->(a) {42}; end; end; h=Hash.new(9); begin; h.default_proc=Conv.new; false; rescue TypeError; h.default==9; end",
        "class Proc; def arity(); 2; end; def lambda?(); false; end; end; h={}; begin; h.default_proc=->(a) {42}; false; rescue TypeError; true; end",
        "class Array; def <<(x); raise('append'); end; end; ->(a) {a}.parameters==[[:req,:a]]",
        "l=->(x) {x+2}; class Proc; def call(x); 99; end; end; l[40]==42 && l.yield(40)==42 && l.call(40)==99",
        "class Proc; def call(); 99; end; end; def invoke(); yield(40); end; invoke(&->(a) {a+2})==42",
        "lambda=9; lambda do; 42; end.call==42"
    };
    unsigned i;
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope);
        ar_true(&scope,cases[i],NULL); ar_collect(s,&t); ar_close(&t,&scope);
    }
}
static rb_status ar_lambda_native(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                                  const rb_handle *args, rb_handle *out, void *context) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status; const char *source=context;
    (void)self; AR(argc==1);
    status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status!=RB_OK) return status;
    rb_collect(s); return rb_eval(scope,source,strlen(source),args,out);
}
static void ar_lambda_suspension(void) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,one,two,park;
    AR(rb_define_native(s,"lambda_return",ar_lambda_native,"return 42")==RB_OK);
    AR(rb_define_native(s,"lambda_mutate",ar_lambda_native,"r=[2]; a=40; 40")==RB_OK);
    ar_true(&scope,"n=0; l=-> {begin; lambda_return(binding); 99; ensure; n=1; end}; l.call==42 && n==1",NULL);
    ar_true(&scope,"l=->(a=lambda_mutate(binding),*r) {a+r[0]}; l.call==42",NULL);
    b=ar_eval(&scope,"done=0; l=->(a=Fiber.yield(binding),*r,z,&b) {begin; return a+r[0]+z+b.call; ensure; done=done+1; end}; "
        "f=Fiber.new {l.call(0){0}}; g=Fiber.new {l.call(0){0}}; binding",NULL);
    one=ar_eval(&scope,"f.resume",&b); two=ar_eval(&scope,"g.resume",&b);
    (void)ar_eval(&scope,"r=[2]; z=0",&one); (void)ar_eval(&scope,"r=[1]; z=0",&two); ar_collect(s,&t);
    ar_number(&scope,"f.resume(40)",&b,42); ar_number(&scope,"g.resume(41)",&b,42); ar_number(&scope,"done",&b,2);
    b=ar_eval(&scope,"n=0; l=-> {begin; break 42; ensure; Fiber.yield(binding); n=n+1; next 99; end}; f=Fiber.new {l.call}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); (void)ar_eval(&scope,"n=40",&park); ar_collect(s,&t);
    ar_number(&scope,"f.resume",&b,42); ar_number(&scope,"n",&b,41);
    b=ar_eval(&scope,"h=Hash.new(9); class LC; def to_proc(); h=Fiber.yield(binding); h.default=40; ->(x) {42}; end; end; "
        "f=Fiber.new {begin; h.default_proc=LC.new; rescue TypeError; h.default+2; end}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); (void)park; ar_collect(s,&t); ar_number(&scope,"f.resume(h)",&b,42);
    ar_true(&scope,"h.default==40 && h.default_proc==nil",&b);
    b=ar_eval(&scope,"class LC; def to_proc(); Fiber.yield(binding); ->(h,k) {42}; end; end; "
        "f=Fiber.new {h.default_proc=LC.new; h[:x]}; binding",&b);
    park=ar_eval(&scope,"f.resume",&b); (void)park; ar_collect(s,&t); ar_number(&scope,"f.resume",&b,42);
    ar_close(&t,&scope);
}
static const char *const lambda_source=
    "outer=40; l=lambda do |a=(x=outer),*r,z,&b| begin; return b.call(a+r[0]+z); ensure; x=0; end; end; "
    "identity=->(n) do; break n; end; l.call(*[40,2,0],&identity)";
static size_t ar_lambda_compile(size_t fail, int transient) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle text; rb_code *code;
    rb_status status; size_t start,calls;
    AR(rb_handle_push(&scope,rb_string_new(s,lambda_source,strlen(lambda_source)),&text)==RB_OK); ar_collect(s,&t);
    start=t.calls; t.transient=transient; if (fail) t.deny=start+fail;
    status=rb_compile_text(s,ar_value(&scope,text),NULL,&code); calls=t.calls-start;
    AR(status==(fail ? RB_OOM : RB_OK)); ar_collect(s,&t); t.deny=0;
    ar_number(&scope,lambda_source,NULL,42); ar_close(&t,&scope); return calls;
}
static size_t ar_lambda_fault(unsigned mode, size_t fail) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,park,p,out,arg;
    rb_status status; size_t start,calls;
    b=ar_eval(&scope,"n=0; done=0; reader=proc {n}; l=->(a=Fiber.yield(binding),*r,z) {begin; n=n+a+r[0]+z; return n; ensure; done=9; end}; "
        "f=Fiber.new {l.call(0)}; h=Hash.new(9); class Valid; def to_proc(); ->(h,k) {42}; end; end; "
        "target=->(a=(local=40),b=2,*r,z,&block) {a+b+z}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b);
    p=ar_eval(&scope,mode==0 ? "proc {target.call(40,2,0)}" : mode==1 ? "proc {target.parameters}" :
        mode==2 ? "proc {lambda {|a=40,*r| a+r.size}}" : mode==3 ? "proc {h.default_proc=Valid.new; h[:x]}" :
        mode==4 ? "proc {l=-> {begin; return 42; ensure; 'saved'+''; end}; l.call}" :
        mode==5 ? "target" : mode==6 ? "proc {h.default_proc=->(x) {42}}" :
        "proc {callback=-> {begin; 'body'+''; ensure; next 42; end}; callback.call}",&b);
    AR(rb_handle_push(&scope,rb_fixnum(0),&arg)==RB_OK);
    ar_collect(s,&t); start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,p,"call",mode==5 ? 1 : 0,mode==5 ? &arg : NULL,&out); calls=t.calls-start;
    AR(status==(fail ? RB_OOM : mode==6 ? RB_EXCEPTION : RB_OK)); ar_idle(s); ar_collect(s,&t); t.deny=0;
    AR(rb_call(&scope,p,"call",mode==5 ? 1 : 0,mode==5 ? &arg : NULL,&out)==(mode==6 ? RB_EXCEPTION : RB_OK));
    if (mode==6) ar_true(&scope,"h.default==9 && h.default_proc==nil",&b);
    (void)ar_eval(&scope,"r=[2]; z=0",&park); ar_collect(s,&t);
    ar_number(&scope,"f.resume(40)",&b,42); ar_number(&scope,"reader.call",&b,42); ar_number(&scope,"done",&b,9);
    ar_close(&t,&scope); return calls;
}
static void ar_lambda_malformed(void) {
    static const char *const sources[]={"->(a,a){42}","->(a=1,*r,*s){42}","->(a=){}","->(a)",
        "->(a){|b| 42}","->(a do 42 end","->(&b,a){42}","->(*r,a=1){42}","-> {42; end",
        "lambda(&nil) {42}","lambda(&nil) do; 42; end","->(a=1,z,b=2){42}"};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); unsigned i; rb_handle out;
    for (i=0;i<sizeof(sources)/sizeof(*sources);++i) {
        AR(rb_eval(&scope,sources[i],strlen(sources[i]),NULL,&out)==RB_EXCEPTION);
        AR(rb_header_of(ar_value(&scope,out))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYNTAX_ERROR]));
        ar_idle(s); ar_collect(s,&t);
    }
    ar_number(&scope,"-> {42}.call",NULL,42); ar_close(&t,&scope);
}
void rb_test_lambdas(void) {
    size_t compiler,total=0,n,i; unsigned mode;
    ar_lambda_semantics(); ar_lambda_suspension(); ar_lambda_malformed(); compiler=ar_lambda_compile(0,0);
    for (i=1;i<=compiler;++i) { (void)ar_lambda_compile(i,0); (void)ar_lambda_compile(i,1); }
    for (mode=0;mode<8;++mode) { n=ar_lambda_fault(mode,0); total+=n; for (i=1;i<=n;++i) (void)ar_lambda_fault(mode,i); }
    printf("Lambda arity/control, Proc reflection, Hash defaults, retained/native recovery, and %zu compiler + %zu execution failures: passed\n",2*compiler,total);
}

static void ar_keyword_semantics(void) {
    static const char *const cases[]={
        "def f(a:,b:2); [a,b]; end; f(a:40)==[40,2] && f(b:nil,a:false)==[false,nil]",
        "def f(a:40,b:a+2); [a,b]; end; f==[40,42] && f(a:1)==[1,3] && f(a:nil,b:false)==[nil,false]",
        "def f(p=1,*r,z,a:,b:2,**k,&block); [p,r,z,a,b,k,block.call]; end; f(3,a:4,c:5){6}==[1,[],3,4,2,{c:5},6]",
        "def f(**r); r; end; h={a:1}; x=f(**h); x[:a]=2; h[:a]==1 && f=={} && f(**nil)=={} && f(**{})=={}",
        "def f(*r); r; end; f(**nil)==[] && f(**{})==[] && f(a:1)==[{a:1}] && f({})==[{}]",
        "def f(a); a; end; h={a:1}; k=f(**h); k[:a]=2; h[:a]==1 && k[:a]==2",
        "def f(a:,**r); [a,r]; end; f(**{a:1,b:2},a:40,**{b:3})==[40,{b:3}]",
        "a=40; b=2; def f(a:,b:); a+b; end; f(a:,b:)==42 && {a:,b:}=={a:40,b:2}",
        "def f(**r); r; end; f('a'=>40,2=>2)=={'a'=>40,2=>2}",
        "class H<Hash; end; h=H.new(8); h[:a]=1; def f(**r); r; end; k=f(**h); k.class==H && k.default==8",
        "h={a:1}.compare_by_identity; def f(a:0,**r); r; end; k=f(**h); k.empty? && k.compare_by_identity?",
        "class H<Hash; end; h=H.new(8); h[:a]=1; def f(**r); r; end; k=f(**h,**{}); k.class==Hash && k.default==nil",
        "class C; private; def to_hash(); {a:42}; end; end; def f(a:); a; end; f(**C.new)==42",
        "class C; def to_hash(); nil; end; end; def f(**k); k; end; begin; f(**C.new); false; rescue TypeError; true; end",
        "def f(**k); k; end; begin; f(**3); false; rescue TypeError; true; end",
        "class Hash; def to_hash(); raise('conversion'); end; def []=(a,b); raise('store'); end; def [](a); raise('get'); end; end; def f(a:); a; end; f(**{a:42})==42",
        "class Symbol; def hash(); raise('hash'); end; def eql?(x); raise('eql'); end; end; def f(a:,**k); a; end; f(a:42,b:2)==42",
        "def f(a:); a; end; begin; f({a:42}); false; rescue ArgumentError; true; end",
        "def f(a:); a; end; begin; f; false; rescue ArgumentError; true; end",
        "def f(a:1); a; end; begin; f(b:2); false; rescue ArgumentError; true; end",
        "n=0; p=proc {|a:(n=n+1)| a}; begin; p.call(b:2); rescue ArgumentError; end; n==0",
        "n=0; p=proc {|a=(n=n+1),b:| a}; begin; p.call; rescue ArgumentError; end; n==0",
        "p=proc {|a:,**r| a}; begin; p.call(1,2); false; rescue ArgumentError; true; end",
        "p=proc {|a:1| a}; begin; p.call(b:2); false; rescue ArgumentError; true; end",
        "def f(**nil); 42; end; f==42 && f(**nil)==42 && f(**{})==42 && begin; f(a:1); false; rescue ArgumentError=>e; e.message=='no keywords accepted'; end",
        "p=proc {|a,b| [a,b]}; p.call([1,2],**{})==[1,2] && p.call([1,2],**nil)==[1,2]",
        "p=proc {|a,b,**k| [a,b,k]}; p.call([1,2])==[1,2,{}] && p.call([1,2],**{})==[[1,2],nil,{}] && p.call([1,2],x:3)==[[1,2],nil,{x:3}]",
        "p=proc {|a,b,**k| [a,b,k]}; p.call([1,2],**nil)==[[1,2],nil,{}]",
        "p=proc {|a,b,**nil| [a,b]}; p.call([1,2])==[1,2] && p.call([1,2],**{})==[[1,2],nil] && p.call([1,2],**nil)==[[1,2],nil]",
        "p=proc {|a,b=9,z:0| [a,b,z]}; p.call([1,2])==[1,2,0] && p.call([1,2],**{})==[[1,2],9,0]",
        "l=->(a:,b:2) {a+b}; l.call(a:40)==42 && l[a:40]==42 && l.yield(a:40)==42",
        "->(a:1,b:,c:2,d:,**r) {}.parameters==[[:keyreq,:b],[:keyreq,:d],[:key,:a],[:key,:c],[:keyrest,:r]]",
        "proc {|a:,**r|}.arity==1 && proc {|a:1|}.arity==0 && ->(a:1) {}.arity==-1 && ->(a:,b:1) {}.arity==1",
        "->(**nil) {}.parameters==[[:nokey]] && ->(*) {}.parameters==[[:rest,:*]] && ->(**) {}.parameters==[[:keyrest,:**]] && ->(&) {}.parameters==[[:block,:&]]",
        "def f(); yield(a:40,b:2); end; f {|a:,b:| a+b}==42",
        "class Proc; def call(); raise('call'); end; end; def f(); yield(a:42); end; f(&->(a:) {a})==42",
        "class C; def initialize(a:,&b); b.call(a); end; end; n=0; C.new(a:42){|a| n=a}; n==42",
        "Fiber.new {|a:| a}.resume(a:42)==42",
        "f=Fiber.new {v=Fiber.yield(a:42); v}; f.resume=={a:42} && f.resume(b:2)=={b:2}",
        "f=Fiber.new {v=Fiber.yield(1,a:42); v}; f.resume==[1,{a:42}] && f.resume(2,b:3)==[2,{b:3}]",
        "class B; def f(**r); r; end; end; class C<B; def f(a:1,**r); r[:a]=9; a=2; super; end; end; C.new.f(b:3)=={b:3,a:2}",
        "class V; private; def to_hash(); {a:42}; end; end; class B; def f(**r); r; end; end; class C<B; def f(**r); r=V.new; super; end; end; C.new.f=={a:42}",
        "class B; def f(**r); r; end; end; class C<B; def f(**r); r=nil; super; end; end; C.new.f=={}",
        "class B; def f(**r); r; end; end; class C<B; def f(**r); r=3; super; end; end; begin; C.new.f; false; rescue TypeError; true; end",
        "class B; def f(a:); a; end; end; class C<B; def f(**); super; end; end; C.new.f(a:42)==42",
        "class B; def f(a:); a; end; end; class C<B; def f(a:); binding; end; end; b=C.new.f(a:1); b.eval('a=42; super')==42",
        "class B; def f(a:); a; end; end; class C<B; def f(a:); proc {super}; end; end; C.new.f(a:42).call==42",
        "def sink(*r,**k,&b); [r,k,b.call]; end; def pass(...); sink(...); end; pass(1,a:2){42}==[[1],{a:2},42]",
        "def sink(a,b:); a+b; end; def pass(x,...); sink(x,...); end; pass(40,b:2)==42",
        "def sink(*r,**k); [r,k]; end; def pass(*,**); sink(*,**); end; pass(1,a:2)==[[1],{a:2}]",
        "def sink(); yield(a:42); end; def pass(&); sink(&); end; pass {|a:| a}==42",
        "def pass(...); proc {sink(...)}; end; def sink(a:); a; end; pass(a:42).call==42",
        "def pass(...); binding; end; def sink(a:); a; end; begin; pass(a:42).eval('sink(...)'); false; rescue SyntaxError; true; end",
        "def sink(**r); yield(**r); end; def pass(...); sink(...); end; pass(a:42){|a:| break a}==42",
        "def f(...); g(...); end; def g(*r,**k); [r,k]; end; f(**nil)==[[],{}] && f(**{})==[[],{}]",
        "class E; def each(a:,**r); yield(a:a); 42; end; end; e=E.new.to_enum(:each,a:1,b:2); e.next_values==[{a:1}] && e.each {|**k| k}==42",
        "class E; def each(*r,**k); yield(r,k); end; end; e=E.new.to_enum(:each,a:1); e.each {|r,k| [r,k]}==[[],{a:1}] && e.each(2){|r,k| [r,k]}==[[{a:1},2],{}] && e.each(b:2){|r,k| [r,k]}==[[{a:1},{b:2}],{}]",
        "class E; def each(a:); yield(a); end; end; e=E.new.to_enum(:each,a:42); e.each(**{}){|a| a}==42 && e.each.next==42",
        "h={a:1}; def f(**r); r; end; f(**h,b:(h[:a]=2))=={a:1,b:2} && h[:a]==2",
        "class K; def hash(); 1; end; end; k=K.new; h={k=>1}; def k.hash(); raise('rehash'); end; def f(**r); r; end; f(**h).values==[1]",
        "class K; def hash(); 1; end; end; k=K.new; h={k=>1}; def k.hash(); raise('rehash'); end; def f(**r); r; end; begin; f(**h,**{}); false; rescue=>e; e.message=='rehash'; end",
        "class K; def hash(); 1; end; end; k=K.new; h={k=>1,b:2}; def k.hash(); Fiber.yield(:hash); 1; end; def f(**r); r; end; p=Fiber.new {f(**h,x:(Fiber.yield(:x)),y:(Fiber.yield(:y)),**{})}; p.resume==:hash && p.resume==:x && p.resume==:y && p.resume[:b]==2",
        "class K; def hash(); Fiber.yield(:hash); 1; end; end; def f(**r); r; end; p=Fiber.new {f(K.new=>(Fiber.yield(:first)),b:(Fiber.yield(:second)))}; p.resume==:first && p.resume==:second && p.resume==:hash && p.resume.size==2",
        "class K; def hash(); 1; end; end; k=K.new; h={k=>1,b:2}; def k.hash(); Fiber.yield(:hash); 1; end; def f(**r); r; end; p=Fiber.new {f(**h,**{})}; p.resume; h[:b]=42; p.resume[:b]==42",
        "class K; def hash(); 1; end; end; k=K.new; h={k=>1}; def k.hash(); Fiber.yield(:hash); 1; end; def f(**r); r; end; p=Fiber.new {f(**h,**{})}; p.resume; n=begin; h[:b]=42; false; rescue RuntimeError; true; end; p.resume; h[:b]=42; n && h[:b]==42",
        "class H<Hash; end; h=H.new(8); h[:a]=1; k={**h}; k.class==Hash && k.default==nil && k[:a]==1 && {**nil}=={}",
        "h={a:1}; {x:2,**h,a:42}=={x:2,a:42}",
        "class E; def each(*r,**k); yield(r,k); end; end; e=E.new.to_enum(:each,**nil); e.each(2){|r,k| [r,k]}==[[2],{}]",
        "class E; end; e=E.new.to_enum(:each,a:42){|a:| a}; e.size==42",
        "def pass(...); sink(...); end; def sink(*r,**k); [r,k]; end; pass({a:42})==[[{a:42}],{}]"
    };
    unsigned i;
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope);
        ar_true(&scope,cases[i],NULL); ar_collect(s,&t); ar_close(&t,&scope);
    }
}
static void ar_keyword_suspension(void) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,park;
    AR(rb_define_native(s,"key_mutate",ar_lambda_native,"a=40; r={b:2}; 40")==RB_OK);
    AR(rb_define_native(s,"key_return",ar_lambda_native,"return 42")==RB_OK);
    ar_true(&scope,"def f(a:key_mutate(binding),**r); a+r[:b]; end; f==42",NULL);
    ar_true(&scope,"class NativeKeys; private; def to_hash(); a=0; r={}; key_mutate(binding); {a:a,**r}; end; end; def f(a:,b:); a+b; end; f(**NativeKeys.new)==42",NULL);
    ar_true(&scope,"l=->(a:key_return(binding)) {99}; l.call==42",NULL);
    ar_true(&scope,"class K; def hash(); key_mutate(binding); 1; end; end; def f(**r); r.size; end; f(**{K.new=>42},**{})==1",NULL);
    b=ar_eval(&scope,"class B; def f(a:,**r); a+r[:b]; end; end; class C<B; def f(a:Fiber.yield(binding),**r); super; end; end; "
        "f=Fiber.new {C.new.f(b:2)}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); (void)ar_eval(&scope,"r[:b]=3",&park); ar_collect(s,&t);
    ar_number(&scope,"f.resume(39)",&b,42); ar_number(&scope,"a+r[:b]",&park,42);
    b=ar_eval(&scope,"class C; private; def to_hash(); a=40; r={b:2}; Fiber.yield(binding); {a:a,**r}; end; end; "
        "def f(a:,b:); a+b; end; p=Fiber.new {f(**C.new)}; binding",NULL);
    park=ar_eval(&scope,"p.resume",&b); (void)ar_eval(&scope,"a=39; r[:b]=3",&park); ar_collect(s,&t);
    ar_number(&scope,"p.resume",&b,42);
    b=ar_eval(&scope,"class B; def f(a:,**r); a+r[:b]; end; end; class C<B; def f(a:1,**r); "
        "r=Convert.new; super; end; end; class Convert; def to_hash(); Fiber.yield(binding); {a:99,b:2}; end; end; "
        "f=Fiber.new {C.new.f(a:40)}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_number(&scope,"f.resume",&b,42);
    b=ar_eval(&scope,"class K; def hash(); 1; end; end; k=K.new; h={k=>1,b:2}; def k.hash(); Fiber.yield(binding); 1; end; "
        "def f(**r); r[:b]; end; f=Fiber.new {f(**h,**{})}; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); (void)ar_eval(&scope,"h[:b]=42",&b); ar_collect(s,&t);
    ar_number(&scope,"f.resume",&b,42); ar_true(&scope,"h[:c]=1; h[:c]==1",&b);
    ar_close(&t,&scope);
}
static void ar_keyword_large(void) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); char source[24000]; size_t used; unsigned i;
    used=(size_t)snprintf(source,sizeof(source),"a=[]; h={};");
    for (i=0;i<260;++i) used+=(size_t)snprintf(source+used,sizeof(source)-used,"a<<%u;h[%u]=%u;",i,i,i);
    AR(snprintf(source+used,sizeof(source)-used,
        "def f(*r,a:40,**k); [r.size,a,k.size]; end; def pass(...); f(...); end; "
        "x=pass(*a,**h,a:42); def y(*r,**k); yield(*r,**k); end; "
        "z=y(*a,**h,a:42){|*r,a:,**k| [r.size,a,k.size]}; "
        "q=Fiber.new {|*r,a:,**k| [r.size,a,k.size]}.resume(*a,**h,a:42); "
        "class E; def each(*r,a:,**k); yield(r.size,a,k.size); end; end; "
        "e=E.new.to_enum(:each,*a,**h,a:42); x==[260,42,260] && z==x && q==x && e.next_values==x")>0);
    ar_true(&scope,source,NULL); ar_collect(s,&t); ar_close(&t,&scope);
}
static const char *const keyword_source=
    "class B; def f(a:40,**r,&b); b.call(a:a+r[:b]); end; end; class C<B; def f(a:40,**r,&b); super; end; end; "
    "def pass(...); C.new.f(...); end; h={**{b:2}}; pass(**h,a:40,&->(a:) {a})";
static size_t ar_keyword_compile(size_t fail, int transient) {
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle text; rb_code *code;
    rb_status status; size_t start,calls;
    AR(rb_handle_push(&scope,rb_string_new(s,keyword_source,strlen(keyword_source)),&text)==RB_OK); ar_collect(s,&t);
    start=t.calls; t.transient=transient; if (fail) t.deny=start+fail;
    status=rb_compile_text(s,ar_value(&scope,text),NULL,&code); calls=t.calls-start;
    AR(status==(fail ? RB_OOM : RB_OK)); AR(fail ? code==NULL : code!=NULL); ar_collect(s,&t); t.deny=0;
    ar_number(&scope,keyword_source,NULL,42); ar_close(&t,&scope); return calls;
}
static size_t ar_keyword_fault(unsigned mode, size_t fail) {
    static const char *const operations[]={
        "proc {sum(a:40,b:2)}", "proc {sum(**Convert.new)}", "proc {sum(**h,**{a:40})}",
        "proc {Child.new.value(a:40,b:2)}", "proc {->(a:40,b:,**r) {}.parameters}",
        "proc {Fiber.new(&->(a:) {a}).resume(a:42)}", "proc {e=E.new.to_enum(:each,a:42); e.next}",
        "proc {sum(a:40,c:2)}", "proc {all(**source,**{})}", "proc {pass(a:40,b:2)}"
    };
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,park,p,out;
    rb_status status; size_t start,calls;
    b=ar_eval(&scope,"n=0; done=0; reader=proc {n}; class Base; def value(a:,**r); a+r[:b]; end; end; "
        "class Child<Base; def value(a:Fiber.yield(binding),**r); super; end; end; "
        "f=Fiber.new {begin; n=Child.new.value(b:2); ensure; done=9; end}; "
        "class Convert; private; def to_hash(); {a:40,b:2}; end; end; "
        "def sum(a:,b:); a+b; end; def pass(...); sum(...); end; def all(**r); r; end; h={b:2}; "
        "class K; def hash(); 'allocated'+''; 1; end; end; source={K.new=>42,b:2}; "
        "class E; def each(a:); yield(a:a); end; end; binding",NULL);
    park=ar_eval(&scope,"f.resume",&b); p=ar_eval(&scope,operations[mode],&b);
    ar_collect(s,&t); start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    AR(status==(fail ? RB_OOM : mode==7 ? RB_EXCEPTION : RB_OK)); ar_idle(s); ar_collect(s,&t); t.deny=0;
    AR(rb_call(&scope,p,"call",0,NULL,&out)==(mode==7 ? RB_EXCEPTION : RB_OK));
    ar_true(&scope,"source[:after]=42; source[:after]==42",&b);
    (void)ar_eval(&scope,"r[:b]=3",&park); ar_collect(s,&t);
    ar_number(&scope,"f.resume(39)",&b,42); ar_number(&scope,"reader.call",&b,42); ar_number(&scope,"done",&b,9);
    ar_close(&t,&scope); return calls;
}
static void ar_keyword_malformed(void) {
    static const char *const sources[]={"def f(a:,a:); end","def f(a:1,a:2); end","def f(a:,b); end",
        "def f(**r,a:); end","def f(a:,**nil); end","def f(**nil,**r); end","def f(**r,**s); end",
        "def f(&b,**r); end","def f(...,a); end","def f(*r,...); end","f(...)","f(**)","f(a:1,2)",
        "f(a:1,*[2])","def f(...); yield(...); end","proc {|...|}","a[k:1]=42","{**}"};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); unsigned i; rb_handle out;
    for (i=0;i<sizeof(sources)/sizeof(*sources);++i) {
        AR(rb_eval(&scope,sources[i],strlen(sources[i]),NULL,&out)==RB_EXCEPTION);
        AR(rb_header_of(ar_value(&scope,out))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYNTAX_ERROR]));
        ar_idle(s); ar_collect(s,&t);
    }
    ar_number(&scope,"->(a:40,b:2) {a+b}.call",NULL,42); ar_close(&t,&scope);
}
void rb_test_keywords(void) {
    size_t compiler,total=0,n,i; unsigned mode;
    ar_keyword_semantics(); ar_keyword_suspension(); ar_keyword_large(); ar_keyword_malformed();
    compiler=ar_keyword_compile(0,0);
    for (i=1;i<=compiler;++i) { (void)ar_keyword_compile(i,0); (void)ar_keyword_compile(i,1); }
    for (mode=0;mode<10;++mode) { n=ar_keyword_fault(mode,0); total+=n; for (i=1;i<=n;++i) (void)ar_keyword_fault(mode,i); }
    printf("Keywords/double splats/forwarding, raw transport, native/Binding retention, and %zu compiler + %zu execution failures: passed\n",2*compiler,total);
}
