/* Private physical encoding. PCs address directory slots in four-logical-word
 * units. Tail offsets count physical uint32_t words from after the extent. */
#ifndef RB_CODE_FORCE_WIDE
#define RB_CODE_FORCE_WIDE 0
#endif
_Static_assert(3*OP_COUNT<=RB_I_WIDE16 && RB_Q_LAST<RB_I_WIDE16,"physical opcode ranges");
static inline unsigned rb_b_shift(uint32_t op,uint32_t d) {
    static const uint8_t shift[OP_COUNT]={
        [OP_BRANCH_TRUE]=2,[OP_BRANCH_FALSE]=2,[OP_JUMP]=2,[OP_DEFAULT]=2,[OP_KEY_DEFAULT]=2,[OP_PATTERN]=2,
        [OP_YIELD]=4,[OP_SUPER]=4,[OP_CLASS_EXT]=4,[OP_DEF_EXT]=4,[OP_PRIMITIVE]=4
    };
    assert(op<OP_COUNT);
    return op==OP_LOOP_CONTROL && d==RB_X_REDO ? 2 : shift[op];
}
static inline void rb_insn_unscale(uint32_t w[4]) {
    if (w[0]==OP_SEND) w[3]<<=4;
    else if (w[0]>=OP_CLASS_EXT) w[2]<<=rb_b_shift(w[0],w[3]);
}
static inline unsigned rb_pair_third(uint32_t op) { return op==OP_GET || op==OP_SET; }
/* Both nonzero results are successful fetches. Only ABC/AD slots can start
 * a native slice; a logical CONST can also come from a builder or WIDE tail. */
enum { RB_FETCH_INVALID, RB_FETCH_GENERAL, RB_FETCH_COMPACT };
/* The directory is immutable during execution. A zero bound rejects every
 * PC at the normal fetch point, after charging the entry instruction. */
static inline uint32_t rb_code_limit(const rb_code *c) {
    return c->words && !(c->word_count&3u) && (c->flags&C_WORD_MASK)!=C_WORD_MASK ? c->word_count : 0;
}
static inline int rb_fetch_at(const rb_code *c,uint32_t pc,uint32_t limit,uint32_t w[4]) {
    uint32_t h,op; int form;
    if ((pc&3u) || pc>=limit) return RB_FETCH_INVALID;
    if (!(c->flags&C_WORD_MASK)) {memcpy(w,c->words+pc,4*sizeof(*w)); return RB_FETCH_GENERAL;}
    h=c->words[pc/4]; op=h&255u;
    if (op>=RB_Q_FIX_ADD && op<=RB_Q_LAST) {
        h=c->orig_words ? c->orig_words[pc/4] : ((h&~255u)|OP_SEND);
        op=h&255u;
    }
    if (op<RB_I_PAIR) {
        form=RB_FETCH_COMPACT;
        w[1]=(h>>8)&255u;
        if (op<RB_I_AD) {w[0]=op; w[2]=(h>>16)&255u; w[3]=h>>24;}
        else {w[0]=op-RB_I_AD; w[2]=h>>16; w[3]=0;}
    } else {
        uint32_t at=h>>8,extent; const uint32_t *tail;
        if (!(c->flags&C_WIDE)) return RB_FETCH_INVALID;
        tail=c->words+c->word_count/4; extent=*tail++;
        if (at>=extent) return RB_FETCH_INVALID;
        form=RB_FETCH_GENERAL;
        if (op==RB_I_WIDE16 && extent-at>=2) {
            uint32_t p=tail[at],q=tail[at+1];
            w[0]=p&UINT16_MAX;
            if ((c->h.flags&RB_CODE_SEALED) && w[0]>=RB_Q_FIX_ADD && w[0]<=RB_Q_FIX_GE) w[0]=OP_SEND;
            else if (w[0]>=OP_COUNT) return RB_FETCH_INVALID;
            w[1]=p>>16; w[2]=q&UINT16_MAX; w[3]=q>>16;
        } else if (op<3*OP_COUNT) {
            uint32_t p=tail[at];
            w[0]=op-RB_I_PAIR; w[1]=p&UINT16_MAX;
            if (rb_pair_third(w[0])) { w[2]=0; w[3]=p>>16; }
            else { w[2]=p>>16; w[3]=0; }
        } else if (op==RB_I_WIDE32 && extent-at>=4) {
            /* Only full records already contain logical offsets and sentinels. */
            memcpy(w,tail+at,4*sizeof(*w));
            return w[0]<OP_COUNT ? RB_FETCH_GENERAL : RB_FETCH_INVALID;
        } else return RB_FETCH_INVALID;
    }
    rb_insn_unscale(w); return form;
}
static inline int rb_code_fetch(const rb_code *c,uint32_t pc,uint32_t w[4]) {
    return rb_fetch_at(c,pc,rb_code_limit(c),w);
}
uint32_t rb_code_word(const rb_code *c,uint32_t i);
