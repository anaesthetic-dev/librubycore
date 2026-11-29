#include "../src/rb_internal.h"
#include <stdio.h>

/* Hand-authored Ruby 3.4.1 expectations: syntax/exceptions_rdoc.html,
 * Exception.html, Kernel.html and Module.html at https://ruby-doc.org/3.4.1/.
 * Composite callback/GC/failure cases are project fixtures, not reference runs. */
#define RE(c) do { if (!(c)) { fprintf(stderr,"%s:%d: rescue: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union re_allocation { rb_test_alignment align; size_t bytes; } re_allocation;
typedef struct re_tracker { size_t bytes, calls, deny, moves; int persistent, no_alloc; } re_tracker;
static void *re_allocate(void *context, void *old, size_t before, size_t after) {
    re_tracker *t = context; re_allocation *a = old ? (re_allocation *)old-1 : NULL, *b;
    RE(a ? a->bytes == before : !before);
    if (!after) { if (a) { t->bytes -= before; memset(old,0xa5,before); free(a); } return NULL; }
    RE(!t->no_alloc); ++t->calls;
    if (t->deny && (t->calls == t->deny || (t->persistent && t->calls > t->deny))) return NULL;
    b = malloc(sizeof(*b)+after); RE(b); b->bytes = after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); ++t->moves; }
    t->bytes = t->bytes-before+after; return b+1;
}
static rb_state *re_open(re_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config = {re_allocate,t,32u*1024u*1024u};
    RE(rb_open(&config,&s) == RB_OK); s->flags |= RB_STRESS;
    RE(rb_scope_open(s,scope) == RB_OK); return s;
}
static void re_idle(rb_state *s) {
    RE(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    RE(!s->current->open_upvalues && s->current->transfer.kind == RB_X_NONE);
    RE(s->current->handled_exception == RB_NIL);
}
static void re_collect(rb_state *s, re_tracker *t) {
    t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0;
}
static void re_close(re_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; re_idle(s); RE(s->gc.allocated_bytes == t->bytes);
    RE(rb_scope_close(scope) == RB_OK); rb_close(s); RE(!t->bytes);
}
static rb_handle re_root(rb_handle_scope *scope, rb_value value) {
    rb_handle out; RE(rb_handle_push(scope,value,&out) == RB_OK); return out;
}
static rb_value re_value(rb_handle_scope *scope, rb_handle handle) {
    rb_value value; RE(rb_handle_get(scope,handle,&value) == RB_OK); return value;
}
static rb_handle re_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle out; rb_status status=rb_eval(scope,source,strlen(source),binding,&out);
    if (status != RB_OK) {
        char text[200]; size_t length;
        fprintf(stderr,"rescue status %u: %s\n",(unsigned)status,source);
        if (rb_copy_string(scope,out,text,sizeof(text),&length) == RB_OK) fprintf(stderr,"%.*s\n",(int)length,text);
    }
    RE(status == RB_OK); return out;
}
static void re_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle out=re_eval(scope,source,binding); int64_t number;
    RE(rb_get_integer(scope,out,&number) == RB_OK && number == expected);
}
static void re_true(rb_handle_scope *scope, const char *source) {
    if (re_value(scope,re_eval(scope,source,NULL)) != RB_TRUE) {
        fprintf(stderr,"rescue expectation false: %s\n",source); RE(0);
    }
}
static void re_error(rb_handle_scope *scope, const char *source, const rb_handle *binding, unsigned klass) {
    rb_handle out; rb_value v;
    RE(rb_eval(scope,source,strlen(source),binding,&out) == RB_EXCEPTION);
    v=re_value(scope,out); RE(rb_type(v,RB_T_EXCEPTION));
    if (rb_header_of(v)->klass != (rb_class *)rb_header_of(scope->state->core[klass])) {
        fprintf(stderr,"wrong rescue exception: %s\n",source); RE(0);
    }
    re_idle(scope->state);
}
static rb_status re_probe(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                         const rb_handle *args, rb_handle *out, void *context) {
    rb_state *s=scope->state; rb_fiber *f=s->current;
    rb_value current=f->handled_exception; rb_status status; rb_handle got;
    (void)self; (void)args; (void)context; RE(!argc && rb_type(current,RB_T_EXCEPTION));
    status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status != RB_OK) return status;
    rb_collect(s);
    status=rb_eval(scope,"$!",2,NULL,&got); if (status != RB_OK) return status;
    RE(re_value(scope,got) == current);
    status=rb_eval(scope,"raise('native nested')",22,NULL,&got);
    RE(status == RB_EXCEPTION && f->handled_exception == current);
    /* The host explicitly handles this inner exception. Dynamic $! survives. */
    return rb_eval(scope,"$!",2,NULL,out);
}
static rb_status re_native_oom(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *context) {
    re_tracker *t=context;
    (void)scope; (void)self; (void)argc; (void)args; (void)out;
    if (t) { t->deny=t->calls+1; t->persistent=1; }
    return RB_OOM;
}
static void re_cold_oom(void) {
    re_tracker t={0}; rb_handle_scope scope; rb_state *s=re_open(&t,&scope);
    RE(rb_stack_reserve(s,512,32,32)==RB_OK && rb_define_native(s,"cold_oom",re_native_oom,&t)==RB_OK);
    /* No earlier send to either matcher. The emergency exception must also
     * survive a nonmatching clause when the allocator remains unavailable. */
    re_number(&scope,"begin; cold_oom; rescue IndexError; 0; rescue NoMemoryError; 42; end",NULL,42);
    RE(t.deny && t.calls==t.deny-1); t.deny=0; re_collect(s,&t); re_close(&t,&scope);
}
static rb_status re_exhaust(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                           const rb_handle *args, rb_handle *out, void *context) {
    uint64_t *saved=context;
    (void)self; (void)argc; (void)args;
    RE(rb_handle_push(scope,RB_NIL,out) == RB_OK);
    *saved=scope->state->next_identity; scope->state->next_identity=UINT64_MAX;
    return RB_OK;
}

