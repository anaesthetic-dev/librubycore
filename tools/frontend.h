/* Measurement-only frontend/bytecode inventory; included after measure.c's
 * allocator helpers. No observer fields or code enter the production runtime. */
static const char *const front_op_names[]={
    "CONST","MOVE","GET","SET","CELL_GET","CELL_SET","SEND","PROC","BIND","ARRAY","RETURN","FINISH",
    "ENTER","LEAVE","END_ENSURE","DEF","CLASS","SELF","CONSTANT","CLASS_EXT","BREAK","NEXT","YIELD",
    "JUMP","BRANCH_FALSE","BRANCH_TRUE","RESCUE_ELSE","CAUGHT","RESCUE_BODY","RESCUE_MATCH","RERAISE",
    "RETRY","EXCEPTION","HASH","ENUM_DRIVE","ENUM_YIELD","SUPER","DEF_EXT","CONSTANT_AT","DEFAULT",
    "ARG_CONVERT","ARG_CHECK","ARG_APPEND","FORWARD","KEY_DEFAULT","KEY_MERGE","KEY_FORWARD","KEY_INIT",
    "PRIMITIVE","ALIAS","UNDEF","LOOP_ENTER","LOOP_LEAVE","LOOP_CONTROL","OUTER_REDO","DECOMPOSE",
    "STRINGIFY","TEXT_JOIN","INTERN_TEXT","RANGE","UNIT","AUTOSPLIT","PATTERN","PART","PROBE","RANGE_COMPARE","CASE_NEXT"
};
enum { FRONT_OP_COUNT=sizeof(front_op_names)/sizeof(*front_op_names) };
_Static_assert((unsigned)FRONT_OP_COUNT==(unsigned)OP_COUNT,"inventory opcode names");
enum {
    FI_CODES,FI_INSTRUCTIONS,FI_CODE_BYTES,FI_CONSTANT_BYTES,FI_LOCAL_BYTES,FI_HANDLER_BYTES,FI_METADATA_BYTES,
    FI_HEADER_BYTES,FI_DUP_IMMEDIATE,FI_DUP_HEAP,FI_WIDTH8_CODES,FI_WIDTH16_CODES,FI_WIDTH32_CODES,
    FI_WIDTH_BYTES,FI_FIXED16_BYTES,FI_BRANCH_FORWARD,FI_BRANCH_BACKWARD,FI_BRANCH_ZERO,
    FI_STORAGE8,FI_STORAGE16,FI_STORAGE32,FI_COUNT
};
static const char *const front_metric_names[]={
    "codes","instructions","code_bytes","constant_bytes","local_bytes","handler_bytes","metadata_bytes",
    "header_bytes","duplicate_immediates","duplicate_heap_references","width8_codes","width16_codes","width32_codes",
    "per_code_width_model_bytes","fixed16_or32_model_bytes","branch_forward","branch_backward","branch_zero",
    "stored8_codes","stored16_codes","stored32_codes"
};
_Static_assert(sizeof(front_metric_names)/sizeof(*front_metric_names)==FI_COUNT,"inventory metric names");
#include "front_encoding.h"
typedef struct front_inventory {
    uint64_t n[FI_COUNT],ops[FRONT_OP_COUNT],pairs[FRONT_OP_COUNT][FRONT_OP_COUNT];
    uint64_t registers[4],operands[4],branches[4],constants[9],forms[FE_FORMS],encoded_bytes;
    uint32_t max_registers,max_branch,max_words,max_constants;
} front_inventory;
typedef struct front_graph { rb_code **codes; size_t count,capacity; } front_graph;
static unsigned front_bin(uint32_t n) { return n<=UINT8_MAX ? 0 : n<=UINT16_MAX ? 1 : n<UINT32_MAX ? 2 : 3; }
static unsigned front_width(uint32_t n) { return n<=UINT8_MAX ? 1 : n<=UINT16_MAX ? 2 : 4; }
/* Round-trip actual words, including sentinel/flag bits, through the proposed
 * per-code width. The one-byte mode cost is counted; there is no runtime decoder. */
