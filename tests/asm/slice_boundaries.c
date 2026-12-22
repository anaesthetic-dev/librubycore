#include "../../src/rb_internal.h"
#include <inttypes.h>
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"slice:%d: %s\n",__LINE__,#x); exit(1); } } while (0)
static unsigned watching,polls;
static uint64_t initial;
static struct {uint64_t serial; rb_value result; unsigned visits;} add_poll;
#ifdef RB_COUNT_SLICE
static unsigned admissions,retired,longest;
static int profiling;
static struct {uint64_t entries,empty,insns,send,get,set,wide,adds;} profile;
#include "send_profile.inc"
#include "../../src/rb_win64_slice.h"
unsigned rb_win64_slice(rb_slice_owner *,rb_frame *,unsigned);
unsigned rb_observed_slice(rb_slice_owner *owner,rb_frame *r,unsigned budget) {
#ifdef RB_WIN64_ADD
    uint64_t serial=owner->next_identity;
#endif
    uint32_t pc=r->pc; unsigned n=rb_win64_slice(owner,r,budget);
#ifdef RB_WIN64_ADD
    /* Only an accepted SEND consumes a serial inside the call-free slice. */
    CHECK(owner->next_identity-serial<=n);
    if (profiling) profile.adds+=owner->next_identity-serial;
#endif
    CHECK(n<=budget && (n ? r->pc>pc : r->pc==pc));
    if (!profiling) {CHECK(n); ++admissions;}
    if (watching) {retired+=n; if (n>longest) longest=n;}
    if (profiling) {
        CHECK(!sends.invocation); /* A prior handoff must be consumed before another entry. */
        ++profile.entries; profile.insns+=n; profile.empty+=!n;
        if (n && n<budget && r->pc<r->code->word_count && (r->code->flags&C_WORD_MASK)) {
            unsigned tag=r->code->words[r->pc/4]&255u;
            if (tag>=RB_I_PAIR) ++profile.wide;
            else {
                if (tag>=RB_I_AD) tag-=RB_I_AD;
                if (tag==OP_SEND) { ++profile.send; send_stop(r); }
                profile.get+=tag==OP_GET; profile.set+=tag==OP_SET;
            }
        }
    }
    return n;
}
/* Inventory runs are separate from timing. Exclude boot and verify the
 * result on the same Ruby file and integer oracle as the CLI comparison. */
static void inventory(const char *path,int64_t expected,int detail) {
    FILE *file=fopen(path,"rb"); long len; char *src; rb_handle out;
    rb_state *s; rb_handle_scope scope; int64_t result; uint64_t start;
    CHECK(file && !fseek(file,0,SEEK_END)); len=ftell(file);
    CHECK(len>=0 && (unsigned long)len<=RB_SOURCE_LIMIT && !fseek(file,0,SEEK_SET));
    src=malloc((size_t)len+1); CHECK(src && fread(src,1,(size_t)len,file)==(size_t)len && !fclose(file));
    CHECK(rb_open(NULL,&s)==RB_OK && rb_scope_open(s,&scope)==RB_OK);
    if (detail) send_begin();
    start=s->instructions; profiling=1;
    CHECK(rb_eval_named(&scope,src,(size_t)len,path,1,NULL,&out)==RB_OK); profiling=0;
    CHECK(rb_get_integer(&scope,out,&result)==RB_OK && result==expected);
    printf("result=%" PRId64 " vm_steps=%" PRIu64 " slice_entries=%" PRIu64 " empty=%" PRIu64
           " retired=%" PRIu64 " stop_send=%" PRIu64 " stop_get=%" PRIu64 " stop_set=%" PRIu64 " stop_wide=%" PRIu64 " asm_add=%" PRIu64 "\n",
           result,s->instructions-start,profile.entries,profile.empty,profile.insns,profile.send,profile.get,profile.set,profile.wide,profile.adds);
    CHECK(!profile.empty);
    if (detail) send_finish(profile.send,1);
    CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s); free(src);
}
#endif

/* The two independent executables print each actual collector boundary, not
 * a digest or elapsed time. Never print process-specific object addresses. */
