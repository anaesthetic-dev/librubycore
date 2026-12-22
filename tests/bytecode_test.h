/* Actual storage/VM boundaries, using an allocator that moves and poisons. */
#define BC(x) do { if (!(x)) { fprintf(stderr,"bytecode:%d: %s\n",__LINE__,#x); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union bc_header { rb_test_alignment alignment; size_t bytes; } bc_header;
typedef struct bc_tracker { size_t bytes,calls; int deny,noalloc; } bc_tracker;
static void *bc_allocate(void *context, void *old, size_t before, size_t after) {
    bc_tracker *t=context; bc_header *a=old ? (bc_header *)old-1 : NULL,*b;
    BC(a ? a->bytes==before : before==0);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    BC(!t->noalloc); ++t->calls;
    if (t->deny) { t->deny=0; return NULL; }
    b=malloc(sizeof(*b)+after); BC(b); b->bytes=after;
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *bc_open(bc_tracker *t, rb_handle_scope *scope) {
    rb_config config={bc_allocate,t,8u*1024u*1024u}; rb_state *s;
    BC(rb_open(&config,&s)==RB_OK && rb_scope_open(s,scope)==RB_OK); return s;
}
static void bc_collect(rb_state *s, bc_tracker *t) {
    t->noalloc=1; rb_collect(s); rb_collect(s); t->noalloc=0;
}
static void bc_close(rb_state *s, bc_tracker *t, rb_handle_scope *scope) {
    BC(rb_scope_close(scope)==RB_OK); bc_collect(s,t); rb_close(s); BC(!t->bytes);
}
static rb_code *bc_code(rb_state *s, rb_handle_scope *scope, uint32_t words, uint32_t slots, uint32_t constants) {
    rb_handle keep; uint32_t i; rb_code *c=(rb_code *)rb_object_new(s,RB_T_CODE,sizeof(*c),RB_CORE_COUNT);
    BC(c && rb_handle_push(scope,rb_heap_value(c),&keep)==RB_OK);
    c->words=rb_mem(s,NULL,0,(size_t)words*4); BC(c->words);
    c->word_count=words; c->register_count=slots; memset(c->words,0,(size_t)words*4);
    if (constants) {
        c->constants=rb_mem(s,NULL,0,(size_t)constants*8); BC(c->constants);
        for (i=0;i<constants;++i) c->constants[i]=RB_NIL;
        c->constant_count=constants;
        rb_gc_store(s,&c->h,&c->constants[constants-1],rb_fixnum(42));
    }
    return c;
}
static void bc_storage(void) {
    static const struct {uint32_t w[4],tag,extra;} cases[]={
        {{OP_CONST,0,1,0},OP_CONST,0},{{OP_ARRAY,255,255,255},OP_ARRAY,0},
        {{OP_CONST,255,256,0},RB_I_AD+OP_CONST,0},{{OP_BRANCH_TRUE,255,65535*4,0},RB_I_AD+OP_BRANCH_TRUE,0},
        {{OP_CONST,256,65535,0},RB_I_PAIR+OP_CONST,1},{{OP_SET,65535,0,256},RB_I_PAIR+OP_SET,1},
        {{OP_SEND,256,1,65535*16},RB_I_WIDE16,2},{{OP_BRANCH_FALSE,256,65536*4,0},RB_I_WIDE32,4},
        {{OP_UNDEF,0,1,UINT32_MAX},RB_I_WIDE32,4}
    }; size_t n;
    for (n=0;n<sizeof(cases)/sizeof(*cases);++n) {
        bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
        rb_code *c=bc_code(s,&scope,8,1,0); uint32_t *before=c->words,i,decoded[4],extra=RB_CODE_FORCE_WIDE ? 4 : cases[n].extra; size_t calls;
        memcpy(before,cases[n].w,sizeof(decoded)); memcpy(before+4,cases[n].w,sizeof(decoded));
        BC(rb_code_fetch(c,4,decoded)==RB_FETCH_GENERAL && !memcmp(decoded,cases[n].w,sizeof(decoded)));
        t.deny=1; BC(rb_code_pack(s,c)==RB_OOM);
        BC(c->words==before && !(c->flags&C_WORD_MASK) && !memcmp(c->words,cases[n].w,sizeof(decoded)));
        rb_root_store(s,&s->pending_error,RB_NIL); bc_collect(s,&t);
        BC(rb_code_pack(s,c)==RB_OK && rb_code_bytes(c)==4*(2+(extra!=0)+2*extra));
        BC((c->words[0]&255u)==(RB_CODE_FORCE_WIDE ? RB_I_WIDE32 : cases[n].tag));
        if (extra) BC(c->words[2]==2*extra && c->words[1]>>8==extra);
        calls=t.calls; BC(rb_code_pack(s,c)==RB_OK && t.calls==calls); bc_collect(s,&t);
        for (i=0;i<8;++i) BC(rb_code_word(c,i)==cases[n].w[i%4]);
        for (i=0;i<8;i+=4) BC(rb_code_fetch(c,i,decoded)==(extra ? RB_FETCH_GENERAL : RB_FETCH_COMPACT) &&
                                !memcmp(decoded,cases[n].w,sizeof(decoded)));
        BC(!rb_code_fetch(c,1,decoded) && !rb_code_fetch(c,8,decoded) && !rb_code_fetch(c,12,decoded));
        bc_close(s,&t,&scope);
    }
}
static void bc_mixed_fetch(void) {
    /* One directory can alternate compact slots and all three tail forms.
     * WIDE32 uses raw offsets. Only the other forms store ordinals. */
    uint32_t words[]={
        OP_SEND|(2u<<8)|(3u<<16)|(7u<<24), RB_I_PAIR+OP_GET,
        RB_I_AD+OP_JUMP+(300u<<16), RB_I_WIDE16|(1u<<8), RB_I_WIDE32|(3u<<8),
        7, 256u|(4096u<<16), OP_SEND|(256u<<16), 65535u|(3u<<16), OP_SEND,1,2,48
    };
    static const uint32_t expected[][4]={
        {OP_SEND,2,3,112},{OP_GET,256,0,4096},{OP_JUMP,0,1200,0},
        {OP_SEND,256,65535,48},{OP_SEND,1,2,48}
    };
    rb_code code={0}; uint32_t i,w[4];
    code.words=words; code.word_count=20; code.flags=C_WIDE;
    for (i=0;i<5;++i) {
        BC(rb_code_fetch(&code,i*4,w)==(i==0 || i==2 ? RB_FETCH_COMPACT : RB_FETCH_GENERAL));
        BC(!memcmp(w,expected[i],sizeof(w)));
    }
    words[7]=words[9]=OP_COUNT;
    BC(!rb_code_fetch(&code,12,w) && !rb_code_fetch(&code,16,w));
    words[3]=RB_I_WIDE16|(6u<<8);
    BC(!rb_code_fetch(&code,12,w));
    code.flags=C_COMPACT;
    BC(!rb_code_fetch(&code,4,w));
}
static void bc_invalid_buffers(int single) {
    static const struct { int has_words; uint32_t count,flags; } cases[]={
        {0,8,0}, {1,7,0}, {1,8,C_WORD_MASK}
    };
    static const char message[]="invalid instruction position";
    size_t i;
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
        rb_code *c=bc_code(s,&scope,8,1,0); uint32_t *words=c->words,decoded[4];
        rb_target home={0,0}; rb_value out; rb_exception *error; rb_string *text;
        uint64_t before,steps;
        words[0]=OP_FINISH;
        BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
        c->words=cases[i].has_words ? words : NULL; c->word_count=cases[i].count; c->flags=cases[i].flags;
        BC(rb_code_fetch(c,0,decoded)==RB_FETCH_INVALID && rb_code_word(c,0)==RB_NO_INDEX);
        s->flags|=RB_STRESS; before=s->instructions; steps=s->gc.metrics.steps;
        if (single) {
            BC(rb_vm_step(s)==RB_STEP_TRANSFER && s->current->frames[0].pc==0);
            BC(s->instructions==before && s->gc.metrics.steps==steps);
        } else {
            BC(rb_run(s,0,&out)==RB_EXCEPTION);
            BC(s->instructions==before+1 && s->gc.metrics.steps==steps+1);
        }
        BC(rb_type(s->pending_error,RB_T_EXCEPTION)); error=(rb_exception *)rb_header_of(s->pending_error);
        BC(error->h.klass==(rb_class *)rb_header_of(s->core[RB_CORE_RUNTIME_ERROR]) && rb_type(error->message,RB_T_STRING));
        text=(rb_string *)rb_header_of(error->message);
        BC(text->length==sizeof(message)-1 && !memcmp(text->bytes,message,text->length));
        c->words=words; c->word_count=8; c->flags=0;
        bc_close(s,&t,&scope);
    }
}
static void bc_result(rb_state *s) {
    rb_value value; BC(rb_run(s,0,&value)==RB_OK && value==rb_fixnum(42)); rb_request_clear(s);
}
static void bc_single_argument(void) {
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
    rb_value source=rb_string_new(s,"35 + 7",6); rb_code *c;
    rb_target home={0,0}; rb_handle keep;
    uint32_t argument, instruction[4]; rb_site site;
    BC(source!=RB_UNDEF && rb_compile_text(s,source,NULL,&c)==RB_OK);
    BC(rb_handle_push(&scope,rb_heap_value(c),&keep)==RB_OK);
    BC(c->word_count>=12);
    BC(rb_code_fetch(c,c->word_count-12,instruction) && instruction[0]==OP_CONST);
    argument=instruction[1];
    BC(rb_code_fetch(c,c->word_count-8,instruction) && instruction[0]==OP_SEND);
    memcpy(&site,c->metadata+instruction[3],sizeof(site));
    BC(site.argc==1 && site.args==argument);
    BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    bc_result(s); bc_close(s,&t,&scope);
}
static void bc_argument_windows(void) {
    const char program[]="def pair(a,b); a+b; end; h={'x'=>8+12,'y'=>2*11}; "
                         "a=[h['x'],h['y']]; pair(a[0],a[1])";
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
    rb_target home={0,0}; rb_handle keep; rb_code *c; uint32_t pc,w[4],pairs=0;
    rb_value source=rb_string_new(s,program,sizeof(program)-1);
    BC(source!=RB_UNDEF && rb_compile_text(s,source,NULL,&c)==RB_OK);
    BC(rb_handle_push(&scope,rb_heap_value(c),&keep)==RB_OK);
    for (pc=0;pc<c->word_count;pc+=4) {
        BC(rb_code_fetch(c,pc,w) && w[0]!=OP_MOVE);
        if (w[0]==OP_SEND) {
            rb_site site;
            memcpy(&site,c->metadata+w[3],sizeof(site));
            if (site.argc==2) {
                BC(site.args>=c->local_count && site.args+2<=c->register_count);
                ++pairs;
            }
        }
    }
    BC(pairs==3);
    BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    bc_result(s); bc_close(s,&t,&scope);
}
static void bc_text_chain(void) {
    static const char text[]="a='a'; b='b'; c=a+':'+b+'!'; saved=a+':'; saved+b";
    static const uint32_t flags[]={RB_TEXT_PRODUCE,RB_TEXT_CHAIN,RB_TEXT_CONSUME,0,0};
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
    rb_value source=rb_string_new(s,text,sizeof(text)-1);
    rb_code *c; rb_handle keep; uint32_t pc,i=0,previous=RB_NO_INDEX;
    BC(source!=RB_UNDEF && rb_compile_text(s,source,NULL,&c)==RB_OK);
    BC(rb_handle_push(&scope,rb_heap_value(c),&keep)==RB_OK);
    for (pc=0;pc<c->word_count;pc+=4) {
        uint32_t w[4]; rb_site site;
        BC(rb_code_fetch(c,pc,w));
        if (w[0]!=OP_SEND) continue;
        memcpy(&site,c->metadata+w[3],sizeof(site));
        BC(i<sizeof(flags)/sizeof(*flags) && (site.flags&RB_TEXT_CHAIN)==flags[i]);
        if (flags[i]&RB_TEXT_CONSUME) BC(w[2]==previous && w[2]>=c->local_count);
        previous=w[1]; ++i;
    }
    BC(i==sizeof(flags)/sizeof(*flags));
    bc_close(s,&t,&scope);
}
static void bc_local_yield(void) {
    const char program[]="def pick(x); ping; ping; if x; yield(x); end; end; "
                         "def ping; 1; end; pick(42) {|v| v}";
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
    rb_value source=rb_string_new(s,program,sizeof(program)-1); rb_target home={0,0};
    rb_handle keep; rb_code *outer,*c=NULL; uint32_t i,w[4],self=0,yields=0;
    BC(source!=RB_UNDEF && rb_compile_text(s,source,NULL,&outer)==RB_OK);
    BC(rb_handle_push(&scope,rb_heap_value(outer),&keep)==RB_OK);
    for (i=0;i<outer->constant_count;++i) if (rb_type(outer->constants[i],RB_T_CODE)) {
        c=(rb_code *)rb_header_of(outer->constants[i]); break;
    }
    BC(c && (c->flags&C_METHOD) && c->local_count==1);
    for (i=0;i<c->word_count;i+=4) {
        BC(rb_code_fetch(c,i,w) && w[0]!=OP_GET);
        if (w[0]==OP_CONST) BC(i==0 && c->constants[w[2]]==RB_NIL);
        if (w[0]==OP_SELF) { BC(!self && w[1]>=c->local_count); self=w[1]+1; }
        if (w[0]==OP_SEND) BC(self && w[2]+1==self);
        if (w[0]==OP_YIELD) {
            rb_site site;
            memcpy(&site,c->metadata+w[2],sizeof(site));
            BC(site.flags==RB_META_YIELD && site.argc==1 && !site.args && w[1]>=c->local_count);
            ++yields;
        }
    }
    BC(yields==1 && self && c->seed_self==(RB_CODE_FORCE_WIDE ? 0 : self));
    BC(c->seed_start==c->seed_count && c->seed_count==(RB_CODE_FORCE_WIDE ? 0 : 1));
    BC(rb_push_code(s,outer,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    bc_result(s); bc_close(s,&t,&scope);
}
static void bc_forwarding(void) {
    const char program[]="def pair(x,y,&b); yield(x,y); end; p=proc {|a,b|a+b}; pair(20,22,&p)";
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
    rb_target home={0,0}; rb_handle keep; rb_code *c; rb_site site;
    uint32_t pc,ins[4]; rb_value source=rb_string_new(s,program,sizeof(program)-1);
    BC(source!=RB_UNDEF && rb_compile_text(s,source,NULL,&c)==RB_OK);
    BC(rb_handle_push(&scope,rb_heap_value(c),&keep)==RB_OK && c->word_count>=24);
    pc=c->word_count-8;
    BC(rb_code_fetch(c,pc,ins) && ins[0]==OP_SEND);
    memcpy(&site,c->metadata+ins[3],sizeof(site));
    BC(site.argc==3 && (site.flags&2u) && site.args>=c->local_count);
    BC(rb_code_fetch(c,pc-4,ins) && ins[0]==OP_ARG_CHECK && ins[1]==site.args+2 && ins[3]==1);
    BC(rb_code_fetch(c,pc-8,ins) && ins[0]==OP_ARG_CONVERT && ins[1]==site.args+2 && ins[2]!=ins[1]);
    BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    bc_result(s);
    /* A single step must leave even a matching check pending. A different
     * check in a valid instruction slot must never be swallowed. */
    for (pc=0;pc<2;++pc) {
        rb_value result;
        uint32_t words[]={OP_ARG_CONVERT,1,0,1, OP_ARG_CHECK,1,pc ? 2u : 0u,1, OP_FINISH,1,0,0};
        c=bc_code(s,&scope,12,3,0); memcpy(c->words,words,sizeof(words));
        BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
        BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
        s->current->values[2]=rb_fixnum(7);
        if (!pc) {
            BC(rb_vm_step(s)==RB_STEP_DISPATCH && s->current->frames[0].pc==4);
            BC(rb_run(s,0,&result)==RB_OK && result==RB_NIL);
        } else {
            BC(rb_run(s,0,&result)==RB_EXCEPTION && rb_type(s->pending_error,RB_T_EXCEPTION));
            BC(rb_header_of(s->pending_error)->klass==(rb_class *)rb_header_of(s->core[RB_CORE_TYPE_ERROR]));
        }
    }
    bc_close(s,&t,&scope);
}
static void bc_local_result(void) {
    const char program[]="x=2; y=3; b=binding; z=x+y; x=z*y; y=x+z; x+y+7";
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
    rb_value source=rb_string_new(s,program,sizeof(program)-1);
    rb_target home={0,0}; rb_handle keep; rb_code *c; uint32_t pc,w[4],direct=0;
    rb_site site={1,0,1,0};
    BC(source!=RB_UNDEF && rb_compile_text(s,source,NULL,&c)==RB_OK);
    BC(rb_handle_push(&scope,rb_heap_value(c),&keep)==RB_OK);
    BC(rb_code_fetch(c,0,w) && w[0]==OP_CONST && w[1]==c->local_count && c->constants[w[2]]==RB_NIL);
    for (pc=4;pc<c->word_count;pc+=4) {
        rb_site m;
        BC(rb_code_fetch(c,pc,w));
        if (w[0]!=OP_SEND || w[1]>=c->local_count) continue;
        memcpy(&m,c->metadata+w[3],sizeof(m));
        if (m.argc==1 && m.args<c->local_count) { BC(w[2]!=c->local_count); ++direct; }
    }
    BC(direct==3);
    BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    bc_result(s);
    /* A borrowed local with a local result cannot overwrite the receiver
     * or borrow a temporary whose initial value is significant. */
    c=bc_code(s,&scope,12,2,2);
    rb_gc_store(s,&c->h,c->constants+1,rb_intern(s,"+",1));
    BC(rb_is_symbol(c->constants[1]));
    c->local_names=rb_mem(s,NULL,0,sizeof(rb_value)); c->metadata=rb_mem(s,NULL,0,sizeof(site));
    BC(c->local_names && c->metadata);
    c->local_count=1; c->local_names[0]=RB_NIL; c->metadata_bytes=sizeof(site);
    memcpy(c->metadata,&site,sizeof(site));
    c->words[0]=OP_CONST; c->words[1]=1; c->words[2]=1; c->words[4]=OP_SEND; c->words[8]=OP_FINISH;
    BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION);
    rb_root_store(s,&s->pending_error,RB_NIL);
    c->words[2]=0; c->words[6]=1;
    BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION);
    rb_root_store(s,&s->pending_error,RB_NIL);
    c->words[6]=0;
    BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
    bc_close(s,&t,&scope);
}
static void bc_operands(void) {
    const char loop[]="i=0; x=0; while i<7; x=x+3; i=i+1; end; x+x";
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
    rb_value source=rb_string_new(s,loop,sizeof(loop)-1); rb_code *c;
    rb_target home={0,0}; rb_handle keep; uint32_t i,j,pc,locals=0,borrowed=0;
    char many[1024]; size_t end=0;
    BC(source!=RB_UNDEF && rb_compile_text(s,source,NULL,&c)==RB_OK);
    BC(rb_handle_push(&scope,rb_heap_value(c),&keep)==RB_OK);
    BC(c->handler_count==1 && c->local_count==2);
    for (pc=0;pc<c->word_count;pc+=4) {
        uint32_t w[4]; rb_site site;
        BC(rb_code_fetch(c,pc,w));
        if (pc>=c->handlers[0].start_pc && pc<c->handlers[0].entry_pc)
            BC(w[0]!=OP_CONST && w[0]!=OP_GET && w[0]!=OP_SET && w[0]!=OP_MOVE);
        if (w[0]!=OP_SEND) continue;
        memcpy(&site,c->metadata+w[3],sizeof(site));
        BC(w[2]<c->local_count && site.argc==1);
        if (w[1]<c->local_count) { BC(w[1]==w[2]); ++locals; }
        if (site.args<c->local_count) { BC(w[1]>=c->local_count); ++borrowed; }
    }
    BC(locals==2 && borrowed==1);
    BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    bc_result(s);
    for (i=0;i<2;++i) for (j=0;j<96;++j)
        end+=(size_t)snprintf(many+end,sizeof(many)-end,"%u;",(unsigned)j);
    end+=(size_t)snprintf(many+end,sizeof(many)-end,"0.0;-0.0;0.0;:s;:s;'x';'x';42");
    BC(end<sizeof(many));
    source=rb_string_new(s,many,end);
    BC(source!=RB_UNDEF && rb_compile_text(s,source,NULL,&c)==RB_OK);
    BC(rb_handle_push(&scope,rb_heap_value(c),&keep)==RB_OK);
    BC(c->constant_count==102 && c->constants[97]==RB_FZERO);
    BC(rb_type(c->constants[98],RB_T_FLOAT) && ((rb_float *)rb_header_of(c->constants[98]))->bits==RB_SIGN);
    BC(rb_is_symbol(c->constants[99]) && rb_type(c->constants[100],RB_T_STRING) &&
       rb_type(c->constants[101],RB_T_STRING) && c->constants[100]!=c->constants[101]);
    bc_collect(s,&t);
    BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
    bc_result(s); bc_close(s,&t,&scope);
}
static void bc_simple_prefix(void) {
    static const uint32_t words[]={OP_CONST,0,0,0, OP_CONST,1,1,0, OP_CONST,2,2,0, OP_FINISH,2,0,0};
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
    rb_code *outer=bc_code(s,&scope,4,1,0),*code=bc_code(s,&scope,16,3,3);
    rb_fiber *f=s->current; rb_proc proc={0}; rb_target home={0,0}; unsigned stress;
    outer->words[0]=OP_FINISH;
    memcpy(code->words,words,sizeof(words)); code->flags=C_PROC;
    code->constants[0]=rb_fixnum(41); code->constants[1]=rb_intern(s,"seed",4);
    BC(rb_is_symbol(code->constants[1]) && rb_code_seal(s,code,RB_SEAL_SOURCE)==RB_OK);
    BC(code->seed_count==(RB_CODE_FORCE_WIDE ? 0u : 1u));
    BC(rb_stack_reserve(s,8,4,4)==RB_OK);
    proc.code=code; proc.self=proc.block=RB_NIL;
    for (stress=0;stress<2;++stress) {
        uint32_t count=stress ? 0 : code->seed_count;
        if (stress) s->flags|=RB_STRESS;
        BC(rb_push_code(s,outer,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
        BC(rb_fast_push_proc(s,f,&proc,0,0,0));
        BC(f->frames[1].pc==count*4 && f->values[1]==(count ? rb_fixnum(41) : RB_NIL));
        BC(f->values[2]==RB_NIL && f->values[3]==RB_NIL);
        bc_result(s);
    }
    bc_close(s,&t,&scope);
}
static void bc_execute(void) {
    static const uint32_t slots[]={255,256,65535,65536}; size_t n;
    for (n=0;n<sizeof(slots)/sizeof(*slots);++n) {
        bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope); rb_target home={0,0};
        uint32_t slot=slots[n]; rb_code *c=bc_code(s,&scope,8,slot+1,slot+1);
        c->words[0]=OP_CONST; c->words[1]=c->words[2]=slot; c->words[4]=OP_FINISH; c->words[5]=slot;
        BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK); bc_collect(s,&t);
        /* Invalid tag, out-of-tail offset, and truncated full-width payload.
         * The VM rejects fetch before any constant, operand or result is used. */
        {uint32_t head=c->words[0],j,bad[]={3*OP_COUNT,UINT32_MAX,RB_I_WIDE32};
         if (c->flags&C_WIDE) bad[2]|=(c->words[2]-1)<<8;
         for (j=0;j<3;++j) { rb_value out; c->words[0]=bad[j];
             BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK && rb_run(s,0,&out)==RB_EXCEPTION);
             rb_request_clear(s); rb_root_store(s,&s->pending_error,RB_NIL); bc_collect(s,&t);
         } c->words[0]=head;}
        BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
        bc_result(s); bc_close(s,&t,&scope);
    }
}
static void bc_branches(void) {
    static const uint32_t targets[]={255*4,256*4,65535*4,65536*4}; size_t n;
    for (n=0;n<sizeof(targets)/sizeof(*targets);++n) {
        bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope); rb_target home={0,0};
        uint32_t target=targets[n]; rb_code *c=bc_code(s,&scope,target+8,1,1); rb_frame *r;
        c->words[0]=OP_JUMP; c->words[2]=target;
        c->words[4]=OP_CONST; c->words[8]=OP_FINISH;
        c->words[target]=OP_JUMP; c->words[target+2]=4;
        c->words[target+4]=OP_FINISH;
        BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK && (c->words[0]&255u)==
            (uint32_t)(RB_CODE_FORCE_WIDE || n==3 ? RB_I_WIDE32 : n ? RB_I_AD+OP_JUMP : OP_JUMP));
        BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
        BC(rb_vm_step(s)==RB_STEP_DISPATCH); r=&s->current->frames[0]; BC(r->pc==target);
        bc_collect(s,&t); BC(rb_vm_step(s)==RB_STEP_DISPATCH && s->current->frames[0].pc==4);
        bc_result(s);
        /* Reject misaligned, end-of-stream and wrapping logical PCs. */
        {
            static const uint32_t bad[]={1,UINT32_MAX,UINT32_MAX-3}; unsigned i;
            for (i=0;i<4;++i) {
                BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK);
                s->current->frames[0].pc=i==3 ? c->word_count : bad[i];
                { rb_value out; BC(rb_run(s,0,&out)==RB_EXCEPTION); }
                rb_request_clear(s); rb_root_store(s,&s->pending_error,RB_NIL); bc_collect(s,&t);
            }
        }
        bc_close(s,&t,&scope);
    }
}
static void bc_seal(void) {
    /* The bad instruction is skipped by the first jump. Static rejection must
     * precede any pack or execution, and the same owner must be repairable. */
    static const uint32_t bad[][4]={
        {OP_BRANCH_FALSE,0,1,0},{OP_BRANCH_TRUE,0,16,0},{OP_JUMP,0,UINT32_MAX-3,0},
        {OP_PATTERN,0,4,0},{OP_LOOP_CONTROL,0,4,RB_X_REDO},{OP_ENTER,0,0,0},{OP_SEND,0,0,0},
        {OP_UNIT,0,0,0},{OP_ENUM_DRIVE,0,0,0},{OP_ENUM_YIELD,0,0,0},{OP_YIELD,0,0,0},{OP_COUNT,0,0,0}
    };
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope); rb_target home={0,0};
    rb_code *c=bc_code(s,&scope,16,1,1); uint32_t *owner=c->words,i; rb_site m={16,1,0,RB_META_LINE};
    owner[0]=OP_JUMP; owner[2]=8; owner[8]=OP_CONST; owner[12]=OP_FINISH;
    for (i=0;i<sizeof(bad)/sizeof(*bad);++i) {
        memcpy(owner+4,bad[i],sizeof(bad[i])); BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION);
        BC(c->words==owner && !memcmp(owner+4,bad[i],sizeof(bad[i]))); rb_root_store(s,&s->pending_error,RB_NIL);
    }
    memset(owner+4,0,sizeof(bad[0])); c->metadata=rb_mem(s,NULL,0,sizeof(m)); BC(c->metadata);
    c->metadata_bytes=sizeof(m); memcpy(c->metadata,&m,sizeof(m)); BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION);
    rb_root_store(s,&s->pending_error,RB_NIL); m.selector=8; memcpy(c->metadata,&m,sizeof(m));
    t.deny=1; BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]);
    BC(c->words==owner && !c->linemap_offset); rb_root_store(s,&s->pending_error,RB_NIL); bc_collect(s,&t);
    BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK && c->linemap_offset==1);
    BC(rb_push_code(s,c,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX)==RB_OK); bc_result(s);
    c=bc_code(s,&scope,8,1,0); owner=c->words; c->flags=C_PROC|C_RAW_ARGS; owner[0]=OP_ENUM_DRIVE; owner[4]=OP_FINISH;
    BC(rb_code_seal(s,c,RB_SEAL_ENUM_SINK)==RB_EXCEPTION); rb_root_store(s,&s->pending_error,RB_NIL);
    BC(rb_code_seal(s,c,RB_SEAL_ENUM_DRIVER)==RB_EXCEPTION); rb_root_store(s,&s->pending_error,RB_NIL);
    owner[0]=OP_ENUM_YIELD; BC(rb_code_seal(s,c,RB_SEAL_ENUM_SINK)==RB_OK);
    c=bc_code(s,&scope,8,1,1); owner=c->words; owner[0]=OP_IVAR_GET; owner[4]=OP_FINISH;
    {
        static const char *const names[]={"plain","@","@0x","@@x","@x!"};
        rb_value symbol;
        for (i=0;i<sizeof(names)/sizeof(*names);++i) {
            symbol=rb_intern(s,names[i],strlen(names[i])); BC(rb_is_symbol(symbol));
            rb_gc_store(s,&c->h,&c->constants[0],symbol);
            BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION);
            rb_root_store(s,&s->pending_error,RB_NIL);
        }
        symbol=rb_intern(s,"@_x0",4); BC(rb_is_symbol(symbol));
        rb_gc_store(s,&c->h,&c->constants[0],symbol);
        BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
    }
    bc_close(s,&t,&scope);
}
static void bc_parameters(void) {
    bc_tracker t={0}; rb_handle_scope scope; rb_state *s=bc_open(&t,&scope);
    rb_code *c=bc_code(s,&scope,4,2,0);
    rb_parameter formals[2]={{0,RB_PARAM_PRE,0,RB_META_PARAMETER},{0,RB_PARAM_PRE,0,RB_META_PARAMETER}};
    rb_parameters signature;
    c->flags=C_METHOD|C_ARGMAP|2u;
    c->local_count=2;
    c->local_names=rb_mem(s,NULL,0,2*sizeof(*c->local_names));
    c->metadata=rb_mem(s,NULL,0,sizeof(formals));
    BC(c->local_names && c->metadata);
    c->local_names[0]=c->local_names[1]=RB_NIL;
    c->metadata_bytes=sizeof(formals);
    memcpy(c->metadata,formals,sizeof(formals));
    c->words[0]=OP_FINISH;
    BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION);
    BC(!(c->h.flags&RB_CODE_SIMPLE_PARAMETERS));
    rb_root_store(s,&s->pending_error,RB_NIL);
    formals[1].local=1;
    formals[1].kind=RB_PARAM_BLOCK;
    memcpy(c->metadata,formals,sizeof(formals));
    BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
    BC(c->h.flags&RB_CODE_SIMPLE_PARAMETERS);
    BC(rb_parameters_read(s,c,&signature)==RB_OK && signature.pre==1 && signature.block==1);
    {
        rb_site site={0,0,1,RB_META_YIELD};
        c=bc_code(s,&scope,8,2,0);
        c->words[0]=OP_YIELD; c->words[4]=OP_FINISH;
        c->local_names=rb_mem(s,NULL,0,sizeof(rb_value));
        c->metadata=rb_mem(s,NULL,0,sizeof(site)); BC(c->local_names && c->metadata);
        c->local_count=1; c->local_names[0]=RB_NIL; c->metadata_bytes=sizeof(site);
        memcpy(c->metadata,&site,sizeof(site));
        /* A local argument needs one distinct temporary for a cell read. */
        BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION);
        rb_root_store(s,&s->pending_error,RB_NIL);
        c->words[1]=1; site.flags|=RB_ARGS_PACKED; memcpy(c->metadata,&site,sizeof(site));
        BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_EXCEPTION);
        rb_root_store(s,&s->pending_error,RB_NIL);
        site.flags=RB_META_YIELD; memcpy(c->metadata,&site,sizeof(site));
        BC(rb_code_seal(s,c,RB_SEAL_SOURCE)==RB_OK);
    }
    bc_close(s,&t,&scope);
}
static void rb_test_bytecode(void) {
    bc_storage(); bc_mixed_fetch(); bc_invalid_buffers(0); bc_invalid_buffers(1);
    bc_single_argument(); bc_argument_windows(); bc_text_chain(); bc_local_yield();
    bc_forwarding(); bc_local_result(); bc_operands(); bc_simple_prefix();
    bc_execute(); bc_branches(); bc_seal(); bc_parameters();
    puts("Bytecode: ABC/AD and three WIDE forms, pack denial/recovery, wide registers/constants, forward/backward PCs, malformed extensions and invalid-PC recovery passed");
}
#undef BC
