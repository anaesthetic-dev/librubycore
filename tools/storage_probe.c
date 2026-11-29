/* Representation-independent compiler ownership and large-PC qualification. */
#include "../src/rb_internal.h"
#include <stdio.h>
#include <inttypes.h>
#define SP(x) do { if (!(x)) { fprintf(stderr,"storage:%d: %s\n",__LINE__,#x); exit(1); } } while (0)
#include "test_align.h"
typedef union sp_header { rb_test_alignment align; size_t bytes; } sp_header;
typedef struct sp_tracker {
    rb_state *state;
    size_t bytes,peak,overlap,calls,resizes,copied,code_peak,spare_peak;
    int inspect,noalloc;
} sp_tracker;
static size_t sp_size(void *p) { return p ? ((sp_header *)p-1)->bytes : 0; }
static size_t sp_codes(sp_tracker *t, size_t *spare) {
    rb_header *h; unsigned chain; size_t bytes=0,live=0;
    for (chain=0;chain<2;++chain) for (h=chain ? t->state->gc.unswept : t->state->gc.objects;h;h=h->alloc_next)
        if (h->type==RB_T_CODE) {
            rb_code *c=(rb_code *)h;
            bytes+=sp_size(c->words)+sp_size(c->constants)+sp_size(c->local_names)+sp_size(c->handlers)+sp_size(c->metadata);
#ifdef C_WORD_MASK
            live+=(size_t)c->word_count*rb_code_width(c);
#else
            live+=(size_t)c->word_count*4;
#endif
            live+=(size_t)c->constant_count*8+(size_t)c->local_count*8+(size_t)c->handler_count*sizeof(rb_handler)+c->metadata_bytes;
        }
    SP(bytes>=live); *spare=bytes-live;
    if (bytes>t->code_peak) t->code_peak=bytes;
    if (*spare>t->spare_peak) t->spare_peak=*spare;
    return bytes;
}
static void *sp_allocate(void *context, void *old, size_t before, size_t after) {
    sp_tracker *t=context; sp_header *p=NULL; size_t spare;
    SP(sp_size(old)==before && t->bytes>=before);
    if (after) {
        SP(!t->noalloc); ++t->calls;
        if (t->inspect) (void)sp_codes(t,&spare);
        p=malloc(sizeof(*p)+after); SP(p); p->bytes=after;
        if (t->bytes+after>t->overlap) t->overlap=t->bytes+after;
        if (old) { ++t->resizes; t->copied+=before<after ? before : after; memcpy(p+1,old,before<after ? before : after); }
    }
    if (old) { memset(old,0xa5,before); free((sp_header *)old-1); }
    t->bytes=t->bytes-before+after;
    if (t->bytes>t->peak) t->peak=t->bytes;
    return p ? p+1 : NULL;
}
static rb_state *sp_open(sp_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={sp_allocate,t,32u*1024u*1024u};
    SP(rb_open(&config,&s)==RB_OK && rb_scope_open(s,scope)==RB_OK); t->state=s; return s;
}
static void sp_collect(sp_tracker *t) { t->noalloc=1; rb_collect(t->state); rb_collect(t->state); t->noalloc=0; }
static void sp_close(sp_tracker *t, rb_handle_scope *scope) {
    t->inspect=0; SP(rb_scope_close(scope)==RB_OK); sp_collect(t); rb_close(t->state); SP(!t->bytes);
}
static rb_handle sp_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle out; rb_status status=rb_eval(scope,source,strlen(source),binding,&out);
    if (status!=RB_OK) {
        rb_value v; SP(rb_handle_get(scope,out,&v)==RB_OK);
        if (rb_type(v,RB_T_EXCEPTION)) {
            rb_value m=((rb_exception *)rb_header_of(v))->message;
            if (rb_type(m,RB_T_STRING)) { rb_string *s=(rb_string *)rb_header_of(m); fprintf(stderr,"%.*s\n",(int)s->length,s->bytes); }
        }
    }
    SP(status==RB_OK); return out;
}
static void sp_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    int64_t result; SP(rb_get_integer(scope,sp_eval(scope,source,binding),&result)==RB_OK && result==expected);
}
static unsigned sp_width(rb_code *c) {
#ifdef C_WORD_MASK
    return rb_code_width(c);
#else
    (void)c; return 4;
#endif
}
static uint32_t sp_word(rb_code *c, uint32_t i) {
#ifdef C_WORD_MASK
    return rb_code_word(c,i);
#else
    return c->words[i];
#endif
}
static char *sp_source(unsigned n, int keyword) {
    size_t capacity=(size_t)n*2+1024,used; unsigned i; char *text=malloc(capacity); SP(text);
    used=(size_t)snprintf(text,capacity,"def wide(a%s(if true; ",keyword ? ": " : "=");
    for (i=0;i<n;++i) { text[used++]='0'; text[used++]=';'; }
    SP(snprintf(text+used,capacity-used,
        "Fiber.yield(7); 1; else; 9; end)); begin; Fiber.yield(binding); return a+41; ensure; Fiber.yield(99); end; end; "
        "f=Fiber.new {wide}; binding")>0);
    return text;
}
static void sp_wide(void) {
    static const unsigned sizes[]={8,128,17000}; unsigned size,keyword;
    for (size=0;size<3;++size) for (keyword=0;keyword<2;++keyword) {
        sp_tracker t={0}; rb_handle_scope scope; rb_state *s=sp_open(&t,&scope);
        char *source=sp_source(sizes[size],(int)keyword); rb_handle binding=sp_eval(&scope,source,NULL),inner,supplied;
        rb_method *m=rb_lookup(rb_class_of(s,s->core[RB_CORE_TOP_SELF]),rb_intern(s,"wide",4));
        rb_code *c; uint32_t pc,max_target=0,defaults=0; unsigned wanted;
        SP(m && m->code); c=m->code;
        for (pc=0;pc<c->word_count;pc+=4) if (sp_word(c,pc)==(unsigned)(keyword ? OP_KEY_DEFAULT : OP_DEFAULT)) {
            ++defaults; max_target=sp_word(c,pc+2);
        }
        SP(defaults==1 && c->handler_count && max_target<c->word_count);
        wanted=max_target<=255 ? 1 : max_target<=65535 ? 2 : 4;
#ifdef RB_CODE_MIN_WIDTH
        if (wanted<RB_CODE_MIN_WIDTH) wanted=RB_CODE_MIN_WIDTH;
        SP(sp_width(c)==wanted);
#else
        (void)wanted;
#endif
        sp_number(&scope,"f.resume",&binding,7); sp_collect(&t);
        inner=sp_eval(&scope,"f.resume",&binding); sp_collect(&t);
        sp_number(&scope,"a=2",&inner,2);
        supplied=sp_eval(&scope,keyword ? "g=Fiber.new {wide(a: 2)}; g.resume" : "g=Fiber.new {wide(2)}; g.resume",&binding);
        sp_number(&scope,"a",&supplied,2); sp_collect(&t);
        /* Replace the public method while its old descriptor/code is suspended. */
        sp_number(&scope,"def wide(); 0; end; wide",NULL,0); sp_collect(&t);
        sp_number(&scope,"f.resume",&binding,99); sp_collect(&t);
        sp_number(&scope,"f.resume",&binding,43);
        sp_number(&scope,"g.resume",&binding,99); sp_collect(&t);
        sp_number(&scope,"g.resume",&binding,43);
        sp_number(&scope,"a",&inner,2);
        printf("wide keyword=%u padding=%u width=%u words=%u default_target=%u handlers=%u retained_resume=passed\n",
            keyword,sizes[size],sp_width(c),c->word_count,max_target,c->handler_count);
        free(source); sp_close(&t,&scope);
    }
}
static void sp_u32(unsigned char *p, uint32_t n) {
    unsigned i; for (i=0;i<4;++i) { p[i]=(unsigned char)n; n>>=8; }
}
static void sp_image(void) {
    /* Logical image numbers never include private storage/ownership flags. */
    static const uint32_t flags[]={0,1u<<23,1u<<24,3u<<23,1u<<25,1u<<26,1u<<27,1u<<28,1u<<29};
    sp_tracker t={0}; rb_handle_scope scope,roots; rb_state *s=sp_open(&t,&scope);
    unsigned mode,valid=0,invalid=0;
    for (mode=0;mode<14;++mode) {
        unsigned char image[128]; size_t used=16,i; uint32_t hash=UINT32_C(2166136261);
        uint32_t slot=mode==0 ? 0 : 300;
        uint32_t words[]={1,0,0,slot+1,8,1,0,0,0,OP_CONST,slot,0,0,OP_FINISH,slot,0,0,I_TRUE};
        rb_code *code=NULL; rb_handle keep; rb_value result; rb_target home={0,0}; rb_status status;
        if (mode>=2 && mode<10) words[1]=flags[mode-1];
        if (mode>=10) words[9+mode-10]=UINT32_MAX;
        for (i=0;i<sizeof(words)/sizeof(*words);++i) {
            uint32_t n=words[i]; do { SP(used<sizeof(image)); image[used++]=(unsigned char)((n & 127u)|(n>127 ? 128u : 0u)); n>>=7; } while (n);
        }
        memcpy(image,"RBCP",4); sp_u32(image+4,RB_IMAGE_VERSION); sp_u32(image+8,(uint32_t)used);
        for (i=16;i<used;++i) hash=(hash ^ image[i])*UINT32_C(16777619);
        sp_u32(image+12,hash); SP(rb_scope_open(s,&roots)==RB_OK);
        status=rb_image_load(s,image,used,&code);
        if (mode<2) {
            SP(status==RB_OK && code && rb_handle_push(&roots,rb_heap_value(code),&keep)==RB_OK);
            sp_collect(&t);
            SP(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
            SP(rb_run(s,0,&result)==RB_OK && result==RB_TRUE); rb_request_clear(s); ++valid;
        } else { SP(status==RB_EXCEPTION && !code); ++invalid; }
        SP(rb_scope_close(&roots)==RB_OK); rb_root_store(s,&s->pending_error,RB_NIL); sp_collect(&t);
    }
    printf("storage_image valid=%u rejected_internal_flags_or_full32_operands=%u recovery=passed\n",valid,invalid);
    sp_close(&t,&scope);
}
static void sp_compiler(void) {
    unsigned kind,i;
    for (kind=0;kind<3;++kind) {
        sp_tracker t={0}; rb_handle_scope scope,roots; rb_state *s=sp_open(&t,&scope); rb_handle keep;
        char *source=malloc(131072); size_t used=0,baseline,spare,owned,calls,resizes,copied,retained,capacity;
        rb_code *code=NULL; rb_value text; rb_status status;
        SP(source);
        for (i=0;i<(kind==1 ? 300u : 4096u);++i) {
            int n=kind==1 ? snprintf(source+used,131072-used,"local%u=%u;",i,i) :
                snprintf(source+used,131072-used,":symbol%u;",i);
            SP(n>0 && (size_t)n<131072-used); used+=(size_t)n;
        }
        if (kind==2) { memcpy(source+used,"def broken(",11); used+=11; }
        sp_collect(&t); baseline=t.bytes;
        SP(rb_scope_open(s,&roots)==RB_OK);
        text=rb_string_new(s,source,used); SP(text!=RB_UNDEF);
        t.peak=t.overlap=t.bytes; calls=t.calls; resizes=t.resizes; copied=t.copied;
        t.code_peak=t.spare_peak=0; t.inspect=1;
        status=rb_compile_text(s,text,NULL,&code); owned=sp_codes(&t,&spare); t.inspect=0;
        SP(status==(kind==2 ? RB_EXCEPTION : RB_OK));
        if (code) SP(rb_handle_push(&roots,rb_heap_value(code),&keep)==RB_OK);
        printf("compiler case=%s baseline=%zu peak=%zu resize_overlap=%zu calls=%zu resizes=%zu copied=%zu "
            "owned_capacity_boundary_peak=%zu spare_boundary_peak=%zu end_owned=%zu end_spare=%zu",
            kind==0 ? "symbols4096" : kind==1 ? "locals300" : "invalid4096",baseline,t.peak,t.overlap,
            t.calls-calls,t.resizes-resizes,t.copied-copied,t.code_peak,t.spare_peak,owned,spare);
        sp_collect(&t); retained=t.bytes;
        SP(rb_scope_close(&roots)==RB_OK); rb_root_store(s,&s->pending_error,RB_NIL); sp_collect(&t);
        capacity=(size_t)s->symbol_capacity*sizeof(*s->symbols);
        printf(" held=%zu released=%zu symbol_capacity=%u symbol_index_bytes=%zu\n",retained,t.bytes,s->symbol_capacity,capacity);
        free(source); sp_close(&t,&scope);
    }
}
int main(void) {
    puts("storage_boundary=moving_poison_allocator payload_only native_stack_tool_source_headers_excluded spare_sampled_at_positive_allocation_entry_and_compile_return");
    sp_wide(); sp_image(); sp_compiler(); puts("storage_checks=passed complete_release=1"); return 0;
}
