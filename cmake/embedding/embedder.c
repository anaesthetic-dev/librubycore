#include <ruby_core.h>
#include <string.h>

/* The application receives only the public include path and library. */
int main(void) {
    rb_state *s;
    rb_handle_scope scope;
    rb_handle answer;
    int64_t value;
    int ok=0;
    const char program[]="n=40; [1,2].find {|x| x==2} + n";
    if (rb_open(NULL,&s)!=RB_OK) return 1;
    if (rb_scope_open(s,&scope)==RB_OK) {
        ok=rb_eval(&scope,program,sizeof(program)-1,NULL,&answer)==RB_OK &&
           rb_get_integer(&scope,answer,&value)==RB_OK && value==42;
        if (ok) {
            const char fails[]="\nraise 'from host'",expected[]="embedded.rb:-2:in '<main>'";
            char bytes[sizeof(expected)]; size_t count; rb_handle index;
            ok=rb_eval_named(&scope,fails,sizeof(fails)-1,"embedded.rb",-3,NULL,&answer)==RB_EXCEPTION;
            rb_collect(s);
            ok=ok && rb_call(&scope,answer,"backtrace",0,NULL,&answer)==RB_OK &&
               rb_eval(&scope,"0",1,NULL,&index)==RB_OK && rb_call(&scope,answer,"[]",1,&index,&answer)==RB_OK &&
               rb_copy_string(&scope,answer,bytes,sizeof(bytes),&count)==RB_OK &&
               count==sizeof(expected)-1 && !memcmp(bytes,expected,count);
        }
        if (rb_scope_close(&scope)!=RB_OK) ok=0;
    }
    rb_close(s);
    return !ok;
}