uint64_t rb_measure_gc_begin(rb_state *s) {
    if (watching) {
        rb_fiber *f=s->current; rb_frame *r=&f->frames[f->frame_count-1];
        unsigned i; printf("poll %" PRIu64 " %u %u phase=%u",s->instructions-initial,f->frame_count,r->pc,s->gc.phase);
        if (add_poll.serial && f->frame_count==1 && (r->pc==0 || r->pc==256)) {
            rb_request *q=&f->request;
            CHECK(q->receiver==RB_NIL && q->block==RB_NIL && q->selector==RB_NIL && q->keywords==RB_UNDEF && !q->lookup_origin && !q->argc);
            if (!r->pc) CHECK(s->instructions==initial && s->next_identity==add_poll.serial);
            else CHECK(s->instructions-initial==64 && s->next_identity==add_poll.serial+1 && f->values[r->base+2]==add_poll.result);
            ++add_poll.visits;
        }
        for (i=0;i<r->nslot && i<4;++i) {
            rb_value v=f->values[r->base+i];
            if (rb_is_heap(v)) printf(" heap:%u",(unsigned)rb_header_of(v)->type);
            else printf(" %" PRIx64,v);
        }
        putchar('\n');
        ++polls;
    }
    return 0;
}
void rb_measure_gc_end(rb_state *s,uint32_t budget,uint64_t start) {
    (void)start; if (watching) printf("  budget=%u work=%u\n",budget,s->gc.metrics.last_step);
}