static void front_roundtrip(const uint32_t *words, uint32_t count, unsigned width) {
    uint32_t i; unsigned j;
    for (i=0;i<count;++i) {
        unsigned char bytes[4]; uint32_t decoded=0;
        for (j=0;j<width;++j) bytes[j]=(unsigned char)(words[i]>>(j*8));
        for (j=0;j<width;++j) decoded|=(uint32_t)bytes[j]<<(j*8);
        CHECK(decoded==words[i]);
    }
}
static void front_visit(front_graph *g, rb_code *c) {
    size_t i;
    for (i=0;i<g->count;++i) if (g->codes[i]==c) return;
    if (g->count==g->capacity) {
        g->capacity=g->capacity ? g->capacity*2 : 16;
        g->codes=realloc(g->codes,g->capacity*sizeof(*g->codes)); CHECK(g->codes);
    }
    g->codes[g->count++]=c;
}
static void front_code(front_inventory *v, rb_code *c) {
    uint32_t i,j,maximum=0; size_t capacity=1; uint32_t *unique;
    ++v->n[FI_CODES]; v->n[FI_INSTRUCTIONS]+=c->word_count/4;
    v->n[FI_CODE_BYTES]+=rb_code_bytes(c);
    ++v->n[rb_code_width(c)==1 ? FI_STORAGE8 : rb_code_width(c)==2 ? FI_STORAGE16 : FI_STORAGE32];
    v->n[FI_CONSTANT_BYTES]+=(uint64_t)c->constant_count*sizeof(*c->constants);
    v->n[FI_LOCAL_BYTES]+=(uint64_t)c->local_count*sizeof(*c->local_names);
    v->n[FI_HANDLER_BYTES]+=(uint64_t)c->handler_count*sizeof(*c->handlers);
    v->n[FI_METADATA_BYTES]+=c->metadata_bytes; v->n[FI_HEADER_BYTES]+=sizeof(*c);
    ++v->registers[front_bin(c->register_count)];
    if (c->register_count>v->max_registers) v->max_registers=c->register_count;
    if (c->word_count>v->max_words) v->max_words=c->word_count;
    if (c->constant_count>v->max_constants) v->max_constants=c->constant_count;
    CHECK(c->word_count && !(c->word_count%4));
    v->encoded_bytes+=fe_inventory(c,v->forms);
    for (i=0;i<c->word_count;++i) if (rb_code_word(c,i)>maximum) maximum=rb_code_word(c,i);
    j=front_width(maximum); ++v->n[j==1 ? FI_WIDTH8_CODES : j==2 ? FI_WIDTH16_CODES : FI_WIDTH32_CODES];
    v->n[FI_WIDTH_BYTES]+=(uint64_t)c->word_count*j+1;
    v->n[FI_FIXED16_BYTES]+=(uint64_t)c->word_count*(j<=2 ? 2 : 4)+1;
    for (i=0;i<c->word_count;i+=4) {
        uint32_t words[4]; rb_code_fetch(c,i,words); front_roundtrip(words,4,j);
    }
    for (i=0;i<c->word_count;i+=4) {
        unsigned op=rb_code_word(c,i); CHECK(op<FRONT_OP_COUNT); ++v->ops[op];
        if (i) ++v->pairs[rb_code_word(c,i-4)][op];
        for (j=1;j<4;++j) ++v->operands[front_bin(rb_code_word(c,i+j))];
        if (op==OP_JUMP || op==OP_BRANCH_FALSE || op==OP_BRANCH_TRUE || op==OP_DEFAULT || op==OP_KEY_DEFAULT) {
            uint32_t target=rb_code_word(c,i+2),distance; int64_t delta;
            CHECK(target<=c->word_count && !(target%4));
            delta=((int64_t)target-(i+4))/4; distance=(uint32_t)(delta<0 ? -delta : delta);
            ++v->n[delta<0 ? FI_BRANCH_BACKWARD : delta>0 ? FI_BRANCH_FORWARD : FI_BRANCH_ZERO];
            ++v->branches[distance<=127 ? 0 : distance<=32767 ? 1 : distance<=INT32_MAX ? 2 : 3];
            if (distance>v->max_branch) v->max_branch=distance;
        }
    }
    while (capacity<(size_t)c->constant_count*2) capacity*=2;
    unique=calloc(capacity,sizeof(*unique)); CHECK(unique);
    for (i=0;i<c->constant_count;++i) {
        rb_value value=c->constants[i]; uint64_t hash=value; size_t slot; unsigned kind;
        hash^=hash>>33; hash*=UINT64_C(0xff51afd7ed558ccd); hash^=hash>>33;
        slot=(size_t)hash & (capacity-1);
        while (unique[slot] && c->constants[unique[slot]-1]!=value) slot=(slot+1) & (capacity-1);
        if (unique[slot]) ++v->n[rb_is_heap(value) ? FI_DUP_HEAP : FI_DUP_IMMEDIATE]; else unique[slot]=i+1;
        kind=value==RB_NIL ? 0 : value==RB_TRUE || value==RB_FALSE ? 1 : rb_is_fixnum(value) ? 2 :
            rb_is_flonum(value) ? 3 : rb_is_symbol(value) ? 4 : rb_type(value,RB_T_CODE) ? 5 :
            rb_type(value,RB_T_STRING) ? 6 : rb_type(value,RB_T_BIGINT) ? 7 : 8;
        ++v->constants[kind];
    }
    free(unique);
}
static void front_tree(front_inventory *v, rb_code *root) {
    front_graph g={0}; size_t i; uint32_t j;
    front_visit(&g,root);
    for (i=0;i<g.count;++i) {
        rb_code *c=g.codes[i]; front_code(v,c);
        for (j=0;j<c->constant_count;++j) if (rb_type(c->constants[j],RB_T_CODE))
            front_visit(&g,(rb_code *)rb_header_of(c->constants[j]));
    }
    free(g.codes);
}
static void front_report_inventory(const char *group, const front_inventory *v) {
    unsigned i,j,k; uint64_t previous=UINT64_MAX;
    printf("inventory group=%s",group);
    for (i=0;i<FI_COUNT;++i) printf(" %s=%" PRIu64,front_metric_names[i],v->n[i]);
    printf(" max_registers=%u max_word_count=%u max_constants=%u max_branch_distance=%u\n",
        v->max_registers,v->max_words,v->max_constants,v->max_branch);
    printf("encoding32 group=%s abc=%" PRIu64 " ad=%" PRIu64 " wide_pair=%" PRIu64 " wide16=%" PRIu64 " wide32=%" PRIu64
        " bytes=%" PRIu64 " without_pair_bytes=%" PRIu64 " packed_bytes=%" PRIu64 "\n",group,v->forms[FE_ABC],v->forms[FE_AD],
        v->forms[FE_PAIR],v->forms[FE_WIDE16],v->forms[FE_WIDE32],v->encoded_bytes,v->encoded_bytes+4*v->forms[FE_PAIR],v->n[FI_CODE_BYTES]);
    for (i=0;i<4;++i) printf("width group=%s bin=%u register_counts=%" PRIu64 " raw_operands=%" PRIu64 " branch_magnitudes=%" PRIu64 "\n",
        group,i,v->registers[i],v->operands[i],v->branches[i]);
    for (i=0;i<9;++i) printf("constants group=%s kind=%u count=%" PRIu64 "\n",group,i,v->constants[i]);
    for (i=0;i<FRONT_OP_COUNT;++i) if (v->ops[i]) printf("opcode group=%s name=%s count=%" PRIu64 "\n",group,front_op_names[i],v->ops[i]);
    /* Report the twelve most frequent pairs, retaining ties at the cutoff. */
    for (k=0;k<12;) {
        uint64_t best=0;
        for (i=0;i<FRONT_OP_COUNT;++i) for (j=0;j<FRONT_OP_COUNT;++j)
            if (v->pairs[i][j]<previous && v->pairs[i][j]>best) best=v->pairs[i][j];
        if (!best) break;
        for (i=0;i<FRONT_OP_COUNT;++i) for (j=0;j<FRONT_OP_COUNT;++j) if (v->pairs[i][j]==best) {
            printf("pair group=%s first=%s second=%s count=%" PRIu64 "\n",group,front_op_names[i],front_op_names[j],best); ++k;
        }
        previous=best;
    }
}
static void front_peak_reset(tracker *t) {
    t->peak_requested=t->transient_requested=t->requested;
    t->peak_usable=t->transient_usable=t->usable;
    t->peak_committed=t->peak_reserved=0;
    if (t->walk_each) (void)heap_usage(t);
}
static void front_measure(front_inventory *v, const char *name, const char *source, size_t length,
                          int private_heap, int binding, int invalid, int image) {
    tracker t; rb_state *s; rb_config config={allocate,&t,32u*1024u*1024u}; rb_code *code=NULL;
    rb_handle_scope outer,roots; rb_handle keep,context={0}; rb_value text=RB_NIL,bv=RB_NIL;
    rb_status status; size_t before,with_source,end,peak,overlap,commit,calls,resizes,retained,released;
    uint64_t started,elapsed,collections; rb_binding *b=NULL;
    tracker_open(&t,private_heap); t.walk_each=private_heap;
    CHECK(rb_open(&config,&s)==RB_OK); CHECK(rb_scope_open(s,&outer)==RB_OK);
    if (binding) {
        context=eval(&outer,"outer=7; reader=proc { outer }; binding",NULL);
        (void)eval(&outer,"late=35",&context); CHECK(rb_handle_get(&outer,context,&bv)==RB_OK);
        b=(rb_binding *)rb_header_of(bv);
    }
    settle(s,&t); before=t.requested;
    CHECK(rb_scope_open(s,&roots)==RB_OK);
    if (!image) { text=rb_string_new(s,source,length); CHECK(text!=RB_UNDEF); }
    with_source=t.requested; front_peak_reset(&t); calls=t.allocations; resizes=t.resizes;
    collections=s->collections; started=clock_ticks();
    status=image ? rb_image_load(s,rb_prelude_image,rb_prelude_image_size,&code) : rb_compile_text(s,text,b,&code);
    elapsed=clock_ticks()-started;
    end=t.requested; peak=t.peak_requested; overlap=private_heap ? t.transient_requested : 0; commit=t.peak_committed;
    calls=t.allocations-calls; resizes=t.resizes-resizes; collections=s->collections-collections;
    CHECK(status==(invalid ? RB_EXCEPTION : RB_OK));
    if (invalid) CHECK(!code && rb_type(s->pending_error,RB_T_EXCEPTION));
    else { CHECK(code); CHECK(rb_handle_push(&roots,rb_heap_value(code),&keep)==RB_OK); }
    settle(s,&t); retained=t.requested;
    if (code) front_tree(v,code); /* Tool scratch is outside the measured interval and allocator. */
    CHECK(rb_scope_close(&roots)==RB_OK); rb_root_store(s,&s->pending_error,RB_NIL);
    settle(s,&t); released=t.requested;
    if (binding) number(&outer,eval(&outer,"outer+late",&context),42);
    printf("frontend case=%s source_bytes=%zu status=%u baseline=%zu source_ready=%zu compile_end=%zu compile_peak=%zu "
        "resize_overlap_peak=%zu committed_peak=%zu code_held=%zu code_released=%zu positive_calls=%zu resizes=%zu collections=%" PRIu64 " elapsed_us=%.3f\n",
        name,length,(unsigned)status,before,with_source,end,peak,overlap,commit,retained,released,calls,resizes,collections,elapsed*1e6/frequency);
    CHECK(rb_scope_close(&outer)==RB_OK); rb_close(s); tracker_close(&t);
}
static void frontend_run(int private_heap, int argc, char **paths) {
    static const char *const dispatch[]={
#define OM_CASE(s) s,
#include "../tests/dispatch_cases.inc"
#undef OM_CASE
    };
    static const char *const prelude[]={
#define PF(s) s,
#include "../tests/prelude_cases.inc"
#undef PF
    };
    static const char *const grammar[]={
#define GRAMMAR(s) s,
#include "../tests/grammar_cases.inc"
#undef GRAMMAR
    };
    static const uint32_t boundaries[]={0,255,256,65535,65536,UINT32_MAX};
    front_inventory v={0}; char label[64]; unsigned i,j; char *source; size_t used,capacity=262144;
    clock_init(); front_roundtrip(boundaries,2,1); front_roundtrip(boundaries,4,2); front_roundtrip(boundaries,6,4); fe_boundaries();
    printf("frontend_profile=%s allocator_context_bytes=%zu inventory_bytes=%zu clock_frequency=%.0f\n",
        private_heap ? "isolated_heap_moving_walk_each" : "crt_realloc_no_heap_walk",sizeof(tracker),sizeof(v),frequency);
    puts("frontend_boundary=rb_compile_text_or_image_load source_copy_excluded_from_time_included_in_payload tool_scratch_and_native_stack_excluded");
    puts("crt_overlap_and_committed=unavailable_zero_fields winheap_peaks=allocator_boundaries_including_resize_overlap");
    puts("width_bins=le255_le65535_ltUINT32_MAX_UINT32_MAX branch_bins=le127_le32767_leINT32_MAX_larger");
    puts("constant_kinds=nil_bool_fixnum_flonum_symbol_code_string_bigint_other");
    puts("width_models=raw_word_roundtrip_one_mode_byte_per_code excludes_decoder_alignment_and_generator_cost");
    allocator_check(private_heap);
    for (i=0;i<sizeof(dispatch)/sizeof(*dispatch);++i) {
        CHECK(snprintf(label,sizeof(label),"dispatch-%u",i+1)>0);
        front_measure(&v,label,dispatch[i],strlen(dispatch[i]),private_heap,0,0,0);
    }
    for (i=0;i<sizeof(prelude)/sizeof(*prelude);++i) {
        CHECK(snprintf(label,sizeof(label),"prelude-%u",i+1)>0);
        front_measure(&v,label,prelude[i],strlen(prelude[i]),private_heap,0,0,0);
    }
    front_report_inventory("shared_fixtures",&v); memset(&v,0,sizeof(v));
    for (i=0;i<sizeof(grammar)/sizeof(*grammar);++i) {
        CHECK(snprintf(label,sizeof(label),"grammar-%u",i+1)>0);
        front_measure(&v,label,grammar[i],strlen(grammar[i]),private_heap,0,0,0);
    }
    front_report_inventory("phase1_grammar",&v); memset(&v,0,sizeof(v));
    for (j=0;j<(unsigned)argc;++j) {
        FILE *file=fopen(paths[j],"rb"); CHECK(file); source=malloc(RB_SOURCE_LIMIT+1u); CHECK(source);
        used=fread(source,1,RB_SOURCE_LIMIT+1u,file); CHECK(!ferror(file) && used<=RB_SOURCE_LIMIT); CHECK(!fclose(file));
        front_measure(&v,paths[j],source,used,private_heap,0,0,0); free(source);
    }
    front_report_inventory("files",&v); memset(&v,0,sizeof(v));
    source=malloc(capacity); CHECK(source);
    for (j=0;j<4;++j) {
        const char *head=j==2 ? "if true; " : ""; int n;
        used=strlen(head); memcpy(source,head,used);
        for (i=0;i<(j==0 ? 4096u : j==1 ? 300u : j==2 ? 512u : 1024u);++i) {
            if (j==1) n=snprintf(source+used,capacity-used,"local%u=%u;",i,i);
            else n=snprintf(source+used,capacity-used,j==2 ? "f(%u);" : ":symbol%u;",i);
            CHECK(n>0 && (size_t)n<capacity-used); used+=(size_t)n;
        }
        if (j==2) { memcpy(source+used,"else; 42; end",13); used+=13; }
        if (j==3) { memcpy(source+used,"def broken(",11); used+=11; }
        front_measure(&v,j==0 ? "symbols4096" : j==1 ? "locals300" : j==2 ? "branch512" : "invalid_tail1024",
            source,used,private_heap,0,j==3,0);
    }
    free(source); front_report_inventory("synthetic",&v); memset(&v,0,sizeof(v));
    source="outer=outer+late; proc { outer+late }";
    front_measure(&v,"retained_binding",source,strlen(source),private_heap,1,0,0);
    front_report_inventory("binding",&v); memset(&v,0,sizeof(v));
    front_measure(&v,"prelude_image",NULL,0,private_heap,0,0,1);
    front_report_inventory("image",&v);
    puts("frontend_checks=passed all_states_released=1 width_roundtrips=passed");
}
