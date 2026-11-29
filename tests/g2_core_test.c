#include "../src/rb_internal.h"
#include <stdio.h>

#define G2(c) do { if (!(c)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union g2_allocation { rb_test_alignment align; struct { size_t size; } data; } g2_allocation;
typedef struct g2_tracker { size_t bytes, calls, deny, moves; int once; } g2_tracker;
static void *g2_allocate(void *context, void *old, size_t before, size_t after) {
    g2_tracker *t = context;
    g2_allocation *a = old ? (g2_allocation *)old-1 : NULL, *b;
    G2(a ? a->data.size == before : before == 0);
    if (!after) { if (a) { t->bytes -= before; memset(old,0xa5,before); free(a); } return NULL; }
    ++t->calls; if (t->deny && (t->calls==t->deny || (!t->once && t->calls>t->deny))) return NULL;
    b = malloc(sizeof(*b)+after); G2(b); b->data.size = after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); ++t->moves; }
    t->bytes = t->bytes-before+after; return b+1;
}
static rb_state *g2_open(g2_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config = {g2_allocate,t,32u*1024u*1024u};
    G2(rb_open(&config,&s) == RB_OK); s->flags |= RB_STRESS;
    G2(rb_scope_open(s,scope) == RB_OK); return s;
}
static void g2_close(g2_tracker *t, rb_handle_scope *scope) {
    rb_state *s = scope->state; G2(s->gc.allocated_bytes == t->bytes);
    G2(rb_scope_close(scope) == RB_OK); rb_close(s); G2(!t->bytes);
}
static rb_handle g2_root(rb_handle_scope *scope, rb_value v) {
    rb_handle h; G2(rb_handle_push(scope,v,&h) == RB_OK); return h;
}
static rb_value g2_value(rb_handle_scope *scope, rb_handle h) {
    rb_value v; G2(rb_handle_get(scope,h,&v) == RB_OK); return v;
}
static rb_handle g2_eval(rb_handle_scope *scope, const char *text, const rb_handle *binding) {
    rb_handle out; rb_status status = rb_eval(scope,text,strlen(text),binding,&out);
    if (status != RB_OK) {
        char message[256]; size_t n;
        fprintf(stderr,"G2 status %u for %s\n",(unsigned)status,text);
        if (rb_copy_string(scope,out,message,sizeof(message),&n) == RB_OK) fprintf(stderr,"%.*s\n",(int)n,message);
    }
    G2(status == RB_OK); return out;
}
static rb_handle g2_call(rb_handle_scope *scope, rb_handle self, const char *name,
                          unsigned argc, const rb_handle *args) {
    rb_handle out; G2(rb_call(scope,self,name,argc,args,&out) == RB_OK); return out;
}
static void g2_integer(rb_handle_scope *scope, rb_handle h, int64_t expected) {
    int64_t n; G2(rb_get_integer(scope,h,&n) == RB_OK && n == expected);
}
static void g2_text(rb_handle_scope *scope, rb_handle h, const char *text, size_t length) {
    char *out = malloc(length ? length : 1); size_t got; G2(out);
    G2(rb_copy_string(scope,h,out,length,&got) == RB_OK && got == length && !memcmp(out,text,length)); free(out);
}
static void g2_error(rb_handle_scope *scope, const char *text, unsigned klass) {
    rb_handle out; rb_value v;
    G2(rb_eval(scope,text,strlen(text),NULL,&out) == RB_EXCEPTION);
    v = g2_value(scope,out); G2(rb_type(v,RB_T_EXCEPTION));
    G2(rb_header_of(v)->klass == (rb_class *)rb_header_of(scope->state->core[klass]));
    G2(!scope->state->current->frame_count && !scope->state->current->cont_count);
}
static rb_status g2_checkpoint(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                                const rb_handle *args, rb_handle *out, void *context) {
    rb_state *s = scope->state; rb_fiber *f = s->current; rb_status status;
    (void)self; (void)args; (void)context; G2(!argc);
    rb_collect(s);
    status = rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status != RB_OK) return status;
    return rb_eval(scope,"1+2",3,NULL,out);
}
static void g2_semantics(void) {
    g2_tracker t = {0}; rb_handle_scope scope; rb_state *s = g2_open(&t,&scope);
    rb_handle out, held, binding; rb_array *values;
    G2(rb_define_native(s,"g2_checkpoint",g2_checkpoint,NULL) == RB_OK);
    out = g2_eval(&scope,"[1<2, 2<=2, 3>2, 3>=4, 1==1, 1!=2, nil==false, :a==:a]",NULL);
    values = (rb_array *)rb_header_of(g2_value(&scope,out)); G2(values->length == 8);
    G2(values->items[0] == RB_TRUE && values->items[1] == RB_TRUE && values->items[2] == RB_TRUE);
    G2(values->items[3] == RB_FALSE && values->items[4] == RB_TRUE && values->items[5] == RB_TRUE);
    G2(values->items[6] == RB_FALSE && values->items[7] == RB_TRUE);
    out = g2_eval(&scope,"a=18446744073709551615; b=a+a; [b>a, -a<0, b==a+a, a<4611686018427387903]",NULL);
    values = (rb_array *)rb_header_of(g2_value(&scope,out));
    G2(values->items[0] == RB_TRUE && values->items[1] == RB_TRUE && values->items[2] == RB_TRUE && values->items[3] == RB_FALSE);
    out = g2_eval(&scope,"class G2Text; def to_str(); g2_checkpoint; 'b'; end; end; ('a\\0'+G2Text.new)",NULL);
    /* Single quotes preserve backslash-zero; a separate double-quoted case checks NUL. */
    g2_text(&scope,out,"a\\0b",4);
    out = g2_eval(&scope,"\"a\\0\"+'b'",NULL); g2_text(&scope,out,"a\0b",3);
    g2_integer(&scope,g2_eval(&scope,"(\"a\\0\"+'b').bytesize",NULL),3);
    out = g2_eval(&scope,"class G2Coerce; def coerce(x); g2_checkpoint; [2,3]; end; end; 99<G2Coerce.new",NULL);
    G2(g2_value(&scope,out) == RB_TRUE);
    g2_error(&scope,"class G2BadCoerce; def coerce(x); 4; end; end; 1<G2BadCoerce.new",RB_CORE_TYPE_ERROR);
    g2_error(&scope,"1<'x'",RB_CORE_ARGUMENT_ERROR);
    g2_error(&scope,"class G2BadText; def to_str(); 1; end; end; 'a'+G2BadText.new",RB_CORE_TYPE_ERROR);
    out = g2_eval(&scope,"class G2Mirror; def to_str(); raise('must not convert'); end; def ==(x); g2_checkpoint; true; end; end; ['x'==G2Mirror.new, 1==G2Mirror.new]",NULL);
    values = (rb_array *)rb_header_of(g2_value(&scope,out)); G2(values->items[0] == RB_TRUE && values->items[1] == RB_TRUE);
    out = g2_eval(&scope,"a=[1]; same=a.push(2,3); [same==a, a[-1], a.pop, a.size, a[99], [].empty?]",NULL);
    values = (rb_array *)rb_header_of(g2_value(&scope,out)); G2(values->length == 6);
    G2(values->items[0] == RB_TRUE && values->items[1] == rb_fixnum(3) && values->items[2] == rb_fixnum(3));
    G2(values->items[3] == rb_fixnum(2) && values->items[4] == RB_NIL && values->items[5] == RB_TRUE);
    out = g2_eval(&scope,"a=[]; a<<a; b=[]; b<<b; [a==b, [1,['x']]==[1,['x']], [1,2]!=[1,3]]",NULL);
    values = (rb_array *)rb_header_of(g2_value(&scope,out));
    G2(values->items[0] == RB_TRUE && values->items[1] == RB_TRUE && values->items[2] == RB_TRUE);
    binding = g2_eval(&scope,"class G2Index; def to_int(); Fiber.yield(:index); 1; end; end; a=['a','b']; f=Fiber.new {a[G2Index.new]}; binding",NULL);
    out = g2_eval(&scope,"f.resume",&binding); G2(rb_is_symbol(g2_value(&scope,out)));
    (void)g2_eval(&scope,"a.push('c','d','e')",&binding); rb_collect(s); rb_collect(s);
    held = g2_eval(&scope,"f.resume",&binding); g2_text(&scope,held,"b",1);
    out = g2_eval(&scope,"class G2Equal; def ==(x); Fiber.yield(:equal); true; end; end; a=[G2Equal.new,1]; b=[0,1]; e=Fiber.new {a==b}; binding",NULL);
    binding = out; (void)g2_eval(&scope,"e.resume",&binding); rb_collect(s);
    (void)g2_eval(&scope,"a.pop; b.pop",&binding);
    G2(g2_value(&scope,g2_eval(&scope,"e.resume",&binding)) == RB_TRUE);
    /* Existing call sites must honor operator replacement after warming. */
    binding = g2_eval(&scope,"p=proc {|x| x<10}; p.call(1); binding",NULL);
    (void)g2_eval(&scope,"class Integer; def <(x); false; end; end",NULL);
    G2(g2_value(&scope,g2_eval(&scope,"p.call(1)",&binding)) == RB_FALSE);
    G2(t.moves > 0); g2_close(&t,&scope);
}
static rb_handle g2_float(rb_handle_scope *scope, uint64_t bits) {
    rb_value v;
    if (!rb_try_flonum_bits(bits,&v)) {
        rb_float *f = (rb_float *)rb_object_new(scope->state,RB_T_FLOAT,sizeof(*f),RB_CORE_FLOAT);
        G2(f); f->bits = bits; v = rb_heap_value(f);
    }
    return g2_root(scope,v);
}
static void g2_numeric_and_chunks(void) {
    g2_tracker t = {0}; rb_handle_scope scope; rb_state *s = g2_open(&t,&scope);
    rb_handle integer, other, result, left, right; char *bytes; unsigned i;
    static const struct { const char *integer, *op; uint64_t bits; rb_value expected; } cases[] = {
        {"9007199254740993",">",UINT64_C(0x4340000000000000),RB_TRUE},
        {"9007199254740993","==",UINT64_C(0x4340000000000000),RB_FALSE},
        {"0","<",1,RB_TRUE}, {"0",">",RB_SIGN|1,RB_TRUE},
        {"0","==",RB_SIGN,RB_TRUE}, {"1","<",UINT64_C(0x3ff8000000000000),RB_TRUE},
        {"-1",">",UINT64_C(0xbff8000000000000),RB_TRUE},
        {"18446744073709551615","<",UINT64_C(0x7ff0000000000000),RB_TRUE},
        {"-1",">",UINT64_C(0xfff0000000000000),RB_TRUE},
        {"0","<=",UINT64_C(0x7ff8000000000001),RB_FALSE}
    };
    for (i = 0; i < sizeof(cases)/sizeof(*cases); ++i) {
        integer = g2_eval(&scope,cases[i].integer,NULL); other = g2_float(&scope,cases[i].bits);
        result = g2_call(&scope,integer,cases[i].op,1,&other); G2(g2_value(&scope,result) == cases[i].expected);
    }
    bytes = malloc(8194); G2(bytes); memset(bytes,'x',8194); bytes[1023] = 0;
    left = g2_root(&scope,rb_string_new(s,bytes,4097)); right = g2_root(&scope,rb_string_new(s,bytes+4097,4097));
    result = g2_call(&scope,left,"+",1,&right); rb_collect(s); g2_text(&scope,result,bytes,8194);
    right = g2_root(&scope,rb_string_new(s,bytes,8194));
    G2(g2_value(&scope,g2_call(&scope,result,"==",1,&right)) == RB_TRUE);
    ((rb_string *)rb_header_of(g2_value(&scope,right)))->bytes[8193] = 'y';
    G2(g2_value(&scope,g2_call(&scope,result,"==",1,&right)) == RB_FALSE);
    /* A 300-limb comparison must retain operands across several VM/GC polls. */
    {
        rb_bigint *a = (rb_bigint *)rb_object_new(s,RB_T_BIGINT,sizeof(*a),RB_CORE_INTEGER), *b;
        G2(a); left = g2_root(&scope,rb_heap_value(a));
        a->limbs = rb_mem(s,NULL,0,300*4); G2(a->limbs); a->length = a->capacity = 300; a->sign = 1;
        for (i = 0; i < 300; ++i) a->limbs[i] = 1;
        b = (rb_bigint *)rb_object_new(s,RB_T_BIGINT,sizeof(*b),RB_CORE_INTEGER); G2(b);
        right = g2_root(&scope,rb_heap_value(b)); b->limbs = rb_mem(s,NULL,0,300*4); G2(b->limbs);
        b->length = b->capacity = 300; b->sign = 1; memcpy(b->limbs,a->limbs,300*4);
        G2(g2_value(&scope,g2_call(&scope,left,"==",1,&right)) == RB_TRUE);
        b->limbs[0] = 2; G2(g2_value(&scope,g2_call(&scope,left,"<",1,&right)) == RB_TRUE);
    }
    free(bytes); g2_close(&t,&scope);
}
static void g2_api_bulk_array(void) {
    g2_tracker t = {0}; rb_handle_scope scope, arguments; rb_state *s = g2_open(&t,&scope);
    rb_handle array = g2_eval(&scope,"[]",NULL), args[513], result; unsigned i;
    G2(rb_scope_open(s,&arguments) == RB_OK);
    for (i=0; i<513; ++i) args[i] = g2_root(&arguments,rb_string_new(s,"kept",4));
    G2(rb_call(&arguments,array,"push",513,args,&result) == RB_OK);
    G2(g2_value(&arguments,result) == g2_value(&arguments,array));
    G2(rb_scope_close(&arguments) == RB_OK); rb_collect(s); rb_collect(s);
    g2_integer(&scope,g2_call(&scope,array,"size",0,NULL),513);
    result = g2_root(&scope,rb_fixnum(-1)); result = g2_call(&scope,array,"[]",1,&result);
    g2_text(&scope,result,"kept",4); g2_close(&t,&scope);
}
static size_t g2_fault_trial(size_t fault) {
    g2_tracker t = {0}; rb_handle_scope scope; rb_state *s = g2_open(&t,&scope);
    rb_handle graph, closure, binding, out; rb_array *a; rb_status status; size_t start, calls;
    graph = g2_eval(&scope,
        "class G2FaultText; def to_str(); 'tail'; end; end; "
        "class G2FaultIndex; def to_int(); 0; end; end; "
        "a=[]; done=0; left='head'; converter=G2FaultText.new; index=G2FaultIndex.new; "
        "p=proc {begin a.push(left+converter); a[index]; ensure done=7; end}; [p,binding]",NULL);
    a = (rb_array *)rb_header_of(g2_value(&scope,graph));
    closure = g2_root(&scope,a->items[0]); binding = g2_root(&scope,a->items[1]);
    rb_collect(s); start = t.calls; if (fault) t.deny = start+fault;
    status = rb_call(&scope,closure,"call",0,NULL,&out); calls = t.calls-start; t.deny = 0;
    G2(status == (fault ? RB_OOM : RB_OK));
    G2(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    rb_collect(s); rb_collect(s);
    if (!fault) g2_text(&scope,out,"headtail",8);
    out = g2_eval(&scope,"a.length",&binding);
    { int64_t length; G2(rb_get_integer(&scope,out,&length) == RB_OK && length >= 0 && length <= 1); }
    out = g2_call(&scope,closure,"call",0,NULL); g2_text(&scope,out,"headtail",8);
    g2_integer(&scope,g2_eval(&scope,"done",&binding),7);
    g2_close(&t,&scope); return calls;
}
static void g2_integrated(void) {
    g2_tracker t = {0}; rb_handle_scope scope; rb_state *s = g2_open(&t,&scope);
    rb_handle binding, out; rb_array *a;
    binding = g2_eval(&scope,
        "n=0; trace=[]; finished=0; writer=proc {|x| n=n+x}; reader=proc {n}; "
        "f=Fiber.new {begin [1,2,3].each {|x| if x>=2; writer.call(x); trace<<('item'+'!'); "
        "Fiber.yield(reader.call); else; trace<<'skip'; end}; ensure finished=1; end}; binding",NULL);
    g2_integer(&scope,g2_eval(&scope,"f.resume",&binding),2);
    (void)g2_eval(&scope,"n=40; trace.push('host')",&binding); rb_collect(s); rb_collect(s);
    g2_integer(&scope,g2_eval(&scope,"f.resume",&binding),43);
    g2_integer(&scope,g2_eval(&scope,"finished",&binding),0);
    (void)g2_eval(&scope,"f.resume",&binding); rb_collect(s);
    g2_integer(&scope,g2_eval(&scope,"finished",&binding),1);
    g2_integer(&scope,g2_eval(&scope,"reader.call",&binding),43);
    out = g2_eval(&scope,"trace",&binding); a = (rb_array *)rb_header_of(g2_value(&scope,out));
    G2(a->length == 4); g2_text(&scope,g2_root(&scope,a->items[0]),"skip",4);
    g2_text(&scope,g2_root(&scope,a->items[2]),"host",4);
    g2_close(&t,&scope);
}
#include "array_store_cases.inc"
#include "array_read_cases.inc"
void rb_test_g2_core(void) {
    size_t i, failures;
    g2_array_reads(); g2_array_stores(); g2_semantics(); g2_numeric_and_chunks(); g2_api_bulk_array(); g2_integrated(); failures = g2_fault_trial(0);
    for (i = 1; i <= failures; ++i) (void)g2_fault_trial(i);
    printf("G2 representative core: comparisons, conversion continuations, strings, arrays, fibers/Binding, and %zu persistent OOM points: passed\n",failures);
}
