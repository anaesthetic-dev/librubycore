#include <ruby_core.h>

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
        if (rb_scope_close(&scope)!=RB_OK) ok=0;
    }
    rb_close(s);
    return !ok;
}
