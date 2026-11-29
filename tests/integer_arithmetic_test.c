#include "../src/rb_internal.h"
#include <math.h>
#include <stdio.h>

/* Ruby 3.4.1 Integer/Float contracts; C integer arithmetic and fmod are
 * independent oracles. Multiword products also use small-prime residues. */
#define IT(c) do { if (!(c)) { fprintf(stderr,"%s:%d: arithmetic: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union it_allocation { rb_test_alignment align; size_t bytes; } it_allocation;
typedef struct it_tracker { size_t bytes,calls,deny; int persistent,no_alloc; } it_tracker;
static void *it_alloc(void *context, void *old, size_t before, size_t after) {
    it_tracker *t=context; it_allocation *a=old ? (it_allocation *)old-1 : NULL,*b;
    IT(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    IT(!t->no_alloc); ++t->calls;
    if (t->deny && (t->calls==t->deny || (t->persistent && t->calls>t->deny))) return NULL;
    b=malloc(sizeof(*b)+after); IT(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *it_open(it_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={it_alloc,t,32u*1024u*1024u};
    IT(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; IT(rb_scope_open(s,scope)==RB_OK); return s;
}
static rb_value it_value(rb_handle_scope *scope, rb_handle h) { rb_value v; IT(rb_handle_get(scope,h,&v)==RB_OK); return v; }
static rb_handle it_root(rb_handle_scope *scope, rb_value v) { rb_handle h; IT(v!=RB_UNDEF); IT(rb_handle_push(scope,v,&h)==RB_OK); return h; }
static void it_collect(rb_state *s, it_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void it_idle(rb_state *s) {
    IT(s->current==s->main_fiber && s->current->status==RB_FIBER_RUNNING);
    IT(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    IT(!s->current->open_upvalues && s->current->transfer.kind==RB_X_NONE && s->current->handled_exception==RB_NIL);
}
static void it_close(it_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; it_idle(s); IT(t->bytes==s->gc.allocated_bytes);
    IT(rb_scope_close(scope)==RB_OK); rb_close(s); IT(!t->bytes);
}
static rb_handle it_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle h; rb_status status=rb_eval(scope,source,strlen(source),binding,&h);
    if (status!=RB_OK) {
        char message[256]; size_t n; fprintf(stderr,"arithmetic status %u: %s\n",(unsigned)status,source);
        if (rb_copy_string(scope,h,message,sizeof(message),&n)==RB_OK) fprintf(stderr,"%.*s\n",(int)n,message);
    }
    IT(status==RB_OK); return h;
}
static void it_true(rb_handle_scope *scope, const char *source) {
    if (it_value(scope,it_eval(scope,source,NULL))!=RB_TRUE) { fprintf(stderr,"arithmetic false: %s\n",source); IT(0); }
}
static rb_handle it_call(rb_handle_scope *scope, rb_handle a, const char *method, rb_handle b) {
    rb_handle h; IT(rb_call(scope,a,method,1,&b,&h)==RB_OK); return h;
}
static void it_number(rb_handle_scope *scope, rb_handle h, int64_t expected) {
    int64_t n=0; rb_status status=rb_get_integer(scope,h,&n);
    if (status!=RB_OK || n!=expected) fprintf(stderr,"integer result status=%u actual=%lld expected=%lld\n",(unsigned)status,(long long)n,(long long)expected);
    IT(status==RB_OK && n==expected);
}
static void it_semantics(void) {
    it_tracker t={0}; rb_handle_scope scope; rb_state *s=it_open(&t,&scope); unsigned i;
    static const char *const cases[]={
        "6*7==42 && 2+4*10==42 && 43%5*3==9 && 100/6/2==8",
        "[11/4,11/-4,-11/4,-11/-4]==[2,-3,-3,2]",
        "[11%4,11%-4,-11%4,-11%-4]==[3,-1,1,-3]",
        "[11.remainder(4),11.remainder(-4),(-11).remainder(4),(-11).remainder(-4)]==[3,3,-3,-3]",
        "11.divmod(-4)==[-3,-1] && (-12).divmod(-4)==[3,0] && 0.divmod(-4)==[0,0]",
        "(-11).div(4)==-3 && 11.modulo(-4)==-1 && 7.div(2.5)==2 && 7.divmod(2.5)==[2,2.0]",
        "7*2.5==17.5 && 7/2.0==3.5 && 7%2.5==2.0 && 7.remainder(-2.5)==2.0",
        "[7.0.div(-2.5),7.0.modulo(-2.5),7.0.remainder(-2.5)]==[-3,-0.5,2.0]",
        "1.0.div(0.1)==10 && 1.0.divmod(0.1)==[9,0.09999999999999995]",
        "(-1.0).divmod(0.1)==[-10,5.551115123125783e-17]",
        "1.0/((-0.0)%2.0)==-1e400 && 1.0/(0.0%-2.0)==1e400",
        "(-1.0).divmod(1e400)==[-1,1e400] && 1.0.divmod(-1e400)==[-1,-1e400]",
        "(-1.0).div(1e400)==0 && (-1.0).remainder(1e400)==-1.0",
        "(1e400%3).nan? && (3%(0.0/0.0)).nan? && (1e400).remainder(3).nan?",
        "begin; 1/0; false; rescue ZeroDivisionError=>x; StandardError===x && x.message=='divided by 0'; end",
        "begin; 1%0; false; rescue ZeroDivisionError; true; end",
        "begin; 1.0%0.0; false; rescue ZeroDivisionError; true; end",
        "begin; 1.div(-0.0); false; rescue ZeroDivisionError; true; end",
        "begin; 0.divmod(0); false; rescue ZeroDivisionError; true; end",
        "begin; 3.remainder(0.0); false; rescue ZeroDivisionError; true; end",
        "begin; begin; raise('old'); ensure; 1/0; end; rescue ZeroDivisionError=>x; x.cause.message=='old'; end",
        "begin; (1e400).divmod(2); false; rescue FloatDomainError; true; end",
        "begin; (0.0/0.0).div(2); false; rescue FloatDomainError; true; end",
        "begin; 3.div(); false; rescue ArgumentError; true; end",
        "begin; 3*Object.new; false; rescue TypeError; true; end",
        "-4611686018427387904*-1==4611686018427387904 && -4611686018427387904/-1==4611686018427387904",
        "18446744073709551615*18446744073709551615 == (18446744073709551614*18446744073709551615)+18446744073709551615",
        "a=18446744073709551615; [a.divmod(1),a.divmod(-1),(-a).divmod(1),(-a).divmod(-1)]==[[a,0],[-a,0],[-a,0],[a,0]]",
        "a=18446744073709551615; [1.divmod(a),(-1).divmod(a),1.divmod(-a),(-1).divmod(-a)]==[[0,1],[-1,a-1],[-1,1-a],[0,-1]]",
        "a=18446744073709551615; a*a/a==a && (a*a)%a==0 && (a*a+1).remainder(-a)==1",
        "class ITCoerce; def coerce(x); [40,2]; end; end; c=ITCoerce.new; [3*c,3/c,3.div(c),3%c,3.modulo(c),3.divmod(c),3.remainder(c)]==[80,20,20,0,0,[20,0],0]",
        "class ITBad; def coerce(x); [1]; end; end; begin; 1%ITBad.new; false; rescue TypeError; true; end",
        ("class ITSelector; def %(x); 1; end; def modulo(x); 2; end; def div(x); 3; end; def divmod(x); 4; end; def remainder(x); 5; end; end; "
          "class ITReturn; def coerce(x); [ITSelector.new,0]; end; end; c=ITReturn.new; [1%c,1.modulo(c),1.div(c),1.divmod(c),1.remainder(c)]==[1,2,3,4,5]"),
        "n=0; class ITEval; def %(v); v; end; end; (ITEval.new % (n=n+42))==42 && n==42"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { it_true(&scope,cases[i]); it_idle(s); it_collect(s,&t); }
    it_true(&scope,"class Integer; def *(x); 42; end; def /(x); 41; end; def %(x); 40; end; end; [2*3,2/3,2%3]==[42,41,40]");
    it_close(&t,&scope);
}
static uint64_t it_random(uint64_t *seed) { *seed^=*seed<<13; *seed^=*seed>>7; *seed^=*seed<<17; return *seed; }
static rb_handle it_big(rb_handle_scope *scope, uint32_t n, int sign, uint64_t *seed) {
    rb_state *s=scope->state; rb_bigint *b=(rb_bigint *)rb_object_new(s,RB_T_BIGINT,sizeof(*b),RB_CORE_INTEGER);
    rb_handle h; uint32_t i; IT(b); h=it_root(scope,rb_heap_value(b));
    b->limbs=rb_mem(s,NULL,0,(size_t)n*4); IT(b->limbs); b->capacity=b->length=n; b->sign=sign;
    for (i=0;i<n;++i) b->limbs[i]=(uint32_t)it_random(seed);
    b->limbs[n-1]|=UINT32_C(0x80000000); return h;
}
static uint64_t it_residue(rb_value value, uint32_t prime) {
    uint64_t r=0; uint32_t i; rb_bigint *b;
    if (rb_is_fixnum(value)) { int64_t x=rb_fixnum_get(value); return (x<0 ? (uint64_t)-x : (uint64_t)x)%prime; }
    IT(rb_type(value,RB_T_BIGINT)); b=(rb_bigint *)rb_header_of(value);
    for (i=b->length;i-- > 0;) r=((r<<32)|b->limbs[i])%prime;
    return r;
}
static void it_oracles(void) {
    it_tracker t={0}; rb_handle_scope outer; rb_state *s=it_open(&t,&outer);
    uint64_t seed=UINT64_C(0x429af009517cb631); unsigned i,j;
    {
        rb_handle_scope scope; rb_handle a,p,zero,one,two,negative,q,expected; rb_bigint *b; rb_array *pair;
        IT(rb_scope_open(s,&scope)==RB_OK); a=it_big(&scope,96,1,&seed);
        b=(rb_bigint *)rb_header_of(it_value(&scope,a));
        for (i=0;i<96;++i) b->limbs[i]=UINT32_MAX;
        p=it_call(&scope,a,"*",a); b=(rb_bigint *)rb_header_of(it_value(&scope,p));
        IT(b->length==192 && b->limbs[0]==1 && b->limbs[96]==UINT32_MAX-1);
        for (i=1;i<192;++i) if (i!=96) IT(b->limbs[i]==(i<96 ? 0u : UINT32_MAX));
        zero=it_root(&scope,rb_fixnum(0)); one=it_root(&scope,rb_fixnum(1));
        two=it_root(&scope,rb_fixnum(2)); negative=it_root(&scope,rb_fixnum(-2));
        p=it_call(&scope,it_call(&scope,it_call(&scope,a,"*",two),"+",one),"divmod",negative);
        pair=(rb_array *)rb_header_of(it_value(&scope,p)); IT(pair->items[1]==rb_fixnum(-1)); q=it_root(&scope,pair->items[0]);
        expected=it_call(&scope,zero,"-",it_call(&scope,a,"+",one)); IT(it_value(&scope,it_call(&scope,q,"==",expected))==RB_TRUE);
        it_number(&scope,it_call(&scope,zero,"/",a),0); it_number(&scope,it_call(&scope,zero,"%",a),0);
        IT(rb_scope_close(&scope)==RB_OK);
    }
    for (i=0;i<2048;++i) {
        rb_handle_scope scope; rb_handle a,b,pair; rb_array *v;
        int64_t x=(int64_t)(it_random(&seed)&UINT64_C(0x7fffffff)),y=(int64_t)(it_random(&seed)&UINT64_C(0x7fffffff))+1,q,r;
        if (i&1) x=-x;
        if (i&2) y=-y;
        q=x/y; r=x%y;
        IT(rb_scope_open(s,&scope)==RB_OK); a=it_root(&scope,rb_fixnum(x)); b=it_root(&scope,rb_fixnum(y));
        it_number(&scope,it_call(&scope,a,"*",b),x*y); it_number(&scope,it_call(&scope,a,"remainder",b),r);
        if (r && ((x<0)!=(y<0))) { --q; r+=y; }
        it_number(&scope,it_call(&scope,a,"/",b),q); it_number(&scope,it_call(&scope,a,"%",b),r);
        pair=it_call(&scope,a,"divmod",b); v=(rb_array *)rb_header_of(it_value(&scope,pair));
        IT(v->length==2 && v->items[0]==rb_fixnum(q) && v->items[1]==rb_fixnum(r));
        IT(rb_scope_close(&scope)==RB_OK);
    }
    for (i=0;i<128;++i) {
        static const uint32_t primes[]={2147483647,1000000007,998244353};
        rb_handle_scope scope; rb_handle a,b,p,q,r,reconstructed,zero; rb_array *pair;
        uint64_t before=s->instructions;
        IT(rb_scope_open(s,&scope)==RB_OK);
        a=it_big(&scope,i ? 3+(uint32_t)(it_random(&seed)%94) : 96,i&1 ? -1 : 1,&seed);
        b=it_big(&scope,i ? 3+(uint32_t)(it_random(&seed)%94) : 96,i&2 ? -1 : 1,&seed);
        p=it_call(&scope,a,"*",b);
        for (j=0;j<sizeof(primes)/sizeof(*primes);++j)
            IT(it_residue(it_value(&scope,p),primes[j])==it_residue(it_value(&scope,a),primes[j])*it_residue(it_value(&scope,b),primes[j])%primes[j]);
        IT(it_value(&scope,it_call(&scope,it_call(&scope,p,"/",b),"==",a))==RB_TRUE);
        p=it_call(&scope,a,"divmod",b); pair=(rb_array *)rb_header_of(it_value(&scope,p));
        q=it_root(&scope,pair->items[0]); r=it_root(&scope,pair->items[1]); zero=it_root(&scope,rb_fixnum(0));
        reconstructed=it_call(&scope,it_call(&scope,q,"*",b),"+",r);
        IT(it_value(&scope,it_call(&scope,a,"==",reconstructed))==RB_TRUE);
        IT(it_value(&scope,it_call(&scope,r,i&2 ? "<=" : ">=",zero))==RB_TRUE);
        IT(it_value(&scope,it_call(&scope,r,i&2 ? ">" : "<",b))==RB_TRUE);
        if (!i) IT(s->instructions>before+128);
        it_collect(s,&t); IT(rb_scope_close(&scope)==RB_OK);
    }
    for (i=0;i<8192;++i) {
        uint64_t a=it_random(&seed),b=it_random(&seed),got,want; double x,y,z;
        if ((a & ~RB_SIGN)>=UINT64_C(0x7ff0000000000000)) a^=UINT64_C(0x0010000000000000);
        if ((b & ~RB_SIGN)>=UINT64_C(0x7ff0000000000000)) b^=UINT64_C(0x0010000000000000);
        if (!(b & ~RB_SIGN)) b|=1;
        memcpy(&x,&a,8); memcpy(&y,&b,8); z=fmod(x,y); memcpy(&want,&z,8);
        got=rb_float_remainder_bits(a,b); IT(got==want);
        z=floor(x); memcpy(&want,&z,8); IT(rb_float_floor_bits(a)==want);
    }
    IT(rb_float_remainder_bits(UINT64_C(0x7fefffffffffffff),1)==0);
    IT(rb_float_remainder_bits(UINT64_C(0x8000000000000003),2)==UINT64_C(0x8000000000000001));
    IT(rb_float_remainder_bits(UINT64_C(0x0010000000000000),UINT64_C(0x000fffffffffffff))==1);
    it_close(&t,&outer);
}
static rb_status it_native(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                          const rb_handle *args, rb_handle *out, void *context) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status;
    (void)self; (void)argc; (void)args; (void)context; rb_collect(s);
    status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status!=RB_OK) return status;
    {
        const char *text="[18446744073709551615,18446744073709551614]";
        return rb_eval(scope,text,strlen(text),NULL,out);
    }
}
static size_t it_fault(unsigned mode, size_t fail, int persistent) {
    it_tracker t={0}; rb_handle_scope scope; rb_state *s=it_open(&t,&scope); rb_handle binding,p,out,park,text;
    rb_status status; size_t start,calls,roots; rb_code *code=NULL;
    const char *compile="begin; a=18446744073709551615; (a*a+1).divmod(-a); ensure; done=7; end";
    IT(rb_define_native(s,"it_native",it_native,NULL)==RB_OK);
    binding=it_eval(&scope,
        "class ITFault; def coerce(x); it_native; end; end; "
        "class ITPark; def coerce(x); local=0; Fiber.yield(binding); [84,2]; end; end; "
        "n=0; done=0; finished=0; reader=proc {n}; c=ITFault.new; "
        "f=Fiber.new {begin; v=1/ITPark.new; n=n+v; ensure; finished=9; end}; "
        "p=proc {begin; a=1*c; (a+1).divmod(-18446744073709551615); ensure; done=7; end}; binding",NULL);
    park=it_eval(&scope,"f.resume",&binding); p=it_eval(&scope,"p",&binding);
    if (mode==2) p=it_eval(&scope,"proc {begin; (1e300).divmod(-0.3); ensure; done=7; end}",&binding);
    text=it_root(&scope,rb_string_new(s,compile,strlen(compile))); it_collect(s,&t); roots=s->root_count; start=t.calls;
    if (fail) t.deny=start+fail;
    t.persistent=persistent;
    status=mode ? rb_call(&scope,p,"call",0,NULL,&out) : rb_compile_text(s,it_value(&scope,text),
        (rb_binding *)rb_header_of(it_value(&scope,binding)),&code);
    if (!mode) { IT(fail ? code==NULL : code!=NULL); IT(s->root_count==roots); }
    calls=t.calls-start; IT(status==(fail ? RB_OOM : RB_OK)); it_idle(s); it_collect(s,&t); t.deny=0;
    IT(rb_call(&scope,p,"call",0,NULL,&out)==RB_OK);
    it_number(&scope,it_eval(&scope,"done",&binding),7); it_number(&scope,it_eval(&scope,"finished",&binding),0);
    (void)it_eval(&scope,"n=40",&binding); (void)it_eval(&scope,"local=42",&park); it_collect(s,&t);
    it_number(&scope,it_eval(&scope,"f.resume",&binding),82); it_number(&scope,it_eval(&scope,"reader.call",&binding),82);
    it_number(&scope,it_eval(&scope,"local",&park),42); it_number(&scope,it_eval(&scope,"finished",&binding),9);
    it_close(&t,&scope); return calls;
}
void rb_test_integer_product_cells(void) {
    static const uint32_t sizes[][2]={{2,3},{1,128},{128,1},{7,18},{8,16},{3,43}};
    it_tracker t={0}; rb_handle_scope scope; rb_state *s=it_open(&t,&scope); rb_fiber *f=s->current;
    uint64_t seed=1; unsigned j; uint32_t i;
    for (j=0;j<sizeof(sizes)/sizeof(*sizes);++j) {
        uint32_t m=sizes[j][0],n=sizes[j][1],lo=m<n ? m : n,hi=m>n ? m : n,calls=0;
        rb_handle a=it_big(&scope,m,j&1 ? -1 : 1,&seed),b=it_big(&scope,n,j&2 ? -1 : 1,&seed);
        rb_bigint *x=(rb_bigint *)rb_header_of(it_value(&scope,a)),*y=(rb_bigint *)rb_header_of(it_value(&scope,b));
        rb_value result; int done=0;
        for (i=0;i<m;++i) x->limbs[i]=UINT32_MAX;
        for (i=0;i<n;++i) y->limbs[i]=UINT32_MAX;
        IT(rb_stack_reserve(s,1,0,0)==RB_OK); rb_root_store(s,&f->values[0],it_value(&scope,b)); f->value_count=1;
        rb_root_store(s,&f->request.receiver,it_value(&scope,a)); rb_root_store(s,&f->request.selector,rb_intern(s,"*",1));
        rb_root_store(s,&f->request.block,RB_NIL); rb_root_store(s,&f->request.keywords,RB_UNDEF);
        f->request.args_base=0; f->request.argc=1; f->request.destination=RB_NO_INDEX; f->request.call_flags=4;
        IT(rb_start_call(s)==RB_OK);
        while (!done) { IT(rb_integer_calculate(s,0,N_MUL,it_value(&scope,a),it_value(&scope,b),&done)==RB_OK); ++calls; if (!done) it_collect(s,&t); }
        IT(calls==(m+n+(uint64_t)m*n+2+127)/128);
        IT(rb_run(s,0,&result)==RB_OK); f->value_count=0; x=(rb_bigint *)rb_header_of(result);
        IT(x->length==m+n && x->sign==((j&1)!=0 ? -1 : 1)*((j&2)!=0 ? -1 : 1));
        for (i=0;i<x->length;++i) IT(x->limbs[i]==(i==0 ? 1u : i<lo ? 0u : i==hi ? UINT32_MAX-1 : UINT32_MAX));
        it_number(&scope,it_call(&scope,a,"*",it_root(&scope,rb_fixnum(0))),0);
        it_number(&scope,it_call(&scope,it_root(&scope,rb_fixnum(0)),"*",b),0); it_idle(s); it_collect(s,&t);
    }
    it_close(&t,&scope); puts("Product cells: 6 asymmetric/carry/sign shapes, 12 zero products, exact 128-unit slices across GC: passed");
}
void rb_test_integer_arithmetic(void) {
    size_t compile,execution,floating,i;
    rb_test_integer_product_cells(); it_semantics(); it_oracles(); compile=it_fault(0,0,0); execution=it_fault(1,0,0); floating=it_fault(2,0,0);
    for (i=1;i<=compile;++i) { (void)it_fault(0,i,0); (void)it_fault(0,i,1); }
    for (i=1;i<=execution;++i) (void)it_fault(1,i,1);
    for (i=1;i<=floating;++i) (void)it_fault(2,i,1);
    printf("Integer products/floor division, modulo/coercion (2048 integer, 128 multiword, 8192 Float oracles), retained graph, and %zu compiler + %zu execution failure checks: passed\n",compile*2,execution+floating);
}
