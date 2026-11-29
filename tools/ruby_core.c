#include "../include/ruby_core.h"
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <stdlib.h>

static char *read_source(const char *path, size_t *length) {
    FILE *file=fopen(path,"rb");
    char *data=NULL;
    size_t used=0, capacity=0;
    const size_t limit=8u*1024u*1024u;
    if (!file) { perror(path); return NULL; }
    for (;;) {
        size_t count;
        if (used==capacity) {
            size_t next=capacity ? capacity*2 : 4096;
            char *grown;
            if (capacity==limit) {
                int extra=fgetc(file);
                if (extra==EOF && !ferror(file)) break;
                fputs("source exceeds the 8 MiB limit or could not be read\n",stderr);
                free(data); fclose(file); return NULL;
            }
            grown=realloc(data,next);
            if (!grown) { fputs("could not allocate source buffer\n",stderr); free(data); fclose(file); return NULL; }
            data=grown; capacity=next;
        }
        count=fread(data+used,1,capacity-used,file); used+=count;
        if (!count) {
            if (ferror(file)) { perror(path); free(data); fclose(file); return NULL; }
            break;
        }
    }
    if (fclose(file)!=0) { perror(path); free(data); return NULL; }
    *length=used; return data;
}

static int print_string(rb_handle_scope *scope, rb_handle value, FILE *stream) {
    char small[512], *buffer=small;
    size_t length=0;
    rb_status status=rb_copy_string(scope,value,small,sizeof(small),&length);
    if (status==RB_LIMIT && length>sizeof(small)) {
        buffer=malloc(length);
        if (!buffer) return -1;
        status=rb_copy_string(scope,value,buffer,length,&length);
    }
    if (status==RB_OK && (fwrite(buffer,1,length,stream)!=length || fputc('\n',stream)==EOF)) status=RB_LIMIT;
    if (buffer!=small) free(buffer);
    return status==RB_OK ? 1 : (status==RB_LIMIT ? -1 : 0);
}

int main(int argc, char **argv) {
    rb_state *s; rb_handle_scope scope; rb_handle result = {0}; rb_status status;
    int64_t integer;
    double floating;
    const char *source=NULL;
    char *owned_source=NULL;
    size_t length=0;
    int statistics=argc==2 && !strcmp(argv[1],"--stats");
    int from_file=argc==2 && argv[1][0]!='-';
    if (!statistics && !from_file && (argc != 3 || strcmp(argv[1], "-e"))) {
        fprintf(stderr, "usage: ruby-core -e \"Ruby source\" | file.rb | --stats\n"); return 2;
    }
    if (from_file) {
        owned_source=read_source(argv[1],&length);
        if (!owned_source) return 1;
        source=owned_source;
    } else if (!statistics) { source=argv[2]; length=strlen(source); }
    if (rb_open(NULL,&s)!=RB_OK) { free(owned_source); return 1; }
    if (statistics) {
        rb_stats stats; rb_get_stats(s,&stats);
        printf("boot_requested_bytes=%" PRIu64 "\n",(uint64_t)stats.heap_bytes); rb_close(s); return 0;
    }
    if (rb_scope_open(s,&scope)!=RB_OK) { free(owned_source); rb_close(s); return 1; }
    status=rb_eval_named(&scope,source,length,argv[1],1,NULL,&result);
    free(owned_source);
    if (status==RB_OK && rb_get_integer(&scope,result,&integer)==RB_OK) printf("%" PRId64 "\n",integer);
    else if (status==RB_OK && rb_get_float(&scope,result,&floating)==RB_OK) printf("%.17g\n",floating);
    else {
        FILE *stream=status==RB_OK ? stdout : stderr;
        int printed=print_string(&scope,result,stream);
        if (!printed) fprintf(stream,"%s\n",status==RB_OK ? "(object)" : "evaluation failed");
        if (printed<0) { fputs("could not write result\n",stderr); status=RB_LIMIT; }
    }
    rb_scope_close(&scope); rb_close(s);
    return status==RB_OK ? 0 : 1;
}
