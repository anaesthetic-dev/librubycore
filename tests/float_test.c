#include "../src/rb_internal.h"
#include <stdio.h>

/* Ruby 3.4.1 Float/Integer and numeric-literal contracts. Decimal bit fixtures
 * come from binary64 arithmetic; strtod is an independent C-library oracle. */
#define NT(c) do { if (!(c)) { fprintf(stderr,"%s:%d: numeric: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union nt_allocation { rb_test_alignment align; size_t size; } nt_allocation;
typedef struct nt_tracker { size_t bytes,calls,deny; int persistent,no_alloc; } nt_tracker;
static void *nt_alloc(void *context, void *old, size_t before, size_t after) {
    nt_tracker *t=context; nt_allocation *a=old ? (nt_allocation *)old-1 : NULL,*b;
    NT(a ? a->size==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    NT(!t->no_alloc); ++t->calls;
    if (t->deny && (t->calls==t->deny || (t->persistent && t->calls>t->deny))) return NULL;
    b=malloc(sizeof(*b)+after); NT(b); b->size=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *nt_open(nt_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={nt_alloc,t,32u*1024u*1024u};
    NT(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; NT(rb_scope_open(s,scope)==RB_OK); return s;
}
static void nt_idle(rb_state *s) {
    NT(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    NT(!s->current->open_upvalues && s->current->transfer.kind==RB_X_NONE && s->current->handled_exception==RB_NIL);
}
static void nt_collect(rb_state *s, nt_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void nt_close(nt_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; nt_idle(s); NT(s->gc.allocated_bytes==t->bytes);
    NT(rb_scope_close(scope)==RB_OK); rb_close(s); NT(!t->bytes);
}
static rb_value nt_value(rb_handle_scope *scope, rb_handle h) {
    rb_value v; NT(rb_handle_get(scope,h,&v)==RB_OK); return v;
}
static rb_handle nt_root(rb_handle_scope *scope, rb_value v) {
    rb_handle h; NT(rb_handle_push(scope,v,&h)==RB_OK); return h;
}
static rb_handle nt_eval(rb_handle_scope *scope, const char *text, const rb_handle *binding) {
    rb_handle h; rb_status status=rb_eval(scope,text,strlen(text),binding,&h);
    if (status!=RB_OK) {
        char message[256]; size_t n; fprintf(stderr,"numeric status %u: %s\n",(unsigned)status,text);
        if (rb_copy_string(scope,h,message,sizeof(message),&n)==RB_OK) fprintf(stderr,"%.*s\n",(int)n,message);
    }
    NT(status==RB_OK); return h;
}
static void nt_true(rb_handle_scope *scope, const char *text) {
    if (nt_value(scope,nt_eval(scope,text,NULL))!=RB_TRUE) { fprintf(stderr,"numeric false: %s\n",text); NT(0); }
}
static void nt_integer(rb_handle_scope *scope, const char *text, const rb_handle *binding, int64_t expected) {
    rb_handle h=nt_eval(scope,text,binding); int64_t n; NT(rb_get_integer(scope,h,&n)==RB_OK && n==expected);
}
static void nt_decimal(void) {
    static const struct { const char *text; uint64_t bits; } exact[]={
        {"0.0",0}, {"-0.0",RB_SIGN}, {"0e999999999999999999999",0}, {"1e9999",UINT64_C(0x7ff0000000000000)},
        {"-1e-9999",RB_SIGN}, {"0.1",UINT64_C(0x3fb999999999999a)}, {"1.5",UINT64_C(0x3ff8000000000000)},
        {"9007199254740993.0",UINT64_C(0x4340000000000000)},
        {"9007199254740995.0",UINT64_C(0x4340000000000002)},
        {"1.00000000000000011102230246251565404236316680908203125",UINT64_C(0x3ff0000000000000)},
        {"1.00000000000000011102230246251565404236316680908203126",UINT64_C(0x3ff0000000000001)},
        {"1.00000000000000033306690738754696212708950042724609375",UINT64_C(0x3ff0000000000002)},
        {"2.4703282292062327e-324",0}, {"2.4703282292062328e-324",1}, {"4.9406564584124654e-324",1},
        {"2.2250738585072012e-308",UINT64_C(0x0010000000000000)},
        {"2.2250738585072011e-308",UINT64_C(0x000fffffffffffff)},
        {"1.7976931348623157e308",UINT64_C(0x7fefffffffffffff)},
        {"1.7976931348623159e308",UINT64_C(0x7ff0000000000000)},
        {"  +1_2.5_0e-1  ",UINT64_C(0x3ff4000000000000)}
    };
    static const char *const bad[]={"", " ",".","1__0","1_","_1","1._0","1e","1e+","1e_1","1e1_","1 2","NaN","Infinity"};
    uint32_t seed=73; unsigned i,j; uint64_t bits,expected; char text[1200],*end;
    for (i=0;i<sizeof(exact)/sizeof(*exact);++i) {
        NT(rb_decimal_bits(exact[i].text,strlen(exact[i].text),&bits));
        if (bits!=exact[i].bits) fprintf(stderr,"decimal bits mismatch: %s\n",exact[i].text);
        NT(bits==exact[i].bits);
    }
    for (i=0;i<sizeof(bad)/sizeof(*bad);++i) NT(!rb_decimal_bits(bad[i],strlen(bad[i]),&bits));
    /* A nonzero suffix beyond the retained prefix must break a midpoint tie. */
    j=(unsigned)strlen(exact[9].text); memcpy(text,exact[9].text,j); memset(text+j,'0',1000-j); text[1000]='1'; text[1001]=0;
    NT(rb_decimal_bits(text,strlen(text),&bits) && bits==UINT64_C(0x3ff0000000000001));
    {
        /* Generate the exact minimum-subnormal midpoint as 5^1075 / 10^1075,
         * using a decimal-digit oracle independent of the binary-limb parser. */
        unsigned char digits[800]={1}; unsigned n=1,k;
        for (i=0;i<1075;++i) {
            unsigned carry=0;
            for (j=0;j<n;++j) { unsigned x=digits[j]*5u+carry; digits[j]=(unsigned char)(x%10); carry=x/10; }
            if (carry) { NT(n<sizeof(digits)); digits[n++]=(unsigned char)carry; }
        }
        text[0]='0'; text[1]='.'; memset(text+2,'0',1075-n); k=1077-n;
        for (j=n;j-- > 0;) text[k++]=(char)('0'+digits[j]);
        text[k]=0; NT(rb_decimal_bits(text,k,&bits) && bits==0);
        text[k++]='1'; text[k]=0; NT(rb_decimal_bits(text,k,&bits) && bits==1);
    }
    for (i=0;i<2048;++i) {
        unsigned length=1+i%1024; int exponent=(int)(i%653)-333; double oracle;
        text[0]=(char)('1'+i%9); text[1]='.';
        for (j=0;j<length;++j) { seed=seed*1664525u+1013904223u; text[j+2]=(char)('0'+seed%10); }
        NT(snprintf(text+length+2,sizeof(text)-length-2,"e%d",exponent)>0);
        oracle=strtod(text,&end); NT(!*end); memcpy(&expected,&oracle,8);
        NT(rb_decimal_bits(text,strlen(text),&bits));
        if (bits!=expected) fprintf(stderr,"decimal oracle mismatch #%u: %.80s\n",i,text);
        NT(bits==expected);
    }
}
static void nt_semantics(void) {
    nt_tracker t={0}; rb_handle_scope scope; rb_state *s=nt_open(&t,&scope); unsigned i;
    static const char *const cases[]={
        "1.25+2.5==3.75 && 2+0.5==2.5 && 2-0.5==1.5 && 2.5-2==0.5",
        "2.0+3.0*4.0==14.0 && 18.0/3.0/2.0==3.0 && (2.0+3.0)*4==20.0",
        "class NTOperators; def *(x); x; end; def /(x); x+2; end; end; NTOperators.new*40.0==40.0 && NTOperators.new/40.0==42.0",
        "(1.0/0.0).infinite?==1 && (1.0/-0.0).infinite?==-1 && (0.0/0.0).nan?",
        "x=0.0/0.0; x!=x && (x==x)==false && (x<0)==false && (x>0)==false && (0<=x)==false && (0>=x)==false",
        "x=0.0/0.0; (x.positive?)==false && (x.negative?)==false && (x.finite?)==false && x.infinite?==nil",
        "(-0.0).zero? && (-0.0)==0 && (1.0/(-(-0.0))).infinite?==1 && (-0.0).negative?==false",
        "(1e-320).positive? && (-1e-320).negative? && 1e300.finite? && 1.0.infinite?==nil",
        "(-2.5).abs==2.5 && (-2.5).magnitude==2.5 && (+2.5)==2.5 && (+2)==2",
        "1_000.0e-0_3==1.0 && 08.25==8.25 && 1e2==100 && 012==10 && 1_000==1000",
        "0xfffc==65532 && 0Xde_ad==57005 && 0xE+2==16 && 0e2==0",
        "0b10_10==0o12 && 0B11==0D03 && 0O72==0d58 && -0x80==-128",
        "0xffff_ffff_ffff_ffff==18446744073709551615 && (0b101 << 2 | 0x03)==23",
        "(2.9).to_i==2 && (-2.9).to_int==-2 && (1e-300).to_i==0",
        "(1e100).to_i.to_f==1e100 && (-1e100).to_i.to_f==-1e100",
        "(1e100).to_i<1e101 && (-1e100).to_i>-1e101",
        "begin; (1e999).to_i; false; rescue FloatDomainError=>e; RangeError===e; end",
        "begin; (0.0/0.0).to_i; false; rescue FloatDomainError; true; end",
        "9007199254740993.to_f==9007199254740992.0 && 9007199254740995.to_f==9007199254740996.0",
        "9007199254740992.0<9007199254740993 && 9007199254740992.0!=9007199254740993",
        "-9007199254740992.0>-9007199254740993 && (-1.5)<-1 && 1.5>1",
        "1e999>18446744073709551615 && (-1e999)<-18446744073709551615 && 5e-324>0 && (-5e-324)<0",
        "1.coerce(2)==[2,1] && 1.coerce(2.5)==[2.5,1.0] && 1.5.coerce(2)==[2.0,1.5]",
        "1.5.coerce(' 2.25 ')==[2.25,1.5] && 1.coerce('2')==[2.0,1.0]",
        "class NTConvert; def to_f(); 2.5; end; end; 1.0.coerce(NTConvert.new)==[2.5,1.0]",
        "class NTCoerce; def coerce(x); [40.0,2.0]; end; end; 1+NTCoerce.new==42 && 1.0+NTCoerce.new==42",
        "class NTSubtract; def coerce(x); [44.0,2.0]; end; end; 1-NTSubtract.new==42 && 1.0-NTSubtract.new==42",
        "class NTMultiply; def coerce(x); [21.0,2]; end; end; 1.0*NTMultiply.new==42",
        "class NTDivide; def coerce(x); [84.0,2]; end; end; 1.0/NTDivide.new==42",
        "class NTCompare; def coerce(x); [1.0,2]; end; end; 999.0<NTCompare.new",
        "class NTEqual; def ==(x); 0; end; end; 1.0==NTEqual.new",
        "class NTResult; def +(x); 'kept'; end; end; class NTPair; def coerce(x); [NTResult.new,2]; end; end; 1+NTPair.new=='kept'",
        "begin; 1+'2'; false; rescue TypeError; true; end",
        "begin; 1.0+nil; false; rescue TypeError; true; end",
        "begin; 1.0<'2'; false; rescue ArgumentError; true; end",
        "begin; class NTBad; def coerce(x); [1]; end; end; 1+NTBad.new; false; rescue TypeError; true; end",
        "begin; class NTBadFloat; def to_f(); 2; end; end; 1.0.coerce(NTBadFloat.new); false; rescue TypeError; true; end",
        "begin; 1.0.coerce('bad'); false; rescue ArgumentError; true; end",
        "class NTRaising; def coerce(x); raise('coercion'); end; end; begin; 1.0+NTRaising.new; false; rescue=>e; e.message=='coercion'; end",
        "h={1.0=>40,1=>2}; h[1.0]+h[1]==42 && h.size==2"
    };
    static const char *const bad[]={
        "0x", "0B", "0o", "0d", "0x_1", "0xA__B", "0b0_", "0b12", "0o8", "0dA", "0x10000000000000000",
        "1.0e", "1e+", "1e-", "1e_2", "1.0__2", "1.0_", ".5", "1.2.3", "1e1.2", "1.2r", "1.2i",
        "1.0**", "1.0/", "1.0*", "def nt_splat(); yield *[1.0e]; end"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { nt_true(&scope,cases[i]); nt_idle(s); nt_collect(s,&t); }
    for (i=0;i<sizeof(bad)/sizeof(*bad);++i) {
        rb_handle h; NT(rb_eval(&scope,bad[i],strlen(bad[i]),NULL,&h)==RB_EXCEPTION);
        NT(rb_header_of(nt_value(&scope,h))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYNTAX_ERROR]));
    }
    nt_true(&scope,"p=proc {|x| x+2.0}; p.call(1.0); class Float; def +(x); 42; end; end; p.call(1.0)==42");
    nt_true(&scope,"class Float; def -@(); 41; end; def +@(); 42; end; end; x=1.0; (-x)==41 && (+x)==42");
    nt_true(&scope,"+1.0==1.0 && -1.0==-1.0 && -(1.0)==41 && +(1.0)==42");
    nt_true(&scope,"class Float; def ==(x); false; end; end; (1.0==1.0)==false && 1.0===1.0");
    nt_close(&t,&scope);
}
static void nt_api_and_rounding(void) {
    nt_tracker t={0}; rb_handle_scope scope,inner; rb_state *s=nt_open(&t,&scope); rb_handle h={0},out,stale;
    double d=17; uint64_t bits; unsigned i;
    static const uint64_t patterns[]={0,RB_SIGN,1,RB_SIGN|1,UINT64_C(0x7fefffffffffffff),
        UINT64_C(0x7ff0000000000000),UINT64_C(0x7ff8000000000123)};
    for (i=0;i<sizeof(patterns)/sizeof(*patterns);++i) {
        h=nt_root(&scope,rb_float_new(s,patterns[i])); nt_collect(s,&t);
        NT(rb_get_float(&scope,h,&d)==RB_OK); memcpy(&bits,&d,8); NT(bits==patterns[i]);
        NT(rb_get_float(&scope,h,NULL)==RB_BAD_HANDLE);
    }
    {
        rb_handle arg=nt_root(&scope,rb_float_new(s,1)); rb_array *pair;
        NT(rb_call(&scope,h,"coerce",1,&arg,&out)==RB_OK);
        pair=(rb_array *)rb_header_of(nt_value(&scope,out));
        NT(pair->items[0]==nt_value(&scope,arg) && pair->items[1]==nt_value(&scope,h));
    }
    h=nt_root(&scope,rb_fixnum(1)); d=17;
    NT(rb_get_float(&scope,h,&d)==RB_EXCEPTION && d==17);
    NT(rb_scope_open(s,&inner)==RB_OK); stale=nt_root(&inner,RB_FZERO);
    NT(rb_get_float(&scope,stale,&d)==RB_BAD_HANDLE && d==17);
    NT(rb_scope_close(&inner)==RB_OK); NT(rb_get_float(&scope,stale,&d)==RB_BAD_HANDLE && d==17);
    /* Rounding near overflow, and a low sticky bit a thousand bits below it. */
    for (i=0;i<3;++i) {
        rb_bigint *b=(rb_bigint *)rb_object_new(s,RB_T_BIGINT,sizeof(*b),RB_CORE_INTEGER); unsigned j;
        NT(b); h=nt_root(&scope,rb_heap_value(b)); b->limbs=rb_mem(s,NULL,0,32*4); NT(b->limbs);
        b->length=b->capacity=32; b->sign=1; memset(b->limbs,0,32*4);
        for (j=970;j<1024;++j) b->limbs[j/32]|=UINT32_C(1)<<(j%32);
        if (i==0) { b->limbs[970/32]-=UINT32_C(1)<<(970%32); b->limbs[0]=1; }
        if (i==2) b->limbs[0]=1;
        NT(rb_call(&scope,h,"to_f",0,NULL,&out)==RB_OK); NT(rb_get_float(&scope,out,&d)==RB_OK); memcpy(&bits,&d,8);
        NT(bits==(i ? UINT64_C(0x7ff0000000000000) : UINT64_C(0x7fefffffffffffff)));
    }
    nt_close(&t,&scope);
}
static rb_status nt_reenter(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *context) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status;
    (void)self; (void)argc; (void)args; (void)context;
    rb_collect(s); status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status!=RB_OK) return status;
    return rb_eval(scope,"40.0+2.0",8,NULL,out);
}
static void nt_callbacks(void) {
    nt_tracker t={0}; rb_handle_scope scope; rb_state *s=nt_open(&t,&scope); rb_handle b;
    NT(rb_define_native(s,"nt_reenter",nt_reenter,NULL)==RB_OK);
    nt_true(&scope,"class NTNative; def coerce(x); y=nt_reenter; [y,0.0]; end; end; 1+NTNative.new==42");
    nt_true(&scope,"class NTNativeFloat; def to_f(); nt_reenter; end; end; 1.0.coerce(NTNativeFloat.new)==[42.0,1.0]");
    b=nt_eval(&scope,"class NTSuspend; def coerce(x); Fiber.yield(:coerce); [40.0,2.0]; end; end; "
        "n=0; done=0; f=Fiber.new {begin; v=1+NTSuspend.new; n=n+v.to_i; ensure; done=1; end}; binding",NULL);
    NT(rb_is_symbol(nt_value(&scope,nt_eval(&scope,"f.resume",&b))));
    (void)nt_eval(&scope,"n=40",&b); nt_collect(s,&t);
    nt_integer(&scope,"done",&b,0); nt_integer(&scope,"f.resume",&b,82); nt_integer(&scope,"done",&b,1);
    b=nt_eval(&scope,"class NTToFloat; def to_f(); Fiber.yield(:to_f); 2.0; end; end; "
        "f=Fiber.new {1.0.coerce(NTToFloat.new)}; binding",NULL);
    NT(rb_is_symbol(nt_value(&scope,nt_eval(&scope,"f.resume",&b)))); nt_collect(s,&t);
    NT(nt_value(&scope,nt_eval(&scope,"f.resume==[2.0,1.0]",&b))==RB_TRUE);
    nt_close(&t,&scope);
}
static size_t nt_compile_fault(size_t fail, int persistent) {
    nt_tracker t={0}; rb_handle_scope scope; rb_state *s=nt_open(&t,&scope); rb_handle text; rb_code *code;
    const char *source="f=proc {|x| (x+1.25)*2.0}; [f.call(19.75),5e-324,-1e999,9007199254740993.to_f]";
    size_t start,roots; rb_status status;
    text=nt_root(&scope,rb_string_new(s,source,strlen(source))); roots=s->root_count; start=t.calls;
    if (fail) t.deny=start+fail;
    t.persistent=persistent; status=rb_compile_text(s,nt_value(&scope,text),NULL,&code);
    NT(status==(fail ? RB_OOM : RB_OK)); NT(fail ? code==NULL : code!=NULL); NT(s->root_count==roots);
    start=t.calls-start; nt_collect(s,&t); t.deny=0;
    nt_true(&scope,"(40.0+2).to_i==42"); nt_close(&t,&scope); return start;
}
static size_t nt_execution_fault(size_t fail) {
    nt_tracker t={0}; rb_handle_scope scope; rb_state *s=nt_open(&t,&scope); rb_handle b,p,out;
    size_t start,calls; rb_status status;
    b=nt_eval(&scope,"class NTFault; def to_f(); 'alloc'+'ate'; 1e-320; end; end; "
        "class NTParked; def coerce(x); Fiber.yield(:parked); [40.0,2.0]; end; end; "
        "n=0; done=0; finished=0; reader=proc {n}; c=NTFault.new; "
        "f=Fiber.new {begin; v=1+NTParked.new; n=n+v.to_i; ensure; finished=9; end}; "
        "p=proc {begin; pair=(1e-320).coerce(c); pair[0]+pair[1]; ensure; done=7; end}; binding",NULL);
    (void)nt_eval(&scope,"f.resume",&b); p=nt_eval(&scope,"p",&b); nt_collect(s,&t); start=t.calls;
    if (fail) t.deny=start+fail;
    t.persistent=1; status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    NT(status==(fail ? RB_OOM : RB_OK)); nt_idle(s); nt_collect(s,&t); t.deny=0;
    NT(rb_call(&scope,p,"call",0,NULL,&out)==RB_OK);
    nt_integer(&scope,"done",&b,7); nt_integer(&scope,"finished",&b,0);
    (void)nt_eval(&scope,"n=40",&b); nt_collect(s,&t);
    nt_integer(&scope,"f.resume",&b,82); nt_integer(&scope,"reader.call",&b,82); nt_integer(&scope,"finished",&b,9);
    nt_close(&t,&scope); return calls;
}
void rb_test_float(void) {
    size_t i,compiler,execution;
    nt_decimal(); nt_semantics(); nt_api_and_rounding(); nt_callbacks();
    compiler=nt_compile_fault(0,0); execution=nt_execution_fault(0);
    for (i=1;i<=compiler;++i) { (void)nt_compile_fault(i,0); (void)nt_compile_fault(i,1); }
    for (i=1;i<=execution;++i) (void)nt_execution_fault(i);
    printf("Float literals/rounding (2048 C-oracle cases), arithmetic/coercion, API, retained Fiber/Binding, and %zu compiler + %zu execution failure checks: passed\n",compiler*2,execution);
}
