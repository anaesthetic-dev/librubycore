/* Private physical encoding. PCs address directory slots in four-logical-word
 * units. Tail offsets count physical uint32_t words from after the extent. */
#ifndef RB_CODE_FORCE_WIDE
#define RB_CODE_FORCE_WIDE 0
#endif
_Static_assert(3*OP_COUNT<=RB_I_WIDE16,"physical opcode ranges");
static inline unsigned rb_b_shift(uint32_t op,uint32_t d) {
    switch (op) {
    case OP_JUMP: case OP_BRANCH_TRUE: case OP_BRANCH_FALSE: case OP_DEFAULT: case OP_KEY_DEFAULT: case OP_PATTERN: return 2;
    case OP_LOOP_CONTROL: return d==RB_X_REDO ? 2 : 0;
    case OP_YIELD: case OP_SUPER: case OP_CLASS_EXT: case OP_DEF_EXT: case OP_PRIMITIVE: return 4;
    default: return 0;
    }
}
static inline void rb_insn_unscale(uint32_t w[4]) {
    if (w[0]==OP_SEND) w[3]<<=4;
    else if (w[0]>=OP_CLASS_EXT) w[2]<<=rb_b_shift(w[0],w[3]);
}
int rb_code_fetch_wide(const rb_code *c,uint32_t head,uint32_t w[4]);
/* Both nonzero results are successful fetches. Only ABC/AD slots can start
 * a native slice; a logical CONST can also come from a builder or WIDE tail. */
enum { RB_FETCH_INVALID, RB_FETCH_GENERAL, RB_FETCH_COMPACT };
static inline int rb_code_fetch(const rb_code *c,uint32_t pc,uint32_t w[4]) {
    uint32_t h,op;
    if (!c->words || ((pc|c->word_count)&3u) || pc>=c->word_count || (c->flags&C_WORD_MASK)==C_WORD_MASK) return RB_FETCH_INVALID;
    if (!(c->flags&C_WORD_MASK)) {memcpy(w,c->words+pc,4*sizeof(*w)); return RB_FETCH_GENERAL;}
    h=c->words[pc/4]; op=h&255u;
    if (op>=RB_I_PAIR) {
        /* Keep the compact operands eligible for registers. Only the WIDE
         * scratch buffer needs an address visible to the out-of-line decoder. */
        uint32_t wide[4];
        if (!rb_code_fetch_wide(c,h,wide)) return RB_FETCH_INVALID;
        memcpy(w,wide,sizeof(wide)); return RB_FETCH_GENERAL;
    }
    w[1]=(h>>8)&255u;
    if (op<RB_I_AD) {w[0]=op; w[2]=(h>>16)&255u; w[3]=h>>24;}
    else {w[0]=op-RB_I_AD; w[2]=h>>16; w[3]=0;}
    rb_insn_unscale(w); return RB_FETCH_COMPACT;
}
uint32_t rb_code_word(const rb_code *c,uint32_t i);