static void re_semantics(void) {
    re_tracker t={0}; rb_handle_scope scope; rb_state *s=re_open(&t,&scope);
    static const char *const cases[] = {
        "begin; 42; end == 42",
        "begin; raise('x'); rescue; 42; end == 42",
        "n=0; x=begin; 40; rescue; 1; else; n=n+1; 42; ensure; n=n+10; end; [x,n,$!]==[42,11,nil]",
        "n=0; x=begin; raise('x'); rescue=>e; n=n+1; e.message; else; n=99; ensure; n=n+10; end; [x,n,$!]==['x',11,nil]",
        "begin; raise(TypeError,'typed'); rescue RuntimeError; false; rescue ArgumentError,StandardError=>e; e.message=='typed'; end",
        "class RescueChild < RuntimeError; end; begin; raise(RescueChild,'child'); rescue RuntimeError=>e; e.message=='child'; end",
        "begin; begin; raise(SyntaxError,'syntax'); rescue; false; end; rescue ScriptError=>e; e.message=='syntax'; end",
        "begin; begin; raise(NoMemoryError,'memory'); rescue; false; end; rescue Exception=>e; e.message=='memory'; end",
        "[NoMethodError.new('x'),StopIteration.new('x')].each {|e| begin; raise(e); rescue NameError,IndexError; next; end}; true",
        "begin; raise('outer'); rescue=>outer; begin; raise('inner'); rescue=>inner; pair=[inner.cause==outer,$!==inner]; end; pair==[true,true] && $!==outer; end",
        "original=RuntimeError.new('kept'); begin; begin; raise(original); rescue; raise; end; rescue=>again; again==original; end",
        "def rescue_bare(); raise; end; begin; begin; raise('same'); rescue=>e; rescue_bare; end; rescue=>again; e==again; end",
        "n=0; own=0; inner=0; value=begin; n=n+1; if n<3; raise('again'); end; 42; rescue; begin; retry; ensure; inner=inner+1; end; ensure; own=own+1; end; [value,n,own,inner,$!]==[42,3,1,2,nil]",
        "def rescued_return(); begin; return 42; rescue; 0; end; end; rescued_return==42",
        "n=0; x=[1,2].each {|i| begin; if i==1; next; else; break 42; end; rescue; n=99; ensure; n=n+1; end}; [x,n]==[42,2]",
        "n=0; begin; begin; 1; rescue; n=99; else; raise('else'); ensure; n=n+1; end; rescue=>e; [n,e.message]==[1,'else']; end",
        "begin; begin; raise('first'); rescue; raise('second'); rescue; false; ensure; end; rescue=>e; e.message=='second'; end",
        "begin; begin; raise('first'); ensure; raise('second'); end; rescue=>e; e.message=='second' && e.cause.message=='first'; end",
        "x=0; begin; begin; raise('first'); ensure; begin; raise('inner'); rescue; x=1; end; raise; end; rescue=>e; x==1 && e.message=='first'; end",
        "class RescueNames; class Nested < StandardError; end; def make(); Nested.new; end; end; RescueNames.new.make.message=='RescueNames::Nested'",
        "RuntimeError.new.message=='RuntimeError' && RuntimeError.exception('abc').message=='abc'",
        "x=RuntimeError.new('first'); y=x.exception('second'); x!=y && x.message=='first' && y.message=='second' && x.exception==x",
        "class RescueConvert; def exception(); RuntimeError.new('converted'); end; end; begin; raise(RescueConvert.new); rescue=>e; e.message=='converted'; end",
        "class RescueText < StandardError; def to_s(); 'override'; end; end; RescueText.new.message=='override'",
        "n=0; begin; n=1; rescue=>e; n=2; end; e==nil && n==1",
        "if false; begin; raise('x'); rescue=>skipped; end; end; skipped==nil",
        "begin; begin; raise('x'); rescue 1; false; end; rescue TypeError; true; end",
        "begin; begin; raise('x'); rescue missing_rescue_class; false; ensure; end; rescue NoMethodError; true; end",
        "begin; begin; raise('x'); rescue TypeError; false; end; rescue RuntimeError; true; end",
        "begin; raise; rescue=>e; e.message=='RuntimeError' && e.cause==nil; end"
    };
    size_t i;
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { re_true(&scope,cases[i]); re_idle(s); re_collect(s,&t); }
    RE(rb_define_native(s,"rescue_probe",re_probe,NULL) == RB_OK);
    re_true(&scope,"begin; raise('outer'); rescue=>e; rescue_probe==e && $!==e; end");
    RE(rb_define_native(s,"rescue_oom",re_native_oom,NULL) == RB_OK);
    re_number(&scope,"begin; rescue_oom; rescue NoMemoryError; 42; end",NULL,42);
    {
        rb_handle out; const char *source="begin; rescue_oom; rescue; 42; end";
        RE(rb_eval(&scope,source,strlen(source),NULL,&out) == RB_OOM); re_idle(s);
    }
    re_error(&scope,"raise(Object.new)",NULL,RB_CORE_TYPE_ERROR);
    re_error(&scope,"class RescueInvalid; def exception(); 1; end; end; raise(RescueInvalid.new)",NULL,RB_CORE_TYPE_ERROR);
    re_error(&scope,"begin; raise('outer'); rescue; raise('inside'); end",NULL,RB_CORE_RUNTIME_ERROR);
    RE(t.moves>0); re_close(&t,&scope);
}
static void re_constructor_dispatch(void) {
    re_tracker t={0}; rb_handle_scope scope; rb_state *s=re_open(&t,&scope);
    re_true(&scope,"class RescueIdentity; def ==(other); false; end; end; x=RescueIdentity.new; x===x");
    re_true(&scope,"class Class; def new(message); 7; end; end; "
        "RuntimeError.new('ignored')==7 && RuntimeError.exception('kept').message=='kept'");
    re_true(&scope,"begin; raise(RuntimeError,'constructed'); rescue=>e; e.message=='constructed'; end");
    re_true(&scope,"class RuntimeError; def initialize(message); raise(TypeError,message); end; end; "
        "begin; raise('initializer'); rescue TypeError=>e; e.message=='initializer'; end");
    re_true(&scope,"class String; def ==(other); false; end; end; ('same'==='same') && ('a'!='b')");
    re_collect(s,&t); re_close(&t,&scope);
}
static void re_matching_and_fibers(void) {
    re_tracker t={0}; rb_handle_scope scope; rb_state *s=re_open(&t,&scope);
    rb_handle binding, out, exception; rb_fiber *child;
    /* The matcher is user Ruby, including its suspension. It receives the
     * handled exception and may reenter native code before deciding. */
    RE(rb_define_native(s,"rescue_probe",re_probe,NULL) == RB_OK);
    binding=re_eval(&scope,
        "class Module; def ===(e); rescue_probe; Fiber.yield(e); true; end; end; "
        "finished=0; f=Fiber.new {begin; raise('matching'); rescue TypeError=>e; e; ensure; finished=1; end}; binding",NULL);
    exception=re_eval(&scope,"f.resume",&binding);
    out=re_eval(&scope,"f",&binding); child=(rb_fiber *)rb_header_of(re_value(&scope,out));
    RE(child->handled_exception == re_value(&scope,exception));
    re_number(&scope,"finished",&binding,0); RE(re_value(&scope,re_eval(&scope,"$!",NULL)) == RB_NIL);
    re_collect(s,&t);
    out=re_eval(&scope,"f.resume",&binding); RE(re_value(&scope,out) == re_value(&scope,exception));
    RE(child->handled_exception == RB_NIL); re_number(&scope,"finished",&binding,1);
    re_close(&t,&scope);
    memset(&t,0,sizeof(t)); s=re_open(&t,&scope);
    re_error(&scope,"class Module; def ===(e); false; end; end; begin; raise('unmatched'); rescue RuntimeError; 1; end",NULL,RB_CORE_RUNTIME_ERROR);
    re_close(&t,&scope);
}
static void re_retained_retry(void) {
    re_tracker t={0}; rb_handle_scope scope; rb_state *s=re_open(&t,&scope);
    rb_handle binding, out, error, rescue_binding, cell; rb_value original;
    binding=re_eval(&scope,
        "n=0; attempts=0; finished=0; saved=nil; reader=proc {n}; "
        "f=Fiber.new {begin; attempts=attempts+1; n=n+2; if attempts<2; raise('again'); end; n; "
        "rescue=>e; saved=binding; Fiber.yield(e); retry; ensure; finished=finished+1; end}; binding",NULL);
    error=re_eval(&scope,"f.resume",&binding); original=re_value(&scope,error);
    re_number(&scope,"reader.call",&binding,2); re_number(&scope,"finished",&binding,0);
    rescue_binding=re_eval(&scope,"saved",&binding); cell=re_eval(&scope,"e",&rescue_binding);
    RE(re_value(&scope,cell)==original);
    (void)re_eval(&scope,"n=40",&binding); re_collect(s,&t);
    out=re_eval(&scope,"f.resume",&binding); RE(re_value(&scope,out)==rb_fixnum(42));
    re_number(&scope,"reader.call",&binding,42); re_number(&scope,"attempts",&binding,2);
    re_number(&scope,"finished",&binding,1); re_collect(s,&t);
    RE(re_value(&scope,re_eval(&scope,"e",&rescue_binding))==original);
    re_close(&t,&scope);
}
static void re_syntax(void) {
    static const char *const invalid[]={
        "retry", "begin; retry; rescue; 1; end", "begin; 1; else; 2; end",
        "begin; 1; rescue=>; 2; end", "begin; 1; rescue=>E; 2; end",
        "begin; 1; rescue RuntimeError,; 2; end", "begin; 1; rescue RuntimeError,=>e; 2; end",
        "begin; 1; rescue RuntimeError 2; end", "begin; 1; rescue; 2; else; 3; rescue; 4; end",
        "begin; 1; ensure; 2; rescue; 3; end", "begin; 1; rescue; 2",
        "begin; 1; rescue; proc {retry}; end", "begin; 1; rescue; def bad(); retry; end; end",
        "begin; 1; rescue; 2; ensure; retry; end", "$!=1", "rescue", "begin; 1; rescue *types; 2; end"
    };
    re_tracker t={0}; rb_handle_scope scope; rb_state *s=re_open(&t,&scope); size_t i;
    for(i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
        re_error(&scope,invalid[i],NULL,RB_CORE_SYNTAX_ERROR); re_collect(s,&t);
    }
    re_close(&t,&scope);
}
static size_t re_compile_failures(int persistent) {
    const char *source="n=0; begin; n=n+1; if n<2; raise('again'); end; 42; rescue TypeError,RuntimeError=>e; retry; else; n=n+1; ensure; done=1; end";
    re_tracker t={0}; rb_handle_scope scope; rb_state *s=re_open(&t,&scope);
    rb_code *code; rb_handle text; size_t calls, i;
    text=re_root(&scope,rb_string_new(s,source,strlen(source))); calls=t.calls;
    RE(rb_compile_text(s,re_value(&scope,text),NULL,&code)==RB_OK); calls=t.calls-calls;
    re_close(&t,&scope);
    for(i=1;i<=calls;++i) {
        size_t roots; memset(&t,0,sizeof(t)); s=re_open(&t,&scope);
        text=re_root(&scope,rb_string_new(s,source,strlen(source))); roots=s->root_count;
        t.deny=t.calls+i; t.persistent=persistent;
        RE(rb_compile_text(s,re_value(&scope,text),NULL,&code)==RB_OOM && !code);
        RE(s->root_count==roots && s->scope_token==scope.token);
        re_collect(s,&t); t.deny=0;
        re_number(&scope,"begin; raise('recover'); rescue; 42; end",NULL,42); re_close(&t,&scope);
    }
    return calls;
}
static size_t re_execution_trial(size_t fail) {
    re_tracker t={0}; rb_handle_scope scope; rb_state *s=re_open(&t,&scope);
    rb_handle graph, proc, binding, out, parked; rb_array *a; rb_status status; size_t calls;
    graph=re_eval(&scope,
        "class Module; def ===(e); 'match'+'er'; true; end; end; "
        "class RescuePayload; def exception(message); RuntimeError.new(message).exception(message+'copy'); end; end; "
        "payload=RescuePayload.new; n=0; done=0; finished=0; saved=nil; "
        "f=Fiber.new {begin; raise('parked'); rescue=>e; saved=e; Fiber.yield(e); n=n+1; ensure; finished=9; end}; "
        "p=proc {begin; n=n+1; raise(payload,'payload'+'!'); "
        "rescue RuntimeError=>e; e.message; ensure; done=7; end}; [p,binding]",NULL);
    a=(rb_array *)rb_header_of(re_value(&scope,graph));
    proc=re_root(&scope,a->items[0]); binding=re_root(&scope,a->items[1]);
    parked=re_eval(&scope,"f.resume",&binding); re_collect(s,&t);
    calls=t.calls; if(fail) { t.deny=calls+fail; t.persistent=1; }
    status=rb_call(&scope,proc,"call",0,NULL,&out); calls=t.calls-calls;
    RE(status==(fail ? RB_OOM : RB_OK)); re_idle(s); re_collect(s,&t); t.deny=0;
    RE(rb_call(&scope,proc,"call",0,NULL,&out)==RB_OK);
    re_number(&scope,"done",&binding,7); re_number(&scope,"finished",&binding,0);
    RE(re_value(&scope,re_eval(&scope,"saved",&binding))==re_value(&scope,parked));
    (void)re_eval(&scope,"n=40",&binding); re_collect(s,&t);
    re_number(&scope,"f.resume",&binding,41); re_number(&scope,"finished",&binding,9);
    re_collect(s,&t); re_close(&t,&scope); return calls;
}
static void re_limits(void) {
    re_tracker t={0}; rb_handle_scope scope; rb_state *s=re_open(&t,&scope); uint64_t identity=0;
    rb_handle binding, out; const char *text;
    RE(rb_define_native(s,"rescue_exhaust",re_exhaust,&identity)==RB_OK);
    binding=re_eval(&scope,"done=0; binding",NULL);
    text="begin; begin; raise('original'); ensure; rescue_exhaust; missing; end; rescue; done=99; ensure; done=7; end";
    RE(rb_eval(&scope,text,strlen(text),&binding,&out)==RB_EXCEPTION);
    RE(rb_header_of(re_value(&scope,out))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_RANGE_ERROR]));
    RE(identity && s->next_identity==UINT64_MAX); s->next_identity=identity;
    re_idle(s); re_number(&scope,"done",&binding,7); re_close(&t,&scope);
}
void rb_test_rescue(void) {
    size_t compiled, executed, i;
    re_cold_oom(); re_semantics(); re_constructor_dispatch(); re_matching_and_fibers(); re_retained_retry(); re_syntax(); re_limits();
    compiled=re_compile_failures(0)+re_compile_failures(1); executed=re_execution_trial(0);
    for(i=1;i<=executed;++i) (void)re_execution_trial(i);
    printf("rescue/else/retry, dynamic matching/$!, causes, fibers/native reentry, and %zu compiler + %zu execution failure points: passed\n",compiled,executed);
}
