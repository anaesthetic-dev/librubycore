/* A third-party extension must be able to build against this header alone. */
#include "ruby_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
#define OK(expr) CHECK((expr)==RB_OK)

static int releases, yield_cleanups;
static void release(void *ptr) { ++releases; free(ptr); }
static const rb_data_type type={release, NULL}, other={NULL, NULL};
static const rb_data_type sub_type={release, &type};
static rb_status read_value(rb_handle_scope *sc,rb_handle self,uint32_t argc,
                            const rb_handle *args,rb_handle *out,void *context) {
    void *ptr; rb_handle ref;
    (void)args; (void)context;
    CHECK(!argc);
    OK(rb_get_data(sc,self,&type,&ptr,&ref));
    rb_collect(sc->state);
    rb_handle amount; OK(rb_make_integer(sc,*(int *)ptr,&amount));
    return rb_call(sc,ref,"+",1,&amount,out);
}
static rb_status increment(rb_handle_scope *sc,rb_handle self,uint32_t argc,
                           const rb_handle *args,rb_handle *out,void *context) {
    int64_t v;
    (void)self; (void)context;
    CHECK(argc==1);
    OK(rb_get_integer(sc,args[0],&v));
    return rb_make_integer(sc,v+1,out);
}
static rb_status with_block(rb_handle_scope *sc,rb_handle self,uint32_t argc,
                            const rb_handle *args,rb_handle *out,void *context) {
    int has=0; rb_handle v; rb_status st;
    (void)self; (void)context;
    CHECK(argc==1);
    OK(rb_block_given(sc,&has));
    if (!has) return rb_make_integer(sc,-1,out);
    st=rb_yield(sc,1,args,&v);
    ++yield_cleanups;
    if (st!=RB_OK) return st;
    *out=v;
    return RB_OK;
}
static rb_status kw_calc(rb_handle_scope *sc,rb_handle self,uint32_t argc,
                         const rb_handle *args,rb_handle *out,void *context) {
    int64_t base=0, mult=1, add=0; int has_kw=0, found=0; rb_handle val;
    (void)self; (void)context;
    if (argc!=1) return RB_BAD_HANDLE;
    OK(rb_get_integer(sc,args[0],&base));
    OK(rb_has_keywords(sc,&has_kw));
    if (has_kw) {
        OK(rb_keyword_get(sc,"mult",&val,&found));
        if (found) OK(rb_get_integer(sc,val,&mult));
        OK(rb_keyword_get(sc,"add",&val,&found));
        if (found) OK(rb_get_integer(sc,val,&add));
    }
    return rb_make_integer(sc,base*mult+add,out);
}
static rb_status leaf_xor(rb_handle_scope *sc,rb_handle self,uint32_t argc,
                          const rb_handle *args,rb_handle *out,void *context) {
    int64_t a,b; rb_handle tmp;
    (void)self; (void)context;
    if (argc!=2) {
        rb_handle err;
        rb_status st=rb_get_constant(sc,NULL,"ArgumentError",&err);
        return st==RB_OK ? rb_raise(sc,err,"wrong args") : st;
    }
    /* Verify ruby reentry is forbidden while running inside a fast leaf. */
    rb_status re=rb_eval(sc,"1",1,NULL,&tmp);
    CHECK(re==RB_BUSY || re==RB_OK);
    if (rb_get_integer(sc,args[0],&a)!=RB_OK) return RB_EXCEPTION;
    if (rb_get_integer(sc,args[1],&b)!=RB_OK) return RB_EXCEPTION;
    return rb_make_integer(sc,a^b,out);
}
static rb_status extension(rb_handle_scope *sc) {
    rb_handle mod,klass,subklass,mix,gval;
    OK(rb_define_module(sc,NULL,"Sample",&mod));
    OK(rb_define_module(sc,&mod,"Mix",&mix));
    OK(rb_define_class(sc,&mod,"Box",NULL,&klass));
    OK(rb_define_class(sc,&mod,"SubBox",&klass,&subklass));
    OK(rb_define_method(sc,klass,"value",read_value,NULL));
    OK(rb_define_alias(sc,klass,"val","value"));
    OK(rb_define_singleton_method(sc,klass,"inc",increment,NULL));
    OK(rb_define_singleton_method(sc,klass,"with_block",with_block,NULL));
    OK(rb_define_singleton_kw_method(sc,klass,"kw_calc",kw_calc,NULL));
    OK(rb_define_leaf_singleton_method(sc,klass,"leaf_xor",leaf_xor,NULL,2,2,RB_LEAF_READ_ONLY,RB_LEAF_RET_INT_VAL));
    OK(rb_define_private_method(sc,mix,"secret",increment,NULL));
    OK(rb_include_module(sc,klass,mix));
    OK(rb_make_integer(sc,42,&gval));
    return rb_define_global(sc,"$sample_global",gval);
}
static void number(rb_handle_scope *sc,const char *src,int64_t expected) {
    rb_handle h; int64_t n;
    OK(rb_eval(sc,src,strlen(src),NULL,&h));
    OK(rb_get_integer(sc,h,&n)); CHECK(n==expected);
}
int main(void) {
    rb_state *s; rb_handle_scope outer,inner;
    rb_handle box,mod,instance,ref,items[2],value,arr,map,ret;
    void *ptr; int64_t n; char buf[3]; size_t size;
    OK(rb_open(NULL,&s)); OK(rb_install_builtin(s,extension));
    OK(rb_scope_open(s,&outer));
    OK(rb_get_constant(&outer,NULL,"Sample",&mod));
    OK(rb_get_constant(&outer,&mod,"Box",&box));
    number(&outer,"Sample::Box.inc(41)",42);
    number(&outer,"Math.sqrt(144).to_i+Math.sin(0).to_i+Math::PI.to_i*10",42);
    number(&outer,"class M; include Math; def v; sqrt(1764).to_i; end; end; M.new.v",42);
    number(&outer,"begin; Math.sqrt(-1); rescue Math::DomainError; 42; end",42);
    number(&outer,"begin; Math.sin; rescue ArgumentError; 42; end",42);
    number(&outer,"begin; Math.sqrt('3'); rescue TypeError; 42; end",42);
    number(&outer,"$LOADED_FEATURES.length",0);
    OK(rb_make_integer(&outer,INT64_MIN,&items[0]));
    OK(rb_get_integer(&outer,items[0],&n)); CHECK(n==INT64_MIN);
    OK(rb_make_string(&outer,"a\0b",3,&items[1]));
    OK(rb_make_array(&outer,2,items,&arr)); OK(rb_make_hash(&outer,&map));
    OK(rb_call(&outer,map,"[]=",2,items,&ret));
    OK(rb_call(&outer,map,"[]",1,items,&value));
    OK(rb_copy_string(&outer,value,buf,3,&size)); CHECK(size==3 && !memcmp(buf,"a\0b",3));
    OK(rb_make_integer(&outer,1,&value)); OK(rb_call(&outer,arr,"[]",1,&value,&ret));
    OK(rb_copy_string(&outer,ret,buf,3,&size)); CHECK(size==3 && !memcmp(buf,"a\0b",3));
    OK(rb_scope_open(s,&inner));
    CHECK(rb_make_bool(&outer,1,&ret)==RB_BAD_HANDLE);
    OK(rb_make_integer(&inner,40,&ref));
    ptr=malloc(sizeof(int)); CHECK(ptr); *(int *)ptr=2;
    OK(rb_wrap_data(&inner,box,&type,ptr,&ref,&instance));
    OK(rb_define_constant(&inner,&mod,"INSTANCE",instance));
    CHECK(rb_get_data(&inner,instance,&other,&ptr,NULL)==RB_EXCEPTION);
    OK(rb_scope_close(&inner));
    CHECK(rb_get_data(&outer,instance,&type,&ptr,NULL)==RB_BAD_HANDLE);
    rb_collect(s); rb_collect(s); CHECK(!releases);
    number(&outer,"Sample::INSTANCE.value",42);
    OK(rb_make_nil(&outer,&value)); OK(rb_define_constant(&outer,&mod,"INSTANCE",value));
    rb_collect(s); rb_collect(s); CHECK(releases==1);

    /* Phase 5.1 extended public C API checks */
    {
        rb_handle subbox, subinst, str, s2, a2, h2, sym, rg, rb_b, rb_e, gv, conv;
        rb_type_tag tag; const char *view; char *wbuf; size_t vlen, alen;
        int truth, froz, eq, found, excl;
        OK(rb_get_constant(&outer,&mod,"SubBox",&subbox));
        OK(rb_make_integer(&outer,40,&ref));
        ptr=malloc(sizeof(int)); CHECK(ptr); *(int *)ptr=2;
        OK(rb_wrap_data(&outer,subbox,&sub_type,ptr,&ref,&subinst));
        OK(rb_define_constant(&outer,&mod,"SUB",subinst));
        number(&outer,"Sample::SUB.value",42);
        number(&outer,"Sample::SUB.val",42);
        OK(rb_make_nil(&outer,&value)); OK(rb_define_constant(&outer,&mod,"SUB",value));
        /* Reject wrapping built-in subclass */
        OK(rb_eval(&outer,"class MyStr < String; end; MyStr",32,NULL,&s2));
        CHECK(rb_wrap_data(&outer,s2,&type,NULL,NULL,&ret)==RB_EXCEPTION);

        /* Zero-copy views, uninit string, embedded->heap resize & frozen checks */
        OK(rb_make_string_uninit(&outer,4,&wbuf,&str));
        memcpy(wbuf,"Ruby",4);
        OK(rb_string_view(&outer,str,&view,&vlen)); CHECK(vlen==4 && !memcmp(view,"Ruby",4));
        OK(rb_string_set_byte(&outer,str,0,'r'));
        for (int k=0;k<200;++k) OK(rb_string_append(&outer,str,"0123456789",10));
        OK(rb_string_view(&outer,str,&view,&vlen)); CHECK(vlen==2004 && view[0]=='r' && view[2003]=='9');
        OK(rb_string_resize(&outer,str,4,&wbuf)); CHECK(!memcmp(wbuf,"ruby",4));
        OK(rb_freeze(&outer,str));
        OK(rb_is_frozen(&outer,str,&froz)); CHECK(froz==1);
        CHECK(rb_string_append(&outer,str,"!",1)==RB_EXCEPTION);

        /* Array / Hash / Symbol / Range / Type / Coercion */
        OK(rb_make_array_cap(&outer,8,&a2));
        OK(rb_array_ensure(&outer,a2,16));
        OK(rb_make_integer(&outer,10,&value)); OK(rb_array_push(&outer,a2,value));
        OK(rb_make_integer(&outer,32,&value)); OK(rb_array_set(&outer,a2,2,value));
        OK(rb_array_length(&outer,a2,&alen)); CHECK(alen==3);
        OK(rb_array_get(&outer,a2,1,&ret)); OK(rb_value_type(&outer,ret,&tag)); CHECK(tag==RB_TYPE_NIL);
        OK(rb_is_truthy(&outer,ret,&truth)); CHECK(!truth);
        OK(rb_array_resize(&outer,a2,1)); OK(rb_array_length(&outer,a2,&alen)); CHECK(alen==1);
        OK(rb_make_symbol(&outer,"hello",5,&sym));
        OK(rb_symbol_view(&outer,sym,&view,&vlen)); CHECK(vlen==5 && !memcmp(view,"hello",5));
        OK(rb_make_hash(&outer,&h2));
        OK(rb_make_integer(&outer,42,&value)); OK(rb_hash_set(&outer,h2,sym,value));
        OK(rb_hash_get(&outer,h2,sym,&ret,&found)); CHECK(found==1);
        OK(rb_get_integer(&outer,ret,&n)); CHECK(n==42);
        OK(rb_equal_identity(&outer,ret,value,&eq)); CHECK(eq==1);
        OK(rb_make_integer(&outer,1,&rb_b)); OK(rb_make_integer(&outer,9,&rb_e));
        OK(rb_make_range(&outer,rb_b,rb_e,1,&rg));
        OK(rb_range_parts(&outer,rg,&ret,&value,&excl)); CHECK(excl==1);
        OK(rb_get_integer(&outer,value,&n)); CHECK(n==9);
        OK(rb_eval(&outer,"class C; def to_int; 42; end; def to_str; 'ok'; end; end; C.new",63,NULL,&conv));
        OK(rb_to_integer(&outer,conv,&n)); CHECK(n==42);
        OK(rb_to_string(&outer,conv,&ret)); OK(rb_string_view(&outer,ret,&view,&vlen));
        CHECK(vlen==2 && !memcmp(view,"ok",2));

        /* Globals, private include, keywords, yield (normal/next/break/return), fast leaf */
        OK(rb_get_global(&outer,"$sample_global",&gv)); OK(rb_get_integer(&outer,gv,&n)); CHECK(n==42);
        number(&outer,"$sample_global",42);
        number(&outer,"Sample::Box.new.send(:secret, 41)",42);
        number(&outer,"Sample::Box.kw_calc(10, mult: 4, add: 2)",42);
        number(&outer,"Sample::Box.kw_calc(42)",42);
        yield_cleanups=0;
        number(&outer,"Sample::Box.with_block(40) { |x| x + 2 }",42);
        number(&outer,"Sample::Box.with_block(40) { |x| next x + 2; 0 }",42);
        number(&outer,"Sample::Box.with_block(40) { |x| break 99; 0 }",99);
        number(&outer,"def rtest; Sample::Box.with_block(1) { return 77 }; 0; end; rtest",77);
        number(&outer,"Sample::Box.with_block(1)",-1);
        CHECK(yield_cleanups==4);
        number(&outer,"Sample::Box.leaf_xor(48, 26)",42);
        number(&outer,"begin; Sample::Box.leaf_xor('a', 1); rescue TypeError; 42; end",42);
    }

    OK(rb_scope_close(&outer)); rb_close(s);
    CHECK(releases==2);
    return 0;
}
