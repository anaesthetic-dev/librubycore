#include "../src/rb_internal.h"
#include <stdio.h>

/* Ruby 3.4.1 syntax/literals_rdoc.html and syntax/assignment_rdoc.html.
 * These are hand-authored expectations, not reference-interpreter runs. */
#define HF(c) do { if (!(c)) { fprintf(stderr,"%s:%d: Hash frontend: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
typedef struct hf_tracker { size_t calls,deny,bytes; int persistent; } hf_tracker;
static void *hf_alloc(void *context, void *old, size_t before, size_t after) {
    hf_tracker *t=context; void *p;
    if (!after) { t->bytes-=before; free(old); return NULL; }
    ++t->calls; if (t->deny && (t->calls==t->deny || (t->persistent && t->calls>t->deny))) return NULL;
    p=malloc(after); HF(p); if (old) { memcpy(p,old,before<after ? before : after); memset(old,0xa5,before); free(old); }
    t->bytes=t->bytes-before+after; return p;
}
static rb_state *hf_open(hf_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={hf_alloc,t,32u*1024u*1024u};
    HF(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; HF(rb_scope_open(s,scope)==RB_OK); return s;
}
static void hf_close(hf_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; HF(s->gc.allocated_bytes==t->bytes);
    HF(!s->current->frame_count && !s->current->cont_count && !s->current->value_count);
    HF(rb_scope_close(scope)==RB_OK); rb_close(s); HF(!t->bytes);
}
static void hf_true(rb_handle_scope *scope, const char *source) {
    rb_handle out; rb_value value; rb_status status=rb_eval(scope,source,strlen(source),NULL,&out);
    if (status!=RB_OK) fprintf(stderr,"Hash frontend status %u: %s\n",(unsigned)status,source);
    HF(status==RB_OK); HF(rb_handle_get(scope,out,&value)==RB_OK);
    if (value!=RB_TRUE) fprintf(stderr,"Hash frontend false: %s\n",source);
    HF(value==RB_TRUE);
}
static void hf_semantics(void) {
    hf_tracker t={0}; rb_handle_scope scope; rb_state *s=hf_open(&t,&scope); size_t i;
    static const char *const cases[]={
        "{}.empty?",
        "h={:a=>1, 'b'=>2, :a=>3}; [h[:a],h['b'],h.keys,h.values]==[3,2,[:a,'b'],[3,2]]",
        "h={\n:a=>\n1,\n:b=>2,\n}; h[:b]==2",
        "h={:a=>{:b=>42}}; h[:a][:b]==42",
        "a=[]; f=proc {|x| a<<x; x}; h={f.call(1)=>f.call(2),f.call(3)=>f.call(4)}; a==[1,2,3,4]",
        ("h={}; n=0; recv=proc {n=n+1; h}; key=proc {n=n+10; :k}; rhs=proc {n=n+100; 42}; "
          "v=recv.call[key.call]=rhs.call; [v,n,h[:k]]==[42,111,42]"),
        "class HFSetter; def []=(i,j,v); 99; end; end; o=HFSetter.new; (o[1,2]=42)==42 && o.[]=(1,2,42)==99",
        "h={}; v=true && h[:k]=40+2; v==42 && h[:k]==42",
        "h={}; false && h[:unused]=missing; h.empty?",
        "h={}; a=h[:a]=h[:b]=42; a==42 && h.values==[42,42]",
        "h={}; b=binding; b.eval('h[:answer]=42'); h[:answer]==42",
        "h=if true; {:a=>42}; else; {}; end; h[:a]==42"
    };
    static const char *const invalid[]={"{1}","{1=>}","{=>2}","{1=>2,,}","{1=>2;}",
        "h={}; h[1]=", "h={}; 1+h[1]=2", "class HFBad; def [=(x); end; end", "{**}"};
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { hf_true(&scope,cases[i]); rb_collect(s); }
    for (i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
        rb_handle out; rb_value value;
        HF(rb_eval(&scope,invalid[i],strlen(invalid[i]),NULL,&out)==RB_EXCEPTION);
        HF(rb_handle_get(&scope,out,&value)==RB_OK);
        HF(rb_header_of(value)->klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYNTAX_ERROR]));
        rb_collect(s);
    }
    hf_true(&scope,"class Hash; def []=(k,v); raise('must bypass'); end; def initialize(); raise('must bypass'); end; end; "
        "h={:answer=>42}; h[:answer]==42");
    hf_close(&t,&scope);
}
static size_t hf_compile(size_t fail, int persistent) {
    const char *source="h={:a=>1, 'b'=>2}; value=h[:a]=begin; h['b']+40; rescue; 0; end; [h,value]";
    hf_tracker t={0}; rb_handle_scope scope; rb_state *s=hf_open(&t,&scope);
    rb_handle text; rb_code *code; size_t start,roots; rb_status status;
    HF(rb_handle_push(&scope,rb_string_new(s,source,strlen(source)),&text)==RB_OK);
    start=t.calls; roots=s->root_count; t.persistent=persistent; if (fail) t.deny=start+fail;
    status=rb_compile_text(s,s->roots[text.index].value,NULL,&code);
    HF(status==(fail ? RB_OOM : RB_OK)); HF(fail ? code==NULL : code!=NULL);
    HF(s->root_count==roots && s->scope_token==scope.token); start=t.calls-start;
    rb_collect(s); t.deny=0; hf_true(&scope,"{:recovered=>42}[:recovered]==42");
    hf_close(&t,&scope); return start;
}
void rb_test_hash_frontend(void) {
    size_t count,i; hf_semantics(); count=hf_compile(0,0);
    for (i=1;i<=count;++i) { (void)hf_compile(i,0); (void)hf_compile(i,1); }
    printf("Hash literals/index assignment, evaluation order, private insertion, and %zu compiler failure checks: passed\n",count*2);
}
