/* Independent fixed-width instruction stencils. Each row describes one
 * complete bytecode operation. The five offsets name patch fields within
 * that row, zero means absent. All displacements are relative to rdi or
 * to a local label. No compiler, assembler or object file reader at runtime. */
typedef struct {
    uint8_t left, rhs, dst, fault, magic, size;
    uint8_t bytes[60];
} stencil;
enum { T_CONST, T_MOVE, T_CMP, T_CMP_K, T_ADD, T_ADD_K, T_SUB, T_SUB_K, T_MUL, T_MUL_K,
       T_MOD, T_MASK_MOD, T_SIGNED_MOD, T_ARG_MOD };
#define D32 0,0,0,0
#define D64 D32,D32
#define LOAD 0x48,0x8b,0x87,D32
#define RHS 0x48,0x8b,0x8f,D32
#define STORE 0x48,0x89,0x87,D32
#define OVERFLOW 0x0f,0x80,D32
#define STENCIL(l,r,d,f,m,...) {l,r,d,f,m,sizeof((uint8_t[]){__VA_ARGS__}),{__VA_ARGS__}}
static const stencil templates[] = {
    [T_CONST] = STENCIL(0,2,13,0,0, 0x48,0xb8,D64, STORE),
    [T_MOVE]  = STENCIL(3,0,10,0,0, LOAD, STORE),
    [T_CMP]   = STENCIL(3,10,0,0,0, LOAD, 0x48,0x3b,0x87,D32),
    [T_CMP_K] = STENCIL(3,9,0,0,0, LOAD, 0x48,0x3d,D32),
    [T_ADD]   = STENCIL(3,10,29,22,0, LOAD, RHS, 0x48,0xff,0xc9, 0x48,0x01,0xc8, OVERFLOW, STORE),
    [T_ADD_K] = STENCIL(3,9,22,15,0, LOAD, 0x48,0x05,D32, OVERFLOW, STORE),
    [T_SUB]   = STENCIL(3,10,29,22,0, LOAD, RHS, 0x48,0xff,0xc9, 0x48,0x29,0xc8, OVERFLOW, STORE),
    [T_SUB_K] = STENCIL(3,9,22,15,0, LOAD, 0x48,0x2d,D32, OVERFLOW, STORE),
    [T_MUL]   = STENCIL(3,13,36,26,0, LOAD, 0x48,0xff,0xc8, RHS, 0x48,0xd1,0xf9,
                        0x48,0x0f,0xaf,0xc1, OVERFLOW, 0x48,0xff,0xc0, STORE),
    [T_MUL_K] = STENCIL(3,13,29,19,0, LOAD, 0x48,0xff,0xc8, 0x48,0x69,0xc0,D32,
                        OVERFLOW, 0x48,0xff,0xc0, STORE),
    [T_MOD]   = STENCIL(3,38,53,19,25, LOAD, 0x48,0xd1,0xe8, 0x48,0x89,0xc1, 0x48,0xc1,0xe9,0x20,
                        0x0f,0x85,D32, 0x48,0xb9,D64, 0x48,0x0f,0xaf,0xc1,
                        0xb9,D32, 0x48,0xf7,0xe1, 0x48,0x8d,0x44,0x12,0x01, STORE),
    /* A power-of-two mask works over the full nonnegative Fixnum range. */
    [T_MASK_MOD] = STENCIL(3,18,25,12,0, LOAD, 0x48,0x85,0xc0, 0x0f,0x88,D32,
                          0x48,0x25,D32, STORE),
    [T_SIGNED_MOD] = STENCIL(3,10,55,22,0, LOAD, RHS, 0x48,0xd1,0xf8, 0x48,0xd1,0xf9,
                        0x0f,0x84,D32, 0x48,0x99, 0x48,0xf7,0xf9, 0x48,0x85,0xd2, 0x74,0x0b,
                        0x48,0x89,0xd0, 0x48,0x31,0xc8, 0x79,0x03, 0x48,0x01,0xca,
                        0x48,0x8d,0x44,0x12,0x01, STORE),
    [T_ARG_MOD] = STENCIL(3,0,38,19,0, LOAD, 0x48,0xd1,0xe8, 0x48,0x89,0xc1, 0x48,0xc1,0xe9,0x20,
                        0x0f,0x85,D32, 0x49,0x0f,0xaf,0xc3, 0x49,0xf7,0xe2,
                        0x48,0x8d,0x44,0x12,0x01, STORE)
};
#undef STENCIL
#undef OVERFLOW
#undef STORE
#undef RHS
#undef LOAD
#undef D64
#undef D32

size_t rb_jit_template_bytes(void) { return sizeof(templates); }

static void copy_patch(buffer *b, const operation *ins, int fixed, int32_t tag,
                       unsigned failure, unsigned divisor) {
    unsigned kind;
    uint32_t left = ins->left * 8u, dst = ins->dst * 8u, rhs = ins->right * 8u;
    switch (ins->op) {
    case OP_CONST: kind = T_CONST; break;
    case OP_MOVE: kind = T_MOVE; break;
    case RB_Q_FIX_LT_BF: case RB_Q_FIX_GT_BF:
        kind = fixed ? T_CMP_K : T_CMP;
        if (fixed) rhs = (uint32_t)tag;
        break;
    case RB_Q_FIX_ADD: case RB_Q_FIX_SUB:
        kind = (ins->op == RB_Q_FIX_ADD ? T_ADD : T_SUB) + fixed;
        if (fixed) rhs = (uint32_t)(tag - 1);
        break;
    case RB_Q_FIX_MUL:
        kind = fixed ? T_MUL_K : T_MUL;
        if (fixed) rhs = (uint32_t)((tag - 1) / 2);
        break;
    case RB_Q_FIX_MOD_K:
        kind = T_MOD; rhs = (uint32_t)(tag - 1) / 2;
        if (!(rhs & (rhs - 1))) { kind = T_MASK_MOD; rhs = 2 * rhs - 1; }
        break;
    case RB_Q_FIX_MOD: kind = (unsigned)ins->right + 1 == divisor ? T_ARG_MOD : T_SIGNED_MOD; break;
    default: b->failed = 1; return;
    }
    const stencil *t = &templates[kind];
    unsigned start = b->size;
    emit(b, t->bytes, t->size);
    if (b->failed) return;
    uint8_t *code = b->data + start;
    if (t->left) memcpy(code + t->left, &left, 4);
    if (kind == T_CONST) memcpy(code + t->rhs, &ins->literal, 8);
    else if (t->rhs) memcpy(code + t->rhs, &rhs, 4);
    if (t->dst) memcpy(code + t->dst, &dst, 4);
    if (t->fault) relocate(b, start + t->fault, failure);
    if (t->magic) {
        uint64_t magic = reciprocal(rhs);
        memcpy(code + t->magic, &magic, 8);
    }
}