static rb_code *stream(rb_handle_scope *scope,unsigned count,unsigned slots,unsigned constants) {
    rb_state *s=scope->state; rb_handle keep; unsigned i;
    rb_code *c=(rb_code *)rb_object_new(s,RB_T_CODE,sizeof(*c),RB_CORE_COUNT);
    CHECK(c && rb_handle_push(scope,rb_heap_value(c),&keep)==RB_OK);
    c->words=rb_mem(s,NULL,0,count*4*sizeof(*c->words)); CHECK(c->words);
    c->register_count=slots; c->word_count=count*4;
    memset(c->words,0,c->word_count*sizeof(*c->words));
    for (i=0;i<count;++i) c->words[i*4]=OP_MOVE;
    c->constants=rb_mem(s,NULL,0,constants*sizeof(*c->constants)); CHECK(c->constants);
    for (i=0;i<constants;++i) c->constants[i]=RB_NIL;
    c->constant_count=constants; return c;
}
static void emit(rb_code *c,unsigned i,unsigned op,unsigned a,unsigned b) {
    uint32_t *w=c->words+4*i; w[0]=op; w[1]=a; w[2]=b;
}
static void run(rb_handle_scope *scope,rb_code *c,unsigned insns,unsigned normal_polls,unsigned fast,unsigned max,unsigned batches) {
    rb_state *s=scope->state; rb_target home={0,0}; rb_value result;
    unsigned stress=!!(s->flags&RB_STRESS);
    CHECK(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
    CHECK(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    rb_collect(s); s->gc.debt=s->gc.allocated_bytes; /* Start real marking at entry. */
    initial=s->instructions; polls=0; watching=1;
#ifdef RB_COUNT_SLICE
    admissions=retired=longest=0;
#endif
    CHECK(rb_run(s,0,&result)==RB_OK && result==rb_fixnum(42)); watching=0;
    CHECK(s->instructions-initial==insns && polls==(stress ? insns : normal_polls));
#ifdef RB_COUNT_SLICE
    CHECK(retired==(RB_CODE_FORCE_WIDE ? 0u : fast));
    CHECK(longest==(RB_CODE_FORCE_WIDE ? 0u : stress ? 1u : max));
    CHECK(admissions==(RB_CODE_FORCE_WIDE ? 0u : stress ? fast : batches));
#else
    (void)fast; (void)max; (void)batches;
#endif
    printf("result=42 instructions=%u polls=%u\n",insns,polls); rb_request_clear(s);
}
static void streams(rb_handle_scope *scope) {
    rb_state *s=scope->state; rb_code *c=stream(scope,271,257,257);
    rb_gc_store(s,&c->h,&c->constants[0],RB_FALSE);
    rb_gc_store(s,&c->h,&c->constants[1],rb_intern(s,"slice_name",10));
    rb_gc_store(s,&c->h,&c->constants[256],rb_fixnum(42));
    emit(c,64,OP_CONST,1,0); emit(c,65,OP_BRANCH_FALSE,1,259*4);
    emit(c,259,OP_CONST,2,256); emit(c,260,OP_BRANCH_TRUE,2,263*4);
    emit(c,263,OP_JUMP,0,265*4); emit(c,265,OP_MOVE,3,2);
    emit(c,266,OP_ARRAY,0,0); emit(c,267,OP_MOVE,256,3); /* WIDE */
    emit(c,268,OP_MOVE,0,0); emit(c,269,OP_CONST,1,1); /* heap and Symbol stores */
    emit(c,270,OP_FINISH,256,0); run(scope,c,75,3,70,64,2);

    c=stream(scope,8,2,3); c->constants[0]=RB_TRUE; c->constants[1]=RB_FALSE; c->constants[2]=rb_fixnum(42);
    emit(c,0,OP_CONST,0,0); emit(c,1,OP_CONST,1,1);
    emit(c,2,OP_BRANCH_FALSE,0,24); emit(c,3,OP_BRANCH_TRUE,1,24);
    emit(c,4,OP_MOVE,0,1); emit(c,5,OP_JUMP,0,8); /* taken backedge: only C schedules the poll */
    emit(c,6,OP_CONST,0,2); emit(c,7,OP_FINISH,0,0); run(scope,c,9,2,7,5,2);
}
/* A builder may still run in private fixtures, and single-step must stay C
 * even on sealed code. Both see the same logical words as a compact run. */
static void raw_and_single(rb_handle_scope *scope) {
    rb_state *s=scope->state; rb_target home={0,0}; rb_value result; unsigned sealed;
    rb_code *c=stream(scope,3,2,1); c->constants[0]=rb_fixnum(42);
    emit(c,0,OP_CONST,0,0); emit(c,1,OP_MOVE,1,0); emit(c,2,OP_FINISH,1,0);
    for (sealed=0;sealed<2;++sealed) {
        uint64_t before=s->instructions;
        if (sealed) CHECK(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
        CHECK(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
#ifdef RB_COUNT_SLICE
        admissions=0;
#endif
        CHECK(rb_vm_step(s)==RB_STEP_DISPATCH && s->current->frames[0].pc==4 && s->instructions==before);
#ifdef RB_COUNT_SLICE
        CHECK(!admissions);
#endif
        CHECK(rb_run(s,0,&result)==RB_OK && result==rb_fixnum(42) && s->instructions-before==2);
#ifdef RB_COUNT_SLICE
        CHECK(admissions==(sealed && !RB_CODE_FORCE_WIDE ? 1u : 0u));
#endif
        rb_request_clear(s);
    }
}
static rb_code *local_stream(rb_handle_scope *scope,unsigned count) {
    rb_state *s=scope->state; rb_code *c=stream(scope,count,4,1);
    rb_value x=rb_intern(s,"x",1),slot=rb_intern(s,"slot",4);
    CHECK(rb_is_symbol(x) && rb_is_symbol(slot));
    c->local_names=rb_mem(s,NULL,0,2*sizeof(rb_value)); CHECK(c->local_names);
    c->local_count=2; rb_gc_store(s,&c->h,c->local_names,x); rb_gc_store(s,&c->h,c->local_names+1,slot);
    return c;
}
static void local_reads(rb_handle_scope *scope) {
    enum { LAZY, MATERIALIZED, SPARSE, OPEN_CELL, BOUND, OUTER, HEAP };
    rb_state *s=scope->state; rb_target home={0,0}; rb_handle binding,cell,out;
    rb_code *parent=local_stream(scope,1); rb_env *outer; rb_value result; unsigned mode;
    emit(parent,0,OP_FINISH,0,0); CHECK(rb_code_seal(s,parent,RB_SEAL_SOURCE)==RB_OK);
    CHECK(rb_push_code(s,parent,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    rb_local_set(s,0,1,rb_fixnum(71)); CHECK(rb_materialize_binding(s,0,&binding)==RB_OK);
    outer=s->current->frames[0].env; CHECK(outer->cells[1]->closed==rb_fixnum(71));
    CHECK(rb_run(s,0,&result)==RB_OK); rb_request_clear(s);
    for (mode=LAZY;mode<=HEAP;++mode) {
        rb_code *c=local_stream(scope,4); rb_frame *r; rb_value expected=rb_fixnum(42);
        c->flags=C_PROC;
        /* First GET is inside a slice after CONST. If it misses, the other
         * GET is a fresh admission decision; stress makes every one fresh. */
        emit(c,0,OP_CONST,3,0); emit(c,1,OP_GET,2,mode==OUTER); c->words[7]=1;
        emit(c,2,OP_GET,3,mode==OUTER); c->words[11]=1; emit(c,3,OP_FINISH,2,0);
        CHECK(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
        CHECK(rb_push_code(s,c,outer,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
        r=s->current->frames; CHECK((r->flags&RB_F_LAZY_ENV) && r->env==outer);
        rb_local_set(s,0,1,expected);
        switch (mode) {
        case MATERIALIZED: CHECK(rb_frame_environment(s,0)==RB_OK && !s->current->frames[0].env->cells); break;
        case SPARSE: CHECK(rb_capture_local(s,0,0,&cell)==RB_OK && !s->current->frames[0].env->cells[1]); break;
        case OPEN_CELL: CHECK(rb_capture_local(s,0,1,&cell)==RB_OK && s->current->frames[0].env->cells[1]->state==RB_UV_OPEN); break;
        case BOUND:
            rb_local_set(s,0,1,rb_fixnum(17)); CHECK(rb_materialize_binding(s,0,&binding)==RB_OK);
            CHECK(rb_eval(scope,"slot=42",7,&binding,&out)==RB_OK);
            CHECK(s->current->values[s->current->frames[0].base+1]==RB_NIL && rb_local_get(s,0,1)==expected); break;
        case OUTER: expected=rb_fixnum(71); break;
        case HEAP: expected=rb_string_new(s,"local",5); CHECK(rb_type(expected,RB_T_STRING)); rb_local_set(s,0,1,expected); break;
        default: break;
        }
        rb_collect(s); s->gc.debt=s->gc.allocated_bytes; polls=0; initial=s->instructions; watching=1;
#ifdef RB_COUNT_SLICE
        admissions=retired=0;
#endif
        CHECK(rb_run(s,0,&result)==RB_OK && result==expected); watching=0;
        CHECK(s->instructions-initial==4 && polls==((s->flags&RB_STRESS) ? 4u : 1u));
#ifdef RB_COUNT_SLICE
        CHECK(retired==(RB_CODE_FORCE_WIDE ? 0u : mode<=SPARSE ? 3u : 1u));
        CHECK(admissions==(RB_CODE_FORCE_WIDE ? 0u : (s->flags&RB_STRESS) ? retired : 1u));
#endif
        printf("local mode=%u instructions=4 polls=%u\n",mode,polls); rb_request_clear(s);
    }
}
static void exception_trace(rb_handle_scope *scope) {
    static const char source[]="def slice_leaf(flag)\n if flag\n  40\n else\n  9\n end\n SliceMissing\nend\nslice_leaf(true)";
    static const char *const lines[]={"slice.rb:36:in 'Object#slice_leaf'","slice.rb:38:in '<main>'"};
    rb_handle out; rb_value v; rb_exception *e; rb_array *a; unsigned i;
    CHECK(rb_eval_named(scope,source,sizeof(source)-1,"slice.rb",30,NULL,&out)==RB_EXCEPTION);
    CHECK(rb_handle_get(scope,out,&v)==RB_OK && rb_header_of(v)->klass==(rb_class *)rb_header_of(scope->state->core[RB_CORE_NAME_ERROR]));
    e=(rb_exception *)rb_header_of(v); CHECK(rb_type(e->backtrace,RB_T_ARRAY)); a=(rb_array *)rb_header_of(e->backtrace);
    CHECK(a->length==2);
    for (i=0;i<a->length;++i) {
        rb_string *line=(rb_string *)rb_header_of(a->items[i]);
        CHECK(line->length==strlen(lines[i]) && !memcmp(line->bytes,lines[i],line->length));
        printf("NameError %.*s\n",(int)line->length,(const char *)line->bytes);
    }
}
static void invalid_handoffs(rb_handle_scope *scope) {
    static const struct {unsigned op,a,b,c; const char *message;} bad[]={
        {OP_CONST,0,1,0,"invalid constant operand"},{OP_MOVE,0,2,0,"invalid move operand"},
        {OP_BRANCH_TRUE,0,12,0,"invalid branch target or condition"},
        {OP_BRANCH_TRUE,0,8,1,"invalid branch target or condition"},
        {OP_GET,0,0,1,"invalid local read operand"},{OP_GET,4,0,0,"invalid local read operand"}
    };
    rb_state *s=scope->state; rb_target home={0,0}; unsigned i;
    for (i=0;i<sizeof(bad)/sizeof(*bad);++i) {
        rb_code *c=bad[i].a ? local_stream(scope,3) : stream(scope,3,2,1);
        rb_value result; rb_exception *e; rb_string *m; uint64_t before;
        emit(c,0,OP_CONST,0,0); emit(c,1,bad[i].op,bad[i].a,bad[i].b); c->words[7]=bad[i].c;
        emit(c,2,OP_FINISH,0,0);
        CHECK(rb_code_pack(s,c)==RB_OK); /* Intentionally bypass control-flow sealing. */
        CHECK(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
        before=s->instructions; CHECK(rb_run(s,0,&result)==RB_EXCEPTION && s->instructions-before==2);
        CHECK(rb_type(s->pending_error,RB_T_EXCEPTION)); e=(rb_exception *)rb_header_of(s->pending_error);
        CHECK(e->h.klass==(rb_class *)rb_header_of(s->core[RB_CORE_RUNTIME_ERROR]) && rb_type(e->message,RB_T_STRING));
        m=(rb_string *)rb_header_of(e->message);
        CHECK(m->length==strlen(bad[i].message) && !memcmp(m->bytes,bad[i].message,m->length));
        rb_request_clear(s); rb_root_store(s,&s->pending_error,RB_NIL);
    }
    /* A short slice can end exactly at word_count in deliberately unsealed
     * malformed input packed for this test. Charge the failed fetch once. */
    {rb_code *c=stream(scope,1,1,1); rb_value result; uint64_t before; rb_string *message;
     emit(c,0,OP_CONST,0,0);
     CHECK(rb_code_pack(s,c)==RB_OK && rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
     before=s->instructions; CHECK(rb_run(s,0,&result)==RB_EXCEPTION && s->instructions-before==2);
     CHECK(rb_type(s->pending_error,RB_T_EXCEPTION));
     message=(rb_string *)rb_header_of(((rb_exception *)rb_header_of(s->pending_error))->message);
     CHECK(message->length==sizeof("invalid instruction position")-1 && !memcmp(message->bytes,"invalid instruction position",message->length));
     rb_request_clear(s); rb_root_store(s,&s->pending_error,RB_NIL);}
}
#include "send_edges.inc"
/* Keep exactly one sealed SEND to + at PC 4. Execute it immediately after
 * each Ruby mutation, then clear the weak cache with a collection and replay
 * cold to warm. In particular a warm + can actually select subtraction. */
static void send_mutation(rb_handle_scope *scope) {
    enum { ADD, REDEFINED, ALIAS_SUB, RESTORED, OVERFLOW, PRIVATE, BAD_ARITY };
    static const struct { const char *change; int64_t want; } phase[]={
        {"class Integer; alias_method(:slice_original_add,'+'); end",42},
        {"class Integer; def +(rhs); 19; end; end",19},
        {"class Integer; alias_method('+','-'); end",38},
        {"class Integer; alias_method('+',:slice_original_add); end",42},
        {NULL,RB_FIX_MAX+1}, {"class Integer; private('+'); end",0},
        {"class Integer; def +(x,y); 19; end; public('+'); end",0}
    };
    rb_state *s=scope->state; rb_code *code=stream(scope,3,3,1); rb_target home={0,0};
    rb_site site={0,2,1,0}; rb_value plus=rb_intern(s,"+",1); unsigned p,i;
    CHECK(rb_is_symbol(plus)); rb_gc_store(s,&code->h,code->constants,plus);
    code->metadata=rb_mem(s,NULL,0,sizeof(site)); CHECK(code->metadata); memcpy(code->metadata,&site,sizeof(site));
    code->metadata_bytes=sizeof(site); code->flags=C_PROC;
    emit(code,0,OP_MOVE,2,1); emit(code,1,OP_SEND,2,0); emit(code,2,OP_FINISH,2,0);
    CHECK(rb_code_seal(s,code,RB_SEAL_SOURCE)==RB_OK);
    for (p=ADD;p<=BAD_ARITY;++p) {
        rb_handle h;
        if (phase[p].change) {
            uint64_t epoch=s->lookup_epoch;
            CHECK(rb_eval(scope,phase[p].change,strlen(phase[p].change),NULL,&h)==RB_OK && s->lookup_epoch!=epoch);
        }
#ifdef RB_COUNT_SLICE
        memset(&profile,0,sizeof(profile)); send_begin(); profiling=1;
#endif
        for (i=0;i<5;++i) {
            rb_value result; int64_t value; rb_status status;
            if (i==1) rb_collect(s);
            CHECK(rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
            rb_register_store(s,s->current,0,rb_fixnum(p==OVERFLOW ? RB_FIX_MAX : 40));
            rb_register_store(s,s->current,1,rb_fixnum(p==OVERFLOW ? 1 : 2));
            status=rb_run(s,0,&result);
            if (p==PRIVATE || p==BAD_ARITY) {
                unsigned klass=p==PRIVATE ? RB_CORE_NO_METHOD_ERROR : RB_CORE_ARGUMENT_ERROR;
                CHECK(status==RB_EXCEPTION && rb_type(s->pending_error,RB_T_EXCEPTION) &&
                      rb_header_of(s->pending_error)->klass==(rb_class *)rb_header_of(s->core[klass]));
                rb_root_store(s,&s->pending_error,RB_NIL);
            } else {
                CHECK(status==RB_OK && rb_handle_push(scope,result,&h)==RB_OK && rb_get_integer(scope,h,&value)==RB_OK);
                CHECK(value==phase[p].want);
            }
            rb_request_clear(s);
#ifdef RB_COUNT_SLICE
            if (!i && phase[p].change) CHECK(!profile.adds && (!sends.used || !sends.rows[0].guard[SG_INLINE]));
#endif
        }
#ifdef RB_COUNT_SLICE
        profiling=0; send_finish(profile.send,0);
        if (RB_CODE_FORCE_WIDE || (s->flags&RB_STRESS)) { CHECK(!profile.send && !profile.adds); }
        else {
            enum { GUARDED = RB_FAST_FIXNUM ? RB_CALL_CACHE_SIZE!=0 : 0 };
            send_row *r=&sends.rows[0]; CHECK(!profile.empty && profile.send+profile.adds==5 && sends.used==1 && r->last_symbol==plus);
#ifdef RB_WIN64_ADD
            CHECK(profile.adds==(p==ADD || p==RESTORED ? 3u : 0u));
#endif
            if (!GUARDED) CHECK(r->guard[SG_DISABLED]==5);
            if (p==REDEFINED) CHECK(r->route[SR_RUBY]==5);
            else if (p==PRIVATE) CHECK(r->route[SR_MISSING]==5);
            else if (p==BAD_ARITY) CHECK(r->route[SR_ERROR]==5);
            else if (p==OVERFLOW) {
                CHECK(r->route[SR_BUILTIN]==5);
                if (GUARDED) CHECK(r->guard[SG_RESULT]>=3);
            } else if (GUARDED) {
                unsigned j; for (j=0;j<NPRIM && primitives[j].id!=(unsigned)(p==ALIAS_SUB ? B_SUB : B_ADD);++j) {}
                CHECK(j<NPRIM && r->body[j]+profile.adds==3 && r->route[SR_LOOKUP_IMMEDIATE]==2);
            } else CHECK(r->route[RB_FAST_FIXNUM ? SR_LOOKUP_IMMEDIATE : SR_BUILTIN]==5);
        }
#endif
        printf("send mutation phase=%u checked=5\n",p);
    }
}
int main(int argc,char **argv) {
    unsigned stress;
#ifdef RB_COUNT_SLICE
    if (argc==3 || (argc==4 && !strcmp(argv[1],"--sends"))) {
        char *end; const char *want=argv[argc-1]; int64_t expected=strtoll(want,&end,10);
        CHECK(end!=want && !*end); inventory(argv[argc-2],expected,argc==4); return 0;
    }
#else
    (void)argv;
#endif
    CHECK(argc==1);
    for (stress=0;stress<=1;++stress) {
        rb_state *s; rb_handle_scope scope;
        CHECK(rb_open(NULL,&s)==RB_OK && rb_scope_open(s,&scope)==RB_OK);
        if (stress) s->flags|=RB_STRESS;
        streams(&scope); raw_and_single(&scope); local_reads(&scope); exception_trace(&scope); invalid_handoffs(&scope);
        if (!stress) send_edges(&scope);
        send_mutation(&scope);
        CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s);
    }
    return 0;
}
