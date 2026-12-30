#include "../include/ruby_core.h"
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#if RB_ENABLE_JIT
#include "jit_profile.h"
#endif
#include <stdlib.h>
#ifdef RB_SAMPLE_CPU
void rb_sample_begin(void);
void rb_sample_end(void);
void rb_sample_report(void);
#endif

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
    int i=1,first,statistics,from_file;
    while (i<argc && !strncmp(argv[i],"-I",2)) {
        if (!argv[i][2]) ++i;
        ++i;
    }
    first=i;
    statistics=i+1==argc && !strcmp(argv[i],"--stats");
    from_file=i+1==argc && argv[i][0]!='-';
    if (!statistics && !from_file && (i+2!=argc || strcmp(argv[i],"-e"))) {
        fprintf(stderr,"usage: ruby-core [-I dir] -e \"Ruby source\" | file.rb | file.rbc | --stats\n"); return 2;
    }
    if (rb_open(NULL,&s)!=RB_OK) return 1;
    if (statistics) {
        rb_stats stats; rb_get_stats(s,&stats);
        printf("boot_requested_bytes=%" PRIu64 "\n",(uint64_t)stats.heap_bytes); rb_close(s); return 0;
    }
    if (rb_scope_open(s,&scope)!=RB_OK) { rb_close(s); return 1; }
    for (i=1;i<first;++i) {
        const char *dir=argv[i]+2;
        if (!*dir) dir=argv[++i];
        if (rb_add_load_path(&scope,dir)!=RB_OK) { rb_close(s); return 1; }
    }
#if RB_ENABLE_JIT
    int report_jit = jit_profile_start(s);
    uint64_t start_steps = s->instructions;
#endif
#ifdef RB_SAMPLE_CPU
    rb_sample_begin();
#endif
    status=from_file ? rb_eval_file(&scope,argv[first],&result) :
        rb_eval_named(&scope,argv[first+1],strlen(argv[first+1]),"-e",1,NULL,&result);
#ifdef RB_SAMPLE_CPU
    rb_sample_end();
#endif
    if (status==RB_OK && rb_get_integer(&scope,result,&integer)==RB_OK) printf("%" PRId64 "\n",integer);
    else if (status==RB_OK && rb_get_float(&scope,result,&floating)==RB_OK) printf("%.17g\n",floating);
    else {
        FILE *stream=status==RB_OK ? stdout : stderr;
        int printed=print_string(&scope,result,stream);
        if (!printed) fprintf(stream,"%s\n",status==RB_OK ? "(object)" : "evaluation failed");
        if (printed<0) { fputs("could not write result\n",stderr); status=RB_LIMIT; }
    }
#if RB_ENABLE_JIT
    if (report_jit) {
        fprintf(stderr,"jit_execution vm_steps=%" PRIu64 "\n",s->instructions-start_steps);
        jit_profile_report(s);
    }
#endif
#ifdef RB_SAMPLE_CPU
    rb_sample_report();
#endif
    rb_scope_close(&scope); rb_close(s);
    return status==RB_OK ? 0 : 1;
}
