/* Host compiler fault qualification; enabled by --test. */
#include "test_align.h"
typedef union fault_header { rb_test_alignment align; size_t bytes; } fault_header;
typedef struct fault_tracker { size_t bytes,calls,deny; int transient; } fault_tracker;
static void *fault_alloc(void *context, void *old, size_t before, size_t after) {
    fault_tracker *t=context; fault_header *a=old ? (fault_header *)old-1 : NULL,*b;
    if (a ? a->bytes!=before : before!=0) die("allocator accounting");
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    ++t->calls;
    if (t->deny && t->calls>=t->deny) { if (t->transient) t->deny=0; return NULL; }
    b=malloc(sizeof(*b)+after); if (!b) die("host allocator"); b->bytes=after;
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static void fault_tests(const char *source,size_t length,const char *filename,unsigned phase) {
    size_t total=0; unsigned transient;
    for (transient=0;transient<2;++transient) {
        size_t calls=0,i;
        for (i=0;i<=calls;++i) {
            fault_tracker t={0}; rb_config config={fault_alloc,&t,8u*1024u*1024u}; rb_state *s;
            rb_handle_scope scope; rb_handle keep; rb_code *c; rb_value text,path; rb_status status; size_t before;
            if (rb_open(&config,&s)!=RB_OK || rb_scope_open(s,&scope)!=RB_OK) die("fault bootstrap");
            s->flags|=RB_COMPILE_PRELUDE|RB_STRESS;
            text=rb_string_new(s,source,length);
            if (text==RB_UNDEF || rb_handle_push(&scope,text,&keep)!=RB_OK) die("fault source");
            path=rb_string_new(s,filename,strlen(filename)); if (path==RB_UNDEF || rb_handle_push(&scope,path,&keep)!=RB_OK) die("fault filename");
            rb_collect(s); before=t.calls;
            if (i) { t.deny=t.calls+i; t.transient=(int)transient; }
            status=phase ? rb_image_load(s,image,used,&c) : rb_compile_named(s,text,NULL,path,1,&c);
            if (!i) calls=t.calls-before;
            if (status!=RB_OK && status!=RB_OOM) die("fault status");
            if (status!=RB_OK && c) die("failed code published");
            t.deny=0; rb_collect(s); rb_collect(s);
            status=phase ? rb_image_load(s,image,used,&c) : rb_compile_named(s,text,NULL,path,1,&c);
            if (status!=RB_OK || !c) die("compiler/image recovery");
            if (rb_scope_close(&scope)!=RB_OK) die("fault scope");
            rb_close(s); if (t.bytes) die("fault leak");
            if (i) ++total;
        }
    }
    printf("prelude host compiler/image: %zu transient/persistent failure points passed\n",total);
}
