/* Deny each finalization shrink, including partially sealed object owners. */
#define CP(x) do { if (!(x)) { fprintf(stderr,"capacity:%d: %s\n",__LINE__,#x); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union cp_header { rb_test_alignment alignment; size_t bytes; } cp_header;
typedef struct cp_tracker { size_t bytes,shrinks,deny; int active,noalloc,persistent,failed; } cp_tracker;
static void *cp_allocate(void *context, void *old, size_t before, size_t after) {
    cp_tracker *t=context; cp_header *a=old ? (cp_header *)old-1 : NULL,*b;
    CP(a ? a->bytes==before : before==0);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    CP(!t->noalloc);
    if (t->active && before>after) {
        ++t->shrinks;
        if (t->deny==t->shrinks) { t->failed=1; return NULL; }
    }
    if (t->failed && t->persistent) return NULL;
    b=malloc(sizeof(*b)+after); CP(b); b->bytes=after;
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static void rb_test_capacity(void) {
    static const char source[]=
        "def capacity(a=1,b=2,c=3); begin xs=[a,b,c]; xs.find {|x| x>1}; ensure 0; end; end; capacity";
    size_t total=0,limit=0,denied; unsigned mode,mixed=0;
    CP(rb_code_capacity(0)==0 && rb_code_capacity(8)==8 && rb_code_capacity(9)==16 &&
        rb_code_capacity(UINT32_MAX)==UINT64_C(4294967296));
    for (mode=0;mode<2;++mode) for (denied=0;denied<=limit;++denied) {
        cp_tracker t={0}; rb_config config={cp_allocate,&t,8u*1024u*1024u}; rb_state *s;
        rb_handle_scope scope; rb_handle keep; rb_value text; rb_code *code=NULL; rb_status status; rb_header *h;
        CP(rb_open(&config,&s)==RB_OK && rb_scope_open(s,&scope)==RB_OK);
        text=rb_string_new(s,source,sizeof(source)-1);
        CP(text!=RB_UNDEF && rb_handle_push(&scope,text,&keep)==RB_OK);
        t.active=1; t.deny=denied; t.persistent=(int)mode;
        status=rb_compile_text(s,text,NULL,&code);
        if (!denied) { limit=t.shrinks; CP(limit && status==RB_OK && code); }
        else { CP(t.failed && status==RB_OOM && !code); ++total; }
        for (h=s->gc.objects;h;h=h->alloc_next) if (h->type==RB_T_CODE) {
            unsigned flags=((rb_code *)h)->flags & C_SPARE_MASK;
            if (!denied) CP(!flags);
            else if (flags && flags!=C_SPARE_MASK) ++mixed;
        }
        t.active=t.failed=0; t.deny=0;
        t.noalloc=1; rb_collect(s); rb_collect(s); t.noalloc=0;
        CP(rb_compile_text(s,text,NULL,&code)==RB_OK && code);
        CP(rb_scope_close(&scope)==RB_OK);
        t.noalloc=1; rb_collect(s); rb_collect(s); t.noalloc=0;
        rb_close(s); CP(!t.bytes);
    }
    CP(mixed);
    printf("Compiler capacity: %zu transient/persistent shrink denials, mixed tight/spare owners, allocation-free recovery and complete release passed\n",total);
}
#undef CP
