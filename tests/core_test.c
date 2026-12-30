#include "../src/rb_internal.h"
#include <stdio.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union allocation { rb_test_alignment align; struct { size_t bytes; } data; } allocation;
typedef struct tracker { size_t bytes, calls, fail_at; int fail_rest; } tracker;
static void *tracked(void *context, void *old, size_t before, size_t after) {
    tracker *t = context;
    allocation *a = old ? (allocation *)old - 1 : NULL, *b;
    if (a) CHECK(a->data.bytes == before);
    if (!after) {
        if (a) { t->bytes -= before; memset(old, 0xa5, before); free(a); }
        return NULL;
    }
    ++t->calls;
    if (t->fail_at && (t->calls == t->fail_at || (t->fail_rest && t->calls > t->fail_at))) return NULL;
    b = malloc(sizeof(*b) + after); CHECK(b);
    b->data.bytes = after;
    if (old) memcpy(b + 1, old, before < after ? before : after);
    if (a) { memset(old, 0xa5, before); free(a); }
    t->bytes = t->bytes - before + after;
    return b + 1;
}
#ifndef RB_BOOT_HEAP_BUDGET
#define RB_BOOT_HEAP_BUDGET 136000u
#endif
static rb_state *open_state(tracker *t) {
    rb_config config = {tracked, t, 16 * 1024 * 1024};
    rb_state *s;
    CHECK(rb_open(&config, &s) == RB_OK);
    CHECK(s->gc.allocated_bytes == t->bytes);
    CHECK(t->bytes < (RB_CODE_FORCE_WIDE ? (RB_BOOT_HEAP_BUDGET + 24000u) : RB_BOOT_HEAP_BUDGET));
    s->flags |= RB_STRESS;
    return s;
}
static void report(rb_handle_scope *scope) {
    rb_handle e; char text[256]; size_t length = 0;
    if (rb_error(scope, &e) == RB_OK && rb_copy_string(scope, e, text, sizeof(text), &length) == RB_OK)
        fprintf(stderr, "Ruby error: %.*s\n", (int)length, text);
}
static int64_t integer(rb_handle_scope *scope, rb_handle h) {
    int64_t n;
    CHECK(rb_get_integer(scope, h, &n) == RB_OK); return n;
}
static rb_handle eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h;
    rb_status status = rb_eval(scope, source, strlen(source), binding, &h);
    if (status != RB_OK) { fprintf(stderr, "source: %s\n", source); report(scope); }
    CHECK(status == RB_OK); return h;
}
static rb_status native_probe(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                              const rb_handle *arguments, rb_handle *out, void *context) {
    const char *deep = "proc { proc { proc { proc { proc { proc { proc { proc { 7 }.call }.call }.call }.call }.call }.call }.call }.call";
    rb_status status;
    (void)receiver; (void)context;
    CHECK(argc==1);
    status=rb_eval(scope,deep,strlen(deep),NULL,out);
    if (status!=RB_OK) return status;
    return rb_eval(scope,"n=n+5",5,&arguments[0],out);
}
static void semantics(void) {
    tracker t = {0}; rb_state *s = open_state(&t); rb_handle_scope scope;
    rb_handle h, closure, binding, result, stale; rb_handle_scope inner;
    size_t before;
    int64_t unused;
    CHECK(rb_scope_open(s, &scope) == RB_OK);
    CHECK(rb_define_native(s,"native_probe",native_probe,NULL)==RB_OK);
    h = eval(&scope, "1 + 2 - 1", NULL); CHECK(integer(&scope, h) == 2);
    h = eval(&scope, "4611686018427387903 + 1 - 2", NULL);
    CHECK(integer(&scope, h) == INT64_C(4611686018427387902));
    h = eval(&scope, "n=1; a=proc { n=n+1 }; b=proc { n }; ctx=binding; "
                     "[1,2,3].each { |x| n=n+x }; ctx.eval(\"n=n+10\"); a.call; b.call", NULL);
    CHECK(integer(&scope, h) == 18);
    h = eval(&scope,"n=1; a=proc {n=n+1}; ctx=binding; native_probe(ctx); a.call",NULL);
    CHECK(integer(&scope,h)==7);
    h = eval(&scope,"-4611686018427387904 - 1 + 2",NULL);
    CHECK(integer(&scope,h)==-INT64_C(4611686018427387903));
    h = eval(&scope,"012 + 1",NULL); CHECK(integer(&scope,h)==11);
    h = eval(&scope,"a=b=3; a+b",NULL); CHECK(integer(&scope,h)==6);
    h = eval(&scope,"n=1; ctx=binding; class C; def initialize(x); x.eval(\"n=n+4\"); end; end; C.new(ctx); n",NULL);
    CHECK(integer(&scope,h)==5);
    {
        const char *invalid="1+a=2";
        CHECK(rb_eval(&scope,invalid,strlen(invalid),NULL,&h)==RB_EXCEPTION);
        invalid="def f(a,a); a; end; f(1,2)";
        CHECK(rb_eval(&scope,invalid,strlen(invalid),NULL,&h)==RB_EXCEPTION);
        invalid="class bad; end";
        CHECK(rb_eval(&scope,invalid,strlen(invalid),NULL,&h)==RB_EXCEPTION);
    }
    closure = eval(&scope, "n=40; proc { n=n+1 }", NULL);
    rb_collect(s); rb_collect(s);
    CHECK(rb_call(&scope, closure, "call", 0, NULL, &result) == RB_OK);
    CHECK(integer(&scope, result) == 41);
    CHECK(rb_call(&scope, closure, "call", 0, NULL, &result) == RB_OK);
    CHECK(integer(&scope, result) == 42);
    binding = eval(&scope, "n=0; binding", NULL);
    h = eval(&scope, "n=12; introduced=30; n+introduced", &binding); CHECK(integer(&scope,h)==42);
    h = eval(&scope, "introduced", &binding); CHECK(integer(&scope,h)==30);
    {
        const char *text = "begin; raise(\"boom\"); ensure; n=n+1; end";
        rb_status status = rb_eval(&scope, text, strlen(text), &binding, &h);
        CHECK(status == RB_EXCEPTION);
    }
    h = eval(&scope, "n", &binding); CHECK(integer(&scope,h)==13);
    h = eval(&scope, "def f(); begin; return 7; ensure; 123; end; end; f", NULL);
    CHECK(integer(&scope,h)==7);
    h = eval(&scope, "def f(); begin; return 7; ensure; return 9; end; end; f", NULL);
    CHECK(integer(&scope,h)==9);
    h = eval(&scope, "def f(); begin; p=proc { return 11 }; p.call; ensure; 1; end; end; f", NULL);
    CHECK(integer(&scope,h)==11);
    closure = eval(&scope, "proc { return 5 }", NULL);
    CHECK(rb_call(&scope, closure, "call", 0, NULL, &result) == RB_EXCEPTION);
    h = eval(&scope, "class Counter; def value(); 7; end; end; Counter.new.value", NULL);
    CHECK(integer(&scope,h)==7);
    {
        rb_class *object=(rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]);
        rb_class *parent, *child;
        rb_value symbol;
        const char *invalid="c=Child.new; Parent.new.invoke(c)";
        h=eval(&scope,"class Parent; def invoke(other); other.secret; end; end; "
                      "class Child; def secret(); 7; end; end",NULL);
        symbol=rb_intern(s,"Parent",6);
        parent=(rb_class *)rb_header_of(rb_table_get(object->constants,symbol));
        symbol=rb_intern(s,"Child",5);
        child=(rb_class *)rb_header_of(rb_table_get(object->constants,symbol));
        /* Exercise the caller guard before inheritance/visibility syntax arrives. */
        rb_gc_link(s,&child->h,&parent->h); child->superclass=parent;
        rb_lookup(child,rb_intern(s,"secret",6))->visibility=2; ++s->lookup_epoch;
        h=eval(&scope,"c=Child.new; c.invoke(c)",NULL); CHECK(integer(&scope,h)==7);
        CHECK(rb_eval(&scope,invalid,strlen(invalid),NULL,&h)==RB_EXCEPTION);
        h=eval(&scope,"c=Child.new; c.invoke(c)",NULL); CHECK(integer(&scope,h)==7);
        h=eval(&scope,"n=4; self.binding.eval('n')",NULL); CHECK(integer(&scope,h)==4);
        invalid="copy=self; copy.binding";
        CHECK(rb_eval(&scope,invalid,strlen(invalid),NULL,&h)==RB_EXCEPTION);
    }
    h = eval(&scope, "class Integer; def +(other); 99; end; end; 1+2", NULL);
    CHECK(integer(&scope,h)==99);
    CHECK(rb_scope_open(s, &inner)==RB_OK);
    stale = eval(&inner,"4",NULL);
    CHECK(rb_scope_close(&inner)==RB_OK);
    CHECK(rb_get_integer(&scope,stale,&unused)==RB_BAD_HANDLE);
    before = t.calls; rb_collect(s); CHECK(t.calls==before);
    CHECK(s->stack_growths>2 && s->collections>0);
    CHECK(rb_scope_close(&scope)==RB_OK);
    rb_close(s); CHECK(t.bytes==0);
    puts("semantics, shared cells, stack relocation, GC, and unwinding: passed");
}
static void failures(void) {
    size_t i, boot_calls, execution_calls;
    const char *text="n=1; ctx=binding; a=proc {begin; ctx.eval(\"n=n+3\"); ensure; n=n+1; end}; a.call";
    {
        tracker t={0}; rb_state *s=open_state(&t); rb_handle_scope scope; rb_handle h;
        boot_calls=t.calls;
        CHECK(rb_scope_open(s,&scope)==RB_OK);
        execution_calls=t.calls;
        CHECK(rb_eval(&scope,text,strlen(text),NULL,&h)==RB_OK);
        execution_calls=t.calls-execution_calls;
        CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s); CHECK(t.bytes==0);
    }
    for (i=1; i<=boot_calls; ++i) {
        tracker t = {0}; rb_config config = {tracked, &t, 1024*1024}; rb_state *s=NULL;
        t.fail_at=i; t.fail_rest=1;
        if (rb_open(&config,&s)==RB_OK) rb_close(s);
        CHECK(t.bytes==0);
    }
    for (i=1; i<=execution_calls; ++i) {
        tracker t={0}; rb_state *s=open_state(&t); rb_handle_scope scope; rb_handle h;
        rb_status status;
        CHECK(rb_scope_open(s,&scope)==RB_OK);
        t.fail_at=t.calls+i; t.fail_rest=1;
        status=rb_eval(&scope,text,strlen(text),NULL,&h);
        CHECK(status==RB_OK || status==RB_OOM);
        t.fail_at=0; t.fail_rest=0;
        CHECK(s->current->frame_count==0 && s->current->cont_count==0);
        rb_collect(s); rb_collect(s);
        h=eval(&scope,"8+1",NULL); CHECK(integer(&scope,h)==9);
        CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s); CHECK(t.bytes==0);
    }
    printf("allocation-failure sweeps: %zu boot + %zu execution points passed\n",boot_calls,execution_calls);
}
static rb_status deny_after_entry(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                  const rb_handle *arguments, rb_handle *out, void *context) {
    tracker *t=context;
    (void)scope; (void)receiver; (void)arguments; (void)out;
    CHECK(argc==0);
    t->fail_at=t->calls+1; t->fail_rest=1;
    return RB_OOM;
}
static void integrated_slice(void) {
    tracker t={0}; rb_state *s=open_state(&t); rb_handle_scope scope;
    rb_handle context, result;
    rb_status status;
    const char *source;
    CHECK(rb_scope_open(s,&scope)==RB_OK);
    CHECK(rb_define_native(s,"native_probe",native_probe,NULL)==RB_OK);
    CHECK(rb_define_native(s,"deny_after_entry",deny_after_entry,&t)==RB_OK);
    context=eval(&scope,
        "class IntegratedCaller; def invoke(other); other.secret; end; end; "
        "class IntegratedCounter < IntegratedCaller; protected; def secret(); 7; end; end; "
        "n=1; writer=proc {n=n+1}; reader=proc {n}; subject=IntegratedCounter.new; ctx=binding; ctx",NULL);
    rb_collect(s); rb_collect(s);
    result=eval(&scope,"ctx.eval('n=n+10'); native_probe(ctx); writer.call; reader.call",&context);
    CHECK(integer(&scope,result)==17);
    result=eval(&scope,"subject.invoke(subject)",&context); CHECK(integer(&scope,result)==7);
    source="begin; IntegratedCaller.new.invoke(subject); ensure; n=n+1; end";
    CHECK(rb_eval(&scope,source,strlen(source),&context,&result)==RB_EXCEPTION);
    result=eval(&scope,"reader.call",&context); CHECK(integer(&scope,result)==18);
    result=eval(&scope,
        "ctx.eval('class IntegratedCounter; protected; def secret(); 99; end; end'); "
        "subject.invoke(subject)",&context);
    CHECK(integer(&scope,result)==99);
    source="begin; deny_after_entry(); ensure; n=42; end";
    status=rb_eval(&scope,source,strlen(source),&context,&result);
    t.fail_at=0; t.fail_rest=0;
    CHECK(status==RB_OOM);
    CHECK(s->current->frame_count==0 && s->current->cont_count==0);
    rb_collect(s); rb_collect(s);
    result=eval(&scope,"reader.call",&context); CHECK(integer(&scope,result)==42);
    result=eval(&scope,"writer.call",&context); CHECK(integer(&scope,result)==43);
    result=eval(&scope,"subject.invoke(subject)",&context); CHECK(integer(&scope,result)==99);
    CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s); CHECK(t.bytes==0);
    puts("integrated inheritance, sharing, native reentry, mutation, GC, and OOM ensure: passed");
}
void rb_test_frontend(void);
void rb_test_lookup(void);
void rb_test_gc_frame(void);
void rb_test_api(void);
void rb_test_control_frontend(void);
void rb_test_control(void);
void rb_test_fiber(void);
void rb_test_g1_acceptance(void);
void rb_test_method_hook(void);
void rb_test_g2_core(void);
void rb_test_gc_budget(void);
void rb_test_branch_frontend(void);
void rb_test_rescue(void);
void rb_test_hash_frontend(void);
void rb_test_hash(void);
void rb_test_float(void);
void rb_test_enumerator(void);
void rb_test_integer_arithmetic(void);
void rb_test_hash_iteration(void);
void rb_test_hash_rehash(void);
void rb_test_hash_structure(void);
void rb_test_hash_defaults(void);
void rb_test_object_model(void);
void rb_test_arguments(void);
void rb_test_lambdas(void);
void rb_test_keywords(void);
void rb_test_prelude(void);

#include "bytecode_test.h"
#include "capacity_test.h"
int main(void) {
    rb_test_bytecode();
    rb_test_capacity();
    semantics(); failures();
    rb_test_frontend(); rb_test_lookup(); rb_test_gc_frame(); rb_test_api();
    integrated_slice();
    rb_test_control_frontend(); rb_test_control(); rb_test_fiber(); rb_test_g1_acceptance();
    rb_test_method_hook();
    rb_test_g2_core(); rb_test_gc_budget();
    rb_test_branch_frontend();
    rb_test_rescue();
    rb_test_hash_frontend(); rb_test_hash();
    rb_test_float();
    rb_test_enumerator();
    rb_test_integer_arithmetic();
    rb_test_hash_iteration();
    rb_test_hash_rehash();
    rb_test_hash_structure();
    rb_test_hash_defaults();
    rb_test_object_model();
    rb_test_arguments();
    rb_test_lambdas();
    rb_test_keywords();
    rb_test_prelude();
    return 0;
}
