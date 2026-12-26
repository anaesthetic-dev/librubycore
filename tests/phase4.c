/* A third-party extension must be able to build against this header alone. */
#include "ruby_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
#define OK(expr) CHECK((expr)==RB_OK)

static int releases;
static void release(void *ptr) { ++releases; free(ptr); }
static const rb_data_type type={release},other={NULL};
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
static rb_status extension(rb_handle_scope *sc) {
    rb_handle mod,klass;
    OK(rb_define_module(sc,NULL,"Sample",&mod));
    OK(rb_define_class(sc,&mod,"Box",NULL,&klass));
    OK(rb_define_method(sc,klass,"value",read_value,NULL));
    return rb_define_singleton_method(sc,klass,"inc",increment,NULL);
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
    OK(rb_scope_close(&outer)); rb_close(s);
    CHECK(releases==1);
    return 0;
}
