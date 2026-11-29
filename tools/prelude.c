/* Host-only, project-owned compiler/serializer. No target layout is inferred. */
#include "../src/rb_internal.h"
#include <stdio.h>

static unsigned char image[RB_IMAGE_LIMIT];
static size_t used=16;
static void die(const char *message) { fprintf(stderr,"prelude: %s\n",message); exit(1); }
static void byte(unsigned n) { if (used==sizeof(image)) die("image limit"); image[used++]=(unsigned char)n; }
static void number(uint32_t n) { do { byte((n & 127u) | (n>127 ? 128u : 0u)); n>>=7; } while (n); }
static void u32(unsigned char *p, uint32_t n) { unsigned i; for (i=0;i<4;++i) { p[i]=(unsigned char)n; n>>=8; } }
static void value(rb_state *s, rb_value v);
static void code(rb_state *s, rb_code *c) {
    uint32_t i;
    if (c->cref || c->handler_count!=c->unwind_reserve) die("unsupported code record");
    number(rb_code_flags(c)); number(c->local_count); number(c->register_count); number(c->word_count);
    number(c->constant_count); number(c->metadata_bytes); number(c->argmap_offset); number(c->handler_count);
    for (i=0;i<c->word_count;++i) number(rb_code_word(c,i));
    for (i=0;i<c->handler_count;++i) {
        rb_handler *h=c->handlers+i; number(h->start_pc); number(h->end_pc); number(h->entry_pc); number(h->next);
        number(h->kind); number(h->transfer_mask); number(h->value_slot); number(h->resume_pc);
    }
    for (i=0;i<c->metadata_bytes;i+=sizeof(rb_site)) {
        rb_site site; memcpy(&site,c->metadata+i,sizeof(site));
        number(site.selector); number(site.args); number(site.argc); number(site.flags);
    }
    for (i=0;i<c->local_count;++i) value(s,c->local_names[i]);
    for (i=0;i<c->constant_count;++i) value(s,c->constants[i]);
}
static void value(rb_state *s, rb_value v) {
    uint64_t bits;
    if (v==RB_NIL) number(I_NIL);
    else if (v==RB_FALSE) number(I_FALSE);
    else if (v==RB_TRUE) number(I_TRUE);
    else if (rb_is_symbol(v)) {
        rb_name *name=(rb_name *)s->symbols[rb_symbol_index(v)].name; uint32_t i;
        number(I_SYMBOL); number(name->length); for (i=0;i<name->length;++i) byte(name->bytes[i]);
    } else if (v==s->core[RB_CORE_STANDARD_ERROR]) number(I_STANDARD_ERROR);
    else if (rb_type(v,RB_T_STRING)) {
        rb_string *str=(rb_string *)rb_header_of(v); number(str->h.flags & RB_OBJ_FROZEN ? I_FROZEN_STRING : I_STRING);
        number(str->length); for(uint32_t i=0;i<str->length;++i) byte(str->bytes[i]);
    }
    else if (rb_float_bits(v,&bits)) {number(I_FLOAT); number((uint32_t)bits); number((uint32_t)(bits>>32));}
    else if (rb_is_fixnum(v) || rb_type(v,RB_T_BIGINT)) {
        int negative; uint64_t n;
        if (rb_is_fixnum(v)) {int64_t x=rb_fixnum_get(v); negative=x<0; n=(uint64_t)(negative ? -x : x);}
        else {rb_bigint *b=(rb_bigint *)rb_header_of(v); if (b->length!=2) die("nonliteral Integer constant");
            negative=b->sign<0; n=b->limbs[0]|((uint64_t)b->limbs[1]<<32);}
        number(I_INTEGER); number((unsigned)negative); number((uint32_t)n); number((uint32_t)(n>>32));
    } else if (rb_type(v,RB_T_CODE)) { number(I_CODE); code(s,(rb_code *)rb_header_of(v)); }
    else die("unsupported constant kind");
}
#include "prelude_fault.h"
static size_t read_source(const char *path,char *source) {
    FILE *input=fopen(path,"rb"); size_t n; if (!input) die("cannot read source");
    n=fread(source,1,RB_IMAGE_LIMIT,input); if (ferror(input) || n==RB_IMAGE_LIMIT || fclose(input)) die("source read/size failure");
    return n;
}
static const char *unit_name(const char *path) {
    const char *name=path; for (;*path;++path) if (*path=='/' || *path=='\\') name=path+1; return name;
}
int main(int argc, char **argv) {
    FILE *output,*old; static char source[RB_IMAGE_LIMIT]; size_t length=0,i; const char *inputs[32]; unsigned count,j;
    rb_state *s; rb_code *compiled,*loaded; rb_handle_scope roots; rb_handle keep;
    rb_value text; rb_status status; uint32_t hash=UINT32_C(2166136261); int a,b,equal=1,test=argc>=4 && !strcmp(argv[argc-1],"--test");
    int check=test || (argc>=4 && !strcmp(argv[argc-1],"--check")),run=argc>=4 && !strcmp(argv[argc-1],"--run-test");
    if (argc<3 || argc-check-run>34) die("usage: prelude source.rb output.c [source.rb ...] [--check|--test|--run-test]");
    count=(unsigned)(argc-check-run-2); inputs[0]=argv[1]; for(j=1;j<count;++j) inputs[j]=argv[j+2];
    for (j=1;j<count;++j) { const char *input=inputs[j]; unsigned k=j;
        while (k && strcmp(unit_name(inputs[k-1]),unit_name(input))>0) {inputs[k]=inputs[k-1];--k;} inputs[k]=input; }
    number(count);
    if (rb_open(NULL,&s)!=RB_OK || rb_scope_open(s,&roots)!=RB_OK) die("bootstrap failure");
    s->flags|=RB_COMPILE_PRELUDE|RB_STRESS;
    for (j=0;j<count;++j) {
    if (j && !strcmp(unit_name(inputs[j-1]),unit_name(inputs[j]))) die("duplicate prelude unit name");
    length=read_source(inputs[j],source);
    text=rb_string_new(s,source,length);
    if (text==RB_UNDEF) die("source allocation");
    const char *file=unit_name(inputs[j]);
    rb_value path=rb_string_new(s,file,strlen(file)); if (path==RB_UNDEF) die("source name allocation");
    status=rb_compile_named(s,text,NULL,path,1,&compiled);
    if (status!=RB_OK) {
        rb_exception *error=(rb_exception *)rb_header_of(s->pending_error);
        rb_string *message=(rb_string *)rb_header_of(error->message);
        fprintf(stderr,"prelude compile: %.*s\n",(int)message->length,message->bytes); return 1;
    }
    if (rb_handle_push(&roots,rb_heap_value(compiled),&keep)!=RB_OK) die("code root");
    code(s,compiled);
    }
    memcpy(image,"RBCP",4); u32(image+4,RB_IMAGE_VERSION); u32(image+8,(uint32_t)used);
    for (i=16;i<used;++i) hash=(hash ^ image[i])*UINT32_C(16777619);
    u32(image+12,hash);
    if (rb_image_load(s,image,used,&loaded)!=RB_OK) die("image validation failure");
    if (run) {
        rb_target home={0,0}; rb_value result;
        if (rb_handle_push(&roots,rb_heap_value(loaded),&keep)!=RB_OK ||
            rb_push_code(s,loaded,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)!=RB_OK ||
            rb_run(s,0,&result)!=RB_OK || result!=rb_fixnum(42)) die("loaded image execution oracle");
    }
    rb_scope_close(&roots); rb_close(s);
    output=tmpfile(); if (!output) die("temporary output");
    fputs("/* Generated by tools/prelude.c from the ordered prelude sources. */\n#include <stddef.h>\nconst unsigned char rb_prelude_image[] = {\n",output);
    for (i=0;i<used;++i) fprintf(output,"%s0x%02x,%s",i%16 ? "" : "    ",image[i],i%16==15 ? "\n" : "");
    fputs("\n};\nconst size_t rb_prelude_image_size = sizeof(rb_prelude_image);\n",output);
    if (ferror(output) || fflush(output)) die("output write");
    rewind(output); old=fopen(argv[2],"rb");
    if (!old) equal=0;
    else { do { a=fgetc(output); b=fgetc(old); if (a!=b) equal=0; } while (a!=EOF && b!=EOF); fclose(old); }
    if (!equal) {
        if (check) die("generated image is stale");
        old=fopen(argv[2],"wb"); if (!old) die("cannot write output");
        rewind(output); while ((a=fgetc(output))!=EOF) if (fputc(a,old)==EOF) die("output write");
        if (fclose(old)) die("output close");
    }
    fclose(output); printf("prelude image: %zu bytes, %s\n",used,check ? "verified" : "generated");
    if (test) {
        for(j=0;j<count;++j) {length=read_source(inputs[j],source); fault_tests(source,length,unit_name(inputs[j]),0);}
        fault_tests(source,length,unit_name(inputs[count-1]),1);
    }
    return 0;
}
