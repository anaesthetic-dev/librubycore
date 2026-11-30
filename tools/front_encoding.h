/* Phase 2 density experiment. One 32-bit opcode slot per logical instruction;
 * WIDE slots index a tail in the same allocation. No PC-to-offset table. */
enum { FE_ABC, FE_AD, FE_PAIR, FE_WIDE16, FE_WIDE32, FE_FORMS, FE_TAG=254 };
_Static_assert(3*OP_COUNT<=FE_TAG,"base, AD and paired WIDE opcode ranges");

/* Use instruction and site ordinals in aligned fields of the candidate only.
 * Decode restores the absolute word PCs / byte offsets of the logical machine. */
static unsigned fe_scale(const uint32_t w[4], unsigned i) {
    if (i==3) return w[0]==OP_SEND ? 4 : 0;
    if (i!=2) return 0;
    switch (w[0]) {
    case OP_JUMP: case OP_BRANCH_TRUE: case OP_BRANCH_FALSE: case OP_DEFAULT: case OP_KEY_DEFAULT: case OP_PATTERN: return 2;
    case OP_LOOP_CONTROL: return w[3]==RB_X_REDO ? 2 : 0;
    case OP_YIELD: case OP_SUPER: case OP_CLASS_EXT: case OP_DEF_EXT: case OP_PRIMITIVE: return 4;
    default: return 0;
    }
}
/* A common wide instruction has two 16-bit operands: A,B for a move or
 * constant; A,C for a depth-zero local. Carry the opcode in the head and
 * spend just one extension word on the pair. */
static unsigned fe_pair_field(uint32_t op) { return op==OP_GET || op==OP_SET ? 3u : 2u; }
static unsigned fe_fields(uint32_t w[4]) {
    unsigned i;
    for (i=1;i<=3;++i) {
        unsigned shift=fe_scale(w,i); CHECK(!(w[i]&((1u<<shift)-1))); w[i]>>=shift;
    }
    if ((w[1]|w[2]|w[3])<=UINT8_MAX) return FE_ABC;
    if (w[1]<=UINT8_MAX && w[2]<=UINT16_MAX && !w[3]) return FE_AD;
    if ((w[1]|w[2]|w[3])>UINT16_MAX) return FE_WIDE32;
    return w[5-fe_pair_field(w[0])] ? FE_WIDE16 : FE_PAIR;
}
static uint32_t fe_extra(unsigned form) { return form==FE_PAIR ? 1u : form==FE_WIDE16 ? 2u : form==FE_WIDE32 ? 4u : 0u; }
static uint32_t fe_encode(unsigned form,const uint32_t w[4],uint32_t *tail,uint32_t offset) {
    CHECK(offset<(UINT32_C(1)<<24)); /* the compiler caps each code at 2^20 instructions */
    switch (form) {
    case FE_ABC: return w[0]|w[1]<<8|w[2]<<16|w[3]<<24;
    case FE_AD: return (OP_COUNT+w[0])|w[1]<<8|w[2]<<16;
    case FE_PAIR: tail[offset]=w[1]|w[fe_pair_field(w[0])]<<16; return (2*OP_COUNT+w[0])|offset<<8;
    case FE_WIDE16: tail[offset]=w[0]|w[1]<<16; tail[offset+1]=w[2]|w[3]<<16; break;
    default: memcpy(tail+offset,w,4*sizeof(*w)); break;
    }
    return (form==FE_WIDE16 ? FE_TAG : FE_TAG+1u)|offset<<8;
}
static int fe_fetch(const uint32_t *base,uint32_t slots,uint32_t extra,uint32_t pc,uint32_t w[4]) {
    uint32_t head,op,at,i; const uint32_t *p;
    if ((pc&3u) || pc/4>=slots) return 0;
    head=base[pc/4]; op=head&255u;
    if (op>=2*OP_COUNT) {
        at=head>>8;
        if (at>=extra) return 0;
        p=base+slots+at;
        if (op<3*OP_COUNT) {
            w[0]=op-2*OP_COUNT; w[1]=p[0]&UINT16_MAX; w[2]=w[3]=0; w[fe_pair_field(w[0])]=p[0]>>16;
        } else if (op==FE_TAG && extra-at>=2) {
            w[0]=p[0]&UINT16_MAX; w[1]=p[0]>>16; w[2]=p[1]&UINT16_MAX; w[3]=p[1]>>16;
        } else if (op==FE_TAG+1 && extra-at>=4) memcpy(w,p,4*sizeof(*w));
        else return 0;
    } else {
        w[0]=op; w[1]=(head>>8)&255u; w[2]=head>>16; w[3]=0;
        if (op<OP_COUNT) {w[3]=w[2]>>8; w[2]&=255u;} else w[0]-=OP_COUNT;
    }
    if (w[0]>=OP_COUNT) return 0;
    for (i=1;i<=3;++i) {
        unsigned shift=fe_scale(w,i); if (w[i]>(UINT32_MAX>>shift)) return 0; w[i]<<=shift;
    }
    return 1;
}
static size_t fe_inventory(rb_code *c,uint64_t forms[FE_FORMS]) {
    uint32_t pc,w[4],got[4],extra=0,at=0,slots=c->word_count/4,*base;
    for (pc=0;pc<c->word_count;pc+=4) {
        rb_code_fetch(c,pc,w); extra+=fe_extra(fe_fields(w));
    }
    base=malloc(((size_t)slots+extra)*sizeof(*base)); CHECK(base);
    for (pc=0;pc<c->word_count;pc+=4) {
        unsigned form; rb_code_fetch(c,pc,w); form=fe_fields(w); ++forms[form];
        base[pc/4]=fe_encode(form,w,base+slots,at); at+=fe_extra(form);
    }
    CHECK(at==extra);
    for (pc=0;pc<c->word_count;pc+=4) {
        rb_code_fetch(c,pc,w); CHECK(fe_fetch(base,slots,extra,pc,got) && !memcmp(w,got,sizeof(w)));
    }
    CHECK(!fe_fetch(base,slots,extra,c->word_count,got)); /* first tail word is not an entry */
    free(base); return ((size_t)slots+extra)*sizeof(*base);
}
static void fe_boundaries(void) {
    static const uint32_t inputs[][4]={
        {OP_ARRAY,255,255,255}, {OP_CONST,255,256,0}, {OP_JUMP,0,65535*4,0},
        {OP_BRANCH_FALSE,256,65536*4,0}, {OP_CONST,256,65535,0}, {OP_SET,65535,0,256},
        {OP_ARRAY,256,65535,255}, {OP_UNDEF,0,1,UINT32_MAX}
    };
    static const unsigned expected[]={FE_ABC,FE_AD,FE_AD,FE_WIDE32,FE_PAIR,FE_PAIR,FE_WIDE16,FE_WIDE32};
    uint32_t words[5],w[4],got[4]; unsigned i;
    for (i=0;i<sizeof(expected)/sizeof(*expected);++i) {
        unsigned form,extra; memcpy(w,inputs[i],sizeof(w)); form=fe_fields(w); CHECK(form==expected[i]);
        extra=fe_extra(form); words[0]=fe_encode(form,w,words+1,0);
        CHECK(fe_fetch(words,1,extra,0,got) && !memcmp(got,inputs[i],sizeof(got)));
        CHECK(!fe_fetch(words,1,extra,1,got) && !fe_fetch(words,1,extra,4,got));
        if (extra) CHECK(!fe_fetch(words,1,extra-1,0,got));
    }
}
