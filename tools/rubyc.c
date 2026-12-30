#include "../src/rb_internal.h"
#include <stdio.h>

static unsigned char image[RB_RBC_LIMIT];
static size_t used=16;
static void die(const char *message) { fprintf(stderr,"rubyc: %s\n",message); exit(1); }
#include "image_writer.h"

int main(int argc,char **argv) {
    static char source[RB_SOURCE_LIMIT+1];
    rb_state *s; rb_handle_scope roots; rb_handle keep;
    rb_value text,file; rb_code *compiled,*checked; rb_status status;
    const char *name,*p; FILE *stream; size_t n,i,offset=SIZE_MAX; uint32_t hash=UINT32_C(2166136261);
    if (argc!=5 || strcmp(argv[1],"compile") || strcmp(argv[3],"-o") ||
        strlen(argv[4])<5 || strcmp(argv[4]+strlen(argv[4])-4,".rbc") || !strcmp(argv[2],argv[4]))
        die("usage: rubyc compile file.rb -o file.rbc");
    stream=fopen(argv[2],"rb");
    if (!stream) die("cannot open input");
    n=fread(source,1,sizeof(source),stream);
    if (ferror(stream) || fclose(stream) || n>RB_SOURCE_LIMIT) die("source read/size failure");
    if (rb_open(NULL,&s)!=RB_OK || rb_scope_open(s,&roots)!=RB_OK) die("bootstrap failure");
    for (name=p=argv[2];*p;++p) if (*p=='/' || *p=='\\') name=p+1;
    text=rb_string_new(s,source,n);
    file=rb_string_new(s,name,strlen(name));
    if (text==RB_UNDEF || file==RB_UNDEF) die("out of memory");
    s->flags|=RB_COMPILE_RBC;
    status=rb_compile_diagnostic(s,text,NULL,file,1,&compiled,&offset);
    if (status!=RB_OK) {
        if (rb_type(s->pending_error,RB_T_EXCEPTION)) {
            rb_value msg=((rb_exception *)rb_header_of(s->pending_error))->message;
            if (rb_type(msg,RB_T_STRING)) {
                rb_string *str=(rb_string *)rb_header_of(msg);
                fprintf(stderr,"%s:",argv[2]);
                if (offset<=n) {
                    size_t line=1,start=0;
                    for (i=0;i<offset;++i) if (source[i]=='\n') { ++line; start=i+1; }
                    fprintf(stderr,"%zu:%zu:",line,offset-start+1);
                }
                fprintf(stderr," %.*s\n",(int)str->length,str->bytes);
            }
        }
        rb_close(s); return 1;
    }
    if (rb_handle_push(&roots,rb_heap_value(compiled),&keep)!=RB_OK) die("code root");
    code(s,compiled);
    memcpy(image,"RBC\0",4); u32(image+4,RB_RBC_VERSION); u32(image+8,(uint32_t)used);
    for (i=16;i<used;++i) hash=(hash^image[i])*UINT32_C(16777619);
    u32(image+12,hash);
    status=rb_rbc_load(s,image,used,argv[4],&checked);
    rb_scope_close(&roots); rb_close(s);
    if (status!=RB_OK) die("program outside the supported .rbc format or resource limit");
    stream=fopen(argv[4],"wb");
    if (!stream) die("cannot open output");
    n=fwrite(image,1,used,stream);
    if (fclose(stream) || n!=used) { remove(argv[4]); die("cannot write output"); }
    return 0;
}
