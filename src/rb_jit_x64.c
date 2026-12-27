/* Linux SysV AMD64 backend. Native regions have no external calls. No helper,
 * root, return address or code pointer escapes. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define RB_JIT_INTERNAL
#include "rb_internal.h"

#if RB_ENABLE_JIT && RB_JIT_X64
#include <sys/mman.h>
#include <unistd.h>

enum {
    L_RETURN = RB_JIT_INSNS + 1, L_GUARD, L_MISMATCH, L_FAILURE,
    L_VARIANT = L_FAILURE + RB_JIT_INSNS, L_MERGE = L_VARIANT + RB_JIT_TARGETS,
    LABELS = L_MERGE + RB_JIT_INLINE,
    MAX_RELOCS = RB_JIT_MAX_SLOTS + 3 * RB_JIT_INSNS + 8
};
enum { JMP = 0, JO = 0x80, JB = 0x82, JE = 0x84, JNE = 0x85, JS = 0x88,
       JL = 0x8c, JGE = 0x8d, JLE = 0x8e, JG = 0x8f };

/* Map architecture-independent RB_JCC_* codes to x86-64 0x0f 0x8x opcodes. */
static const uint8_t x64_cc[] = { 0, 0, JE, JNE, JL, JGE, JLE, JG };

typedef struct { uint16_t at, label; } relocation;
typedef struct {
    uint16_t labels[LABELS];
    uint8_t pending[RB_JIT_INSNS], reason[RB_JIT_INSNS];
    unsigned acc, saved; /* Short-lived aliases in rax and rdx within a block. */
    unsigned base; /* Zero except inside a statically inlined frame. */
    unsigned guard_tests, combined, forwarded;
    unsigned size, count, failed;
    uint8_t *data;
    relocation relocs[MAX_RELOCS];
} x64_buffer;

size_t rb_jit_arch_buffer_bytes(void) { return sizeof(x64_buffer); }

/* ============================================================================
 * 1. Linux W^X page mapping
 * ============================================================================ */

void *rb_jit_arch_publish(const void *code, size_t size, const void *tail, size_t tail_bytes) {
    if (size > RB_JIT_PAGE || tail_bytes > RB_JIT_PAGE - size ||
        sysconf(_SC_PAGESIZE) != RB_JIT_PAGE) return NULL;
    void *page = mmap(NULL, RB_JIT_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) return NULL;
    memcpy(page, code, size);
    memcpy((uint8_t *)page + RB_JIT_PAGE - tail_bytes, tail, tail_bytes);
    if (mprotect(page, RB_JIT_PAGE, PROT_READ | PROT_EXEC)) {
        munmap(page, RB_JIT_PAGE);
        return NULL;
    }
    return page;
}

void rb_jit_arch_unmap(void *page) {
    munmap(page, RB_JIT_PAGE);
}

/* ============================================================================
 * 2. Low-level x86-64 assembler, relocations and register helpers
 * ============================================================================ */

/* Forward references use checked, page-relative displacements. All sizes
 * are bounded before writing even when a candidate cannot fit a page. */
static void emit(x64_buffer *b, const void *bytes, unsigned n) {
    if (b->failed || n > RB_JIT_PAGE - b->size) { b->failed = 1; return; }
    memcpy(b->data + b->size, bytes, n);
    b->size += n;
}
#define PUT(b,...) do { const uint8_t bytes[] = {__VA_ARGS__}; emit((b),bytes,sizeof(bytes)); } while (0)
static void u32(x64_buffer *b, uint32_t x) { emit(b, &x, 4); }
static void u64(x64_buffer *b, uint64_t x) { emit(b, &x, 8); }
static void bind_label(x64_buffer *b, unsigned id) {
    b->labels[id] = (uint16_t)b->size;
}
static void relocate(x64_buffer *b, unsigned at, unsigned label) {
    if (b->count >= MAX_RELOCS || label >= LABELS || at + 4 > b->size) {
        b->failed = 1;
        return;
    }
    b->relocs[b->count++] = (relocation){(uint16_t)at, (uint16_t)label};
}
static void jump(x64_buffer *b, unsigned condition, unsigned label) {
    if (condition == JMP) PUT(b, 0xe9);
    else PUT(b, 0x0f, (uint8_t)condition);
    unsigned at = b->size;
    u32(b, 0);
    relocate(b, at, label);
}
static void local_call(x64_buffer *b, unsigned label) {
    PUT(b, 0xe8);
    u32(b, 0);
    relocate(b, b->size - 4, label);
}
static int resolve(x64_buffer *b) {
    if (b->failed) return 0;
    for (unsigned i = 0; i < b->count; ++i) {
        const relocation *fix = &b->relocs[i];
        uint32_t to = b->labels[fix->label];
        if (!to || to >= b->size) return 0;
        uint32_t disp = to - (fix->at + 4u);
        memcpy(b->data + fix->at, &disp, sizeof(disp));
    }
    return 1;
}

/* rdi = register window, esi = (completed backedges << 16) | steps.
 * rax, rcx, rdx are scratch. All registers are caller-saved on SysV AMD64. */
static void memory(x64_buffer *b, unsigned op, unsigned reg, unsigned slot) {
    unsigned d = (b->base + slot) * 8;
    if (d < 128) PUT(b, op, 0x47u | (reg << 3), d);
    else { PUT(b, op, 0x87u | (reg << 3)); u32(b, d); }
}
static void mem64(x64_buffer *b, unsigned op, unsigned reg, unsigned slot) {
    PUT(b, 0x48); memory(b, op, reg, slot);
}
static uint64_t reciprocal(uint32_t divisor) { return UINT64_MAX / divisor + 1; }

static void move_reg(x64_buffer *b, unsigned dst, unsigned src) {
    if (dst != src)
        PUT(b, 0x48u | ((src >> 3) << 2) | (dst >> 3), 0x89,
            0xc0u | ((src & 7u) << 3) | (dst & 7u));
}
static int source_reg(x64_buffer *b, const rb_jit_region *body, unsigned slot) {
    if (RB_JIT_REUSE_REGS && b->acc == slot) { ++b->forwarded; return 0; }
    if (RB_JIT_REUSE_REGS && b->saved == slot) { ++b->forwarded; return 2; }
    return body->pinned[slot] ? body->pinned[slot] : -1;
}
static void load_reg(x64_buffer *b, const rb_jit_region *body, unsigned reg, unsigned slot) {
    int source = source_reg(b, body, slot);
    if (source < 0) mem64(b, 0x8b, reg, slot);
    else move_reg(b, reg, (unsigned)source);
}

/* ============================================================================
 * 3. Loop codegen (direct, optional copy-and-patch stencils, object readers)
 * ============================================================================ */

static void guards(x64_buffer *b, const rb_jit_region *body) {
    unsigned tags = 0;
    for (unsigned i = 0; i < RB_JIT_MAX_SLOTS; ++i) {
        if (!jit_slot_has(&body->inputs, i)) continue;
        if (jit_slot_has(&body->proven, i)) { ++b->combined; continue; }
        if (jit_slot_has(&body->fixed, i)) {
            mem64(b, 0x81, 7, i); u32(b, (uint32_t)body->value[i]); /* cmp qword, imm32 */
            jump(b, JNE, jit_slot_has(&body->specialized, i) ? L_MISMATCH : L_GUARD);
        } else if (RB_JIT_MERGE_GUARDS) {
            /* AND of the tags is odd exactly when every input is a Fixnum. */
            unsigned reg = body->pinned[i];
            if (reg) PUT(b, 0x4c, tags ? 0x21 : 0x89, 0xc0u | ((reg - 8) << 3));
            else mem64(b, tags ? 0x23 : 0x8b, 0, i);
            ++tags;
            continue;
        } else {
            memory(b, 0xf6, 0, i); PUT(b, 1); /* test byte, 1 */
            jump(b, JE, L_GUARD);
        }
        ++b->guard_tests;
    }
    if (tags) {
        PUT(b, 0xa8, 1); /* test al,1 */
        jump(b, JE, L_GUARD);
        ++b->guard_tests;
        b->combined += tags - 1;
    }
    if (body->divisor) {
        /* A different positive divisor on every invocation is fine. Compute
         * ceil(2^64 / d) once per slice, with an unsigned 32-bit range guard
         * before the hardware divide. Keep d in r10 and the multiplier in r11. */
        mem64(b, 0x8b, 1, body->divisor - 1);
        PUT(b, 0x48,0xd1,0xe9, 0x48,0x83,0xf9,0x02); /* shr rcx,1; cmp rcx,2 */
        jump(b, JB, L_GUARD);
        PUT(b, 0x48,0x89,0xc8, 0x48,0xc1,0xe8,0x20);
        jump(b, JNE, L_GUARD);
        PUT(b, 0x49,0x89,0xca, 0x48,0xc7,0xc0,0xff,0xff,0xff,0xff,
               0x31,0xd2, 0x48,0xf7,0xf1, 0x4c,0x8d,0x58,0x01);
        b->guard_tests += 2;
    }
}

/* The only live values off the VM stack at an exit are these four slots.
 * Load before the first guard and commit on every return, including misses. */
static void pin(x64_buffer *b, rb_jit_region *body) {
    unsigned reg = 8;
    unsigned limit = body->divisor ? 10 :
        body->objects.shapes || body->objects.capture || body->objects.array ? 11 : 12;
    for (unsigned i = 0; i < RB_JIT_MAX_SLOTS && reg < limit; ++i) {
        if (!jit_slot_has(&body->inputs, i) || !jit_slot_has(&body->written, i)) continue;
        body->pinned[i] = (uint8_t)reg;
        PUT(b, 0x4c); memory(b, 0x8b, reg++ - 8, i);
    }
}
static void commit(x64_buffer *b, const rb_jit_region *body) {
    for (unsigned i = 0; i < RB_JIT_MAX_SLOTS; ++i) {
        if (!body->pinned[i]) continue;
        PUT(b, 0x4c); memory(b, 0x89, body->pinned[i] - 8, i);
    }
}

/* Direct encoding. A tag is 2*n + 1. Drop one tag for addition and
 * subtraction, or multiply 2*x by y and re-tag only after checking OF. */
static void direct(x64_buffer *b, const rb_jit_region *body, unsigned i, int fixed, int32_t tag) {
    const rb_jit_op *ins = &body->ops[i];
    unsigned op = ins->op, failure = L_FAILURE + i;
    unsigned left = ins->left, right = ins->right;
    if (fixed && (op == RB_Q_FIX_LT_BF || op == RB_Q_FIX_GT_BF)) {
        int source = source_reg(b, body, left);
        unsigned compact = tag >= INT8_MIN && tag <= INT8_MAX;
        unsigned cmp = compact ? 0x83 : 0x81;
        if (source < 0) mem64(b, cmp, 7, left);
        else PUT(b, 0x48 | (source >> 3), cmp, 0xf8 | (source & 7));
        if (compact) PUT(b, (uint8_t)tag);
        else u32(b, (uint32_t)tag);
        return;
    }
    /* Addition is commutative. Keep the most recent result in rax and
     * subtract its tag before adding the other operand directly. */
    int add = op == RB_Q_FIX_ADD && !fixed && left != right;
    if (RB_JIT_REUSE_REGS && add && right == b->acc) { left = ins->right; right = ins->left; }
    int reciprocal_arg = op == RB_Q_FIX_MOD && right + 1 == body->divisor;
    if (!fixed && !add && !reciprocal_arg && op != OP_CONST && op != OP_MOVE) load_reg(b, body, 1, right);
    if (op == OP_CONST) {
        if (ins->literal <= UINT32_MAX) { PUT(b, 0xb8); u32(b, (uint32_t)ins->literal); }
        else { PUT(b, 0x48,0xb8); u64(b, ins->literal); }
    } else load_reg(b, body, 0, left);
    switch (op) {
    case OP_CONST: case OP_MOVE:
        break;
    case RB_Q_FIX_LT_BF: case RB_Q_FIX_GT_BF:
        PUT(b, 0x48,0x39,0xc8);
        b->acc = ins->left;
        return; /* cmp rax, rhs */
    case RB_Q_FIX_ADD: case RB_Q_FIX_SUB:
        if (fixed) {
            int32_t k = tag - 1;
            if (k >= INT8_MIN && k <= INT8_MAX)
                PUT(b, 0x48,0x83, op == RB_Q_FIX_ADD ? 0xc0 : 0xe8, (uint8_t)k);
            else { PUT(b, 0x48, op == RB_Q_FIX_ADD ? 0x05 : 0x2d); u32(b, (uint32_t)k); }
        } else if (add) {
            int source = source_reg(b, body, right);
            PUT(b, 0x48,0xff,0xc8); /* dec rax */
            if (source < 0) mem64(b, 0x03, 0, right);
            else PUT(b, 0x48 | (source >> 3), 0x03, 0xc0 | (source & 7));
        } else {
            PUT(b, 0x48,0xff,0xc9, 0x48,op == RB_Q_FIX_ADD ? 0x01 : 0x29,0xc8);
        }
        jump(b, JO, failure);
        break;
    case RB_Q_FIX_MUL:
        if (fixed && jit_slot_has(&body->bounded_mul, i)) {
            /* 0 <= x < 2^30, |k| <= 2^30. Even the untagged product 2*x*k
             * fits. For k = 1 + scale, tagged(x*k) = tagged(x)*k - scale. */
            int32_t k = (tag - 1) / 2;
            b->reason[i] = 0;
            if (k == 2 || k == 3 || k == 5 || k == 9) {
                unsigned scale = k == 2 ? 0 : k == 3 ? 1 : k == 5 ? 2 : 3;
                PUT(b, 0x48,0x8d,0x44,scale << 6,(uint8_t)(1 - k));
                break;
            }
        }
        PUT(b, 0x48,0xff,0xc8); /* dec rax */
        if (fixed) {
            int32_t k = (tag - 1) / 2;
            if (k == 2) PUT(b, 0x48,0x01,0xc0); /* add rax,rax */
            else if (k >= INT8_MIN && k <= INT8_MAX) PUT(b, 0x48,0x6b,0xc0,(uint8_t)k);
            else { PUT(b, 0x48,0x69,0xc0); u32(b, (uint32_t)k); }
        } else {
            PUT(b, 0x48,0xd1,0xf9, 0x48,0x0f,0xaf,0xc1); /* sar rcx,1; imul rax,rcx */
        }
        if (b->reason[i]) jump(b, JO, failure);
        PUT(b, 0x48,0xff,0xc0); /* inc rax */
        break;
    case RB_Q_FIX_MOD:
        if (reciprocal_arg) {
            PUT(b, 0x48,0xd1,0xe8, 0x48,0x89,0xc1, 0x48,0xc1,0xe9,0x20);
            jump(b, JNE, failure);
            PUT(b, 0x49,0x0f,0xaf,0xc3, 0x49,0xf7,0xe2, 0x48,0x8d,0x44,0x12,0x01);
            b->saved = RB_NO_INDEX;
            break;
        }
        /* Signed division cannot overflow with a 63-bit dividend. The
         * hardware remainder follows the dividend. Ruby follows the divisor. */
        PUT(b, 0x48,0xd1,0xf8, 0x48,0xd1,0xf9); /* sar rax,1; sar rcx,1 */
        jump(b, JE, failure);
        PUT(b, 0x48,0x99, 0x48,0xf7,0xf9,        /* cqo; idiv rcx */
               0x48,0x85,0xd2, 0x74,0x0b,       /* test rdx,rdx; jz tag */
               0x48,0x89,0xd0, 0x48,0x31,0xc8,  /* mov rax,rdx; xor rax,rcx */
               0x79,0x03, 0x48,0x01,0xca,       /* jns tag; add rdx,rcx */
               0x48,0x8d,0x44,0x12,0x01);       /* tag: lea rax,[rdx+rdx+1] */
        b->saved = RB_NO_INDEX;
        break;
    case RB_Q_FIX_MOD_K: {
        uint32_t k = (uint32_t)(tag - 1) / 2;
        if (!(k & (k - 1))) {
            /* The tag bit is also the low bit of the mask. */
            PUT(b, 0x48,0x85,0xc0); /* test rax,rax */
            jump(b, JS, failure);
            PUT(b, 0x48,0x25); u32(b, 2u * k - 1u);
            break;
        }
        /* Match the VM's non-negative uint32 remainder fast path. */
        PUT(b, 0x48,0xd1,0xe8, 0x48,0x89,0xc1, 0x48,0xc1,0xe9,0x20);
        jump(b, JNE, failure);
        PUT(b, 0x48,0xb9); u64(b, reciprocal(k));
        PUT(b, 0x48,0x0f,0xaf,0xc1, 0xb9); u32(b, k);
        PUT(b, 0x48,0xf7,0xe1, 0x48,0x8d,0x44,0x12,0x01);
        b->saved = RB_NO_INDEX;
        break;
    }
    default: b->failed = 1; return;
    }
    b->acc = ins->dst;
    if (b->saved == ins->dst) b->saved = RB_NO_INDEX;
    if (jit_slot_has(&body->omit_store, i)) return;
    if (body->pinned[ins->dst]) move_reg(b, body->pinned[ins->dst], 0);
    else {
        mem64(b, 0x89, 0, ins->dst);
        /* Keep one independent temporary across a neighbouring operation. */
        if (RB_JIT_REUSE_REGS && i + 2 < body->length && (body->ops[i+2].left == ins->dst ||
                                    body->ops[i+2].right == ins->dst)) {
            move_reg(b, 2, 0);
            b->saved = ins->dst;
        }
    }
}

#if RB_JIT_TEMPLATES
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

static void copy_patch(x64_buffer *b, const rb_jit_op *ins, int fixed, int32_t tag,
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
#else
size_t rb_jit_template_bytes(void) { return 0; }
#endif

static void add_steps(x64_buffer *b, unsigned steps) {
    if (!steps) return;
    if (steps <= INT8_MAX) PUT(b, 0x83,0xc6,steps);
    else { PUT(b, 0x81,0xc6); u32(b, steps); }
}

_Static_assert(offsetof(rb_table,shaped_values) + RB_INLINE_FIELDS * 8 <= 128, "disp8 fields");

/* r11 points at loop_inputs for the entire slice. Keep the receiver/table
 * in rdx and the current expression in rax. No caller slot changes until
 * all guards on the original operation have succeeded. */
static void receiver_guard(x64_buffer *b, const rb_jit_region *body, unsigned i,
                           unsigned type, unsigned klass) {
    load_reg(b, body, 2, body->ops[i].right);
    PUT(b, 0x48,0x85,0xd2);
    jump(b, JE, L_FAILURE + i);
    PUT(b, 0xf6,0xc2,0x07);
    jump(b, JNE, L_FAILURE + i);
    PUT(b, 0x80,0x7a,offsetof(rb_header,type),type);
    jump(b, JNE, L_FAILURE + i);
    PUT(b, 0x48,0x8b,0x42,offsetof(rb_header,klass));
    b->guard_tests += 3;
    if (klass != RB_NO_INDEX) {
        PUT(b, 0x49,0x3b,0x43,klass);
        jump(b, JNE, L_FAILURE + i);
        ++b->guard_tests;
    }
}

static void emit_terms(x64_buffer *b, const rb_jit_region *body, unsigned i, unsigned index) {
    const rb_jit_op *ins = &body->ops[i];
    unsigned failure = L_FAILURE + i;
    const rb_jit_inline_method *m = &body->methods[index];
    for (unsigned j = 0; j < m->n; ++j) {
        const rb_jit_term *t = &m->terms[j];
        unsigned reg = j != 0;
        if (t->kind == RB_JIT_TERM_ARG) load_reg(b, body, reg, ins->left);
        else if (t->kind == RB_JIT_TERM_CONST) {
            PUT(b, 0x48,0xc7,0xc0 + reg); u32(b, (uint32_t)t->value);
        } else {
            PUT(b, 0x48,0x8b,0x42 + 8 * reg,offsetof(rb_table,shaped_values) + 8 * t->slot);
            if (m->n != 1 || !jit_slot_has(&body->opaque, ins->dst)) {
                PUT(b, 0xf6,0xc0 + reg,1);
                jump(b, JE, failure);
                ++b->guard_tests;
            }
        }
        if (!j) continue;
        if (t->op == RB_Q_FIX_MUL) {
            PUT(b, 0x48,0xff,0xc8, 0x48,0xd1,0xf9, 0x48,0x0f,0xaf,0xc1);
            jump(b, JO, failure);
            PUT(b, 0x48,0xff,0xc0);
        } else {
            PUT(b, 0x48,0xff,0xc9, 0x48,t->op == RB_Q_FIX_ADD ? 0x01 : 0x29,0xc8);
            jump(b, JO, failure);
        }
    }
    PUT(b, 0x41,0xfe,0x43,offsetof(loop_inputs,counts) + index);
}

static void emit_reader(x64_buffer *b, const rb_jit_region *body, unsigned i) {
    unsigned first = (unsigned)body->ops[i].literal, failure = L_FAILURE + i;
    const rb_jit_inline_method *m = &body->methods[first];
    unsigned group = m->group, end = first + m->variants;
    receiver_guard(b, body, i, RB_T_OBJECT,
                   m->variants == 1 ? offsetof(loop_inputs,klass) + 8 * first : RB_NO_INDEX);
    PUT(b, 0x48,0x8b,0x52,offsetof(rb_header,ivars), 0x48,0x85,0xd2);
    jump(b, JE, failure);
    PUT(b, 0xf6,0x42,offsetof(rb_header,flags),RB_TABLE_SHAPED);
    jump(b, JE, failure);
    PUT(b, 0x48,0x8b,0x4a,offsetof(rb_table,shape), 0x49,0x3b,0x4b,offsetof(loop_inputs,shape) + 8 * group);
    jump(b, JNE, failure);
    b->guard_tests += 3;
    if (m->variants == 1) {
        emit_terms(b, body, i, first);
        return;
    }
    /* All alternatives use the same guarded layout. Class pointers are
     * refreshed by the C runner and never appear in executable memory. */
    PUT(b, 0x48,0x85,0xc0);
    jump(b, JE, failure);
    ++b->guard_tests;
    for (unsigned j = first; j < end; ++j) {
        PUT(b, 0x49,0x3b,0x43,offsetof(loop_inputs,klass) + 8 * j);
        jump(b, j + 1 < end ? JE : JNE, j + 1 < end ? L_VARIANT + j : failure);
        ++b->guard_tests;
    }
    for (unsigned j = end; j-- > first;) {
        bind_label(b, L_VARIANT + j);
        emit_terms(b, body, i, j);
        add_steps(b, body->methods[j].steps);
        if (j != first) jump(b, JMP, L_MERGE + group);
    }
    bind_label(b, L_MERGE + group);
}

static void emit_object(x64_buffer *b, const rb_jit_region *body, unsigned i) {
    const rb_jit_op *ins = &body->ops[i];
    unsigned op = ins->op, failure = L_FAILURE + i;
    b->saved = b->acc = RB_NO_INDEX;
    if (op == RB_Q_SEND_RUBY) emit_reader(b, body, i);
    else if (op == OP_IVAR_GET || op == OP_IVAR_SET) {
        unsigned off = offsetof(rb_table,shaped_values) + 8 * (unsigned)ins->literal;
        PUT(b, 0x49,0x8b,0x53,offsetof(loop_inputs,ivars));
        if (op == OP_IVAR_SET) {
            load_reg(b, body, 0, ins->left);
            PUT(b, 0x48,0x89,0x42,off);
            b->reason[i] = 0;
            b->acc = ins->left;
            return;
        }
        PUT(b, 0x48,0x8b,0x42,off);
    } else if (op == OP_GET) {
        PUT(b, 0x49,0x8b,0x43,offsetof(loop_inputs,capture));
    } else {
        receiver_guard(b, body, i, RB_T_ARRAY, offsetof(loop_inputs,array));
        PUT(b, 0x8b,0x42,offsetof(rb_array,length));
        if (op == RB_Q_ARR_AT) {
            load_reg(b, body, 1, ins->left);
            PUT(b, 0x48,0xd1,0xf9, 0x48,0x39,0xc1);
            jump(b, JB ^ 1, failure);
            PUT(b, 0x48,0x8b,0x52,offsetof(rb_array,items), 0x48,0x8b,0x04,0xca);
            ++b->guard_tests;
        } else PUT(b, 0x48,0x8d,0x44,0x00,0x01);
    }
    if (op != RB_Q_SEND_RUBY && op != RB_Q_ARR_LEN && !jit_slot_has(&body->opaque, ins->dst)) {
        PUT(b, 0xa8,1);
        jump(b, JE, failure);
        ++b->guard_tests;
    }
    b->acc = ins->dst;
    if (body->pinned[ins->dst]) move_reg(b, body->pinned[ins->dst], 0);
    else mem64(b, 0x89, 0, ins->dst);
}

static void leave(x64_buffer *b, unsigned pc, unsigned reason) {
    PUT(b, 0xb8); u32(b, pc | (reason << 16));
    jump(b, JMP, L_RETURN);
}

/* Count once per basic block. On a failed guard the out-of-line exit adds
 * only the successful prefix, then resumes the untouched failing instruction. */
int rb_jit_arch_emit_loop(rb_jit_region *body, unsigned mode, uint8_t *out_code,
                          rb_jit_emit_stats *stats) {
    x64_buffer out;
    x64_buffer *b = &out;
    memset(b, 0, offsetof(x64_buffer, relocs));
    b->data = out_code;
    unsigned pending = 0;
    PUT(b, 0xf3,0x0f,0x1e,0xfa);
    if (body->objects.shapes || body->objects.array || body->objects.capture)
        PUT(b, 0x49,0x89,0xf3); /* r11 = transient input vector */
    PUT(b, 0x31,0xf6);
    if (mode == RB_JIT_DIRECT) pin(b, body);
    guards(b, body);
    for (unsigned i = 0; i < body->length; ++i) {
        const rb_jit_op *ins = &body->ops[i];
        if (!body->reached[i]) continue;
        unsigned op = ins->op;
        if (body->label[i]) {
            b->acc = b->saved = RB_NO_INDEX;
            add_steps(b, pending);
            pending = 0;
            bind_label(b, i);
        }
        if (op == OP_JUMP) {
            if (ins->target) {
                add_steps(b, pending + 1);
                jump(b, JMP, ins->target);
            } else {
                /* Bound time between interpreter polls even for infinite loops. */
                add_steps(b, (1u << 16) + pending + 1);
                PUT(b, 0x81,0xfe); u32(b, RB_JIT_MAX_TRIPS << 16); /* cmp esi, budget */
                jump(b, JB, 0);
                leave(b, 0, RB_JIT_POLL);
            }
            pending = 0;
            continue;
        }
        if (op == OP_GET || op == OP_IVAR_GET || op == OP_IVAR_SET ||
            op == RB_Q_SEND_RUBY || op == RB_Q_ARR_AT || op == RB_Q_ARR_LEN) {
            b->pending[i] = (uint8_t)pending;
            b->reason[i] = RB_JIT_GUARD;
            emit_object(b, body, i);
            ++pending;
            if (op == RB_Q_SEND_RUBY && body->methods[ins->literal].variants == 1)
                pending += body->methods[ins->literal].steps;
            continue;
        }
        int compare = ins->condition != 0;
        if (compare) {
            add_steps(b, pending + 2); /* SEND and its fused branch */
            pending = 0;
        } else if (op != OP_MOVE && op != OP_CONST) {
            b->pending[i] = (uint8_t)pending;
            b->reason[i] = op == RB_Q_FIX_MOD_K || op == RB_Q_FIX_MOD ? RB_JIT_GUARD : RB_JIT_OVERFLOW;
        }
        int fixed = op != RB_Q_FIX_MOD && jit_slot_has(&body->fixed, ins->right);
        int32_t tag = body->value[ins->right];
#if RB_JIT_TEMPLATES
        if (mode == RB_JIT_COPY) copy_patch(b, ins, fixed, tag, L_FAILURE + i, body->divisor);
        else
#endif
        direct(b, body, i, fixed, tag);
        if (compare) {
            if (ins->predicate) {
                PUT(b, 0xb8); u32(b, RB_FALSE);
                PUT(b, 0xb9); u32(b, RB_TRUE);
                PUT(b, 0x0f, x64_cc[ins->predicate] - 0x40, 0xc1); /* cmovcc eax,ecx */
                mem64(b, 0x89, 0, ins->dst);
                b->acc = RB_NO_INDEX;
            }
            if (ins->paths == RB_JIT_PATH_BOTH) jump(b, x64_cc[ins->condition], ins->target);
            else {
                /* The send and branch have both executed. Resume at their
                 * cold successor, never at the comparison or its predecessor. */
                b->reason[i] = RB_JIT_SIDE;
                jump(b, x64_cc[ins->condition ^ (ins->paths == RB_JIT_PATH_TAKEN)], L_FAILURE + i);
                if (ins->paths == RB_JIT_PATH_TAKEN) jump(b, JMP, ins->target);
            }
            ++i;
        } else ++pending;
    }
    bind_label(b, body->length);
    leave(b, body->length, RB_JIT_DONE);
    bind_label(b, L_GUARD);
    leave(b, 0, RB_JIT_GUARD);
    for (unsigned i = 0; i < RB_JIT_MAX_SLOTS / 64; ++i) {
        if (!body->specialized.words[i]) continue;
        bind_label(b, L_MISMATCH);
        leave(b, 0, RB_JIT_MISMATCH);
        break;
    }
    for (unsigned i = 0; i < body->length; ++i) {
        if (!b->reason[i]) continue;
        bind_label(b, L_FAILURE + i);
        add_steps(b, b->pending[i]);
        unsigned resume = i;
        if (b->reason[i] == RB_JIT_SIDE)
            resume = body->ops[i].paths == RB_JIT_PATH_TAKEN ? i + 2 : body->ops[i].target;
        leave(b, resume, b->reason[i]);
    }
    bind_label(b, L_RETURN);
    if (mode == RB_JIT_DIRECT) commit(b, body);
    PUT(b, 0x48,0xc1,0xe6,0x20, 0x48,0x09,0xf0, 0xc3); /* shl rsi,32; or rax,rsi; ret */
    if (!resolve(b)) return 0;
    *stats = (rb_jit_emit_stats){b->size, b->guard_tests, b->combined, b->forwarded};
    return 1;
}

/* ============================================================================
 * 4. Call-graph, yield-schedule and iterator-batch codegen
 * ============================================================================ */

/* SysV: rdi points at a dead window in the fiber, rsi at call_work.
 * r8d counts bytecodes, r9d limits total calls, r10d limits depth, r11 is
 * the end of the register area (minus VM padding). rax/rcx/rdx are scratch.
 * Each internal call returns normally even on a guard exit. */
static void emit_node(x64_buffer *b, rb_jit_call_ir *g, unsigned index);

/* A small immutable sequence replaces just the producer's control flow.
 * Calls still run the real block with fresh locals. The caller inputs are
 * checked even though they matched the seed template during compilation. */
static void emit_schedule(x64_buffer *b, rb_jit_call_ir *g, unsigned first) {
    const rb_jit_yield_schedule *q = &g->schedule;
    unsigned window = g->plan.wrapper ? g->caller->code->register_count : 0;
    for (unsigned j = 0; j < g->plan.argc; ++j) {
        mem64(b, 0x81, 7, first + j); u32(b, (uint32_t)g->args[j]);
        jump(b, JNE, L_FAILURE);
    }
    PUT(b, 0x41,0xb8); u32(b, q->steps + (q->branches ? 0 : q->block_steps * q->count));
    if (!g->plan.iterator) {
        PUT(b, 0xc7,0x46,offsetof(call_work,counts)); u32(b, q->calls);
    }
    for (unsigned i = 1; i < g->plan.bodies; ++i) {
        PUT(b, 0xc7,0x46,offsetof(call_work,counts) + 4 * i);
        u32(b, i + 1 == g->plan.wrapper ? 1 : q->counts[i] * q->count);
    }
    /* With no internal calls, r9d is the iteration index and r10/r11
     * carry two lexical inputs across yields. Only publish on success. */
    for (unsigned i = 0; i < g->plan.locals && i < 2; ++i) {
        PUT(b, 0x4c,0x8b,0x56 + 8 * i,i * 8);
        if (q->fix_captures & jit_slot_bit(i)) {
            PUT(b, 0x41,0xf6,0xc2 + i,1);
            jump(b, JE, L_FAILURE);
            ++b->guard_tests;
        }
    }
    PUT(b, 0x45,0x31,0xc9);
    bind_label(b, 0);
    if (g->plan.iterator == ITER_INDEX) {
        PUT(b, 0x48,0x8b,0x46,offsetof(call_work,first), 0x4a,0x8d,0x04,0x48);
    } else if (g->plan.iterator) {
        PUT(b, 0x48,0x8b,0x46,offsetof(call_work,items), 0x4a,0x8b,0x04,0xc8, 0xa8,1);
        jump(b, JE, L_FAILURE);
        ++b->guard_tests;
    } else if (q->scale) {
        PUT(b, 0x4a,0x8d,0x04,0x0d | (q->scale << 6)); /* lea first(,r9,scale),rax */
        u32(b, (uint32_t)q->values[0]);
    } else {
        PUT(b, 0x48,0x8d,0x05); u32(b, 0);
        relocate(b, b->size - 4, L_RETURN);
        PUT(b, 0x4a,0x8b,0x04,0xc8);
    }
    b->base += window;
    mem64(b, 0x89, 0, 0);
    emit_node(b, g, g->plan.block - 1);
    b->base -= window;
    bind_label(b, L_GUARD);
    if (g->plan.iterator == ITER_MAP)
        PUT(b, 0x48,0x8b,0x56,offsetof(call_work,output), 0x4a,0x89,0x04,0xca);
    PUT(b, 0x41,0xff,0xc1, 0x41,0x83,0xf9,q->count);
    jump(b, JB, 0);
    for (unsigned i = 0; i < g->plan.locals && i < 2; ++i) {
        if (g->plan.local[i].write) PUT(b, 0x4c,0x89,0x56 + 8 * i,i * 8);
    }
}

static void call_steps(x64_buffer *b, unsigned count) {
    if (count) PUT(b, 0x41,0x83,0xc0,count); /* add r8d, imm8 */
}

static void check_fix(x64_buffer *b, uint32_t *known, unsigned slot) {
    if (*known & jit_slot_bit(slot)) return;
    if (RB_JIT_REUSE_REGS && b->acc == slot) PUT(b, 0xa8); /* test al,1 */
    else memory(b, 0xf6, 0, slot);
    PUT(b, 1);
    jump(b, JE, L_FAILURE);
    *known |= jit_slot_bit(slot);
    ++b->guard_tests;
}

static void emit_child(x64_buffer *b, rb_jit_call_ir *g, const rb_jit_call_node *fn, unsigned k) {
    const rb_jit_op *ins = &g->body.ops[k];
    const rb_jit_call_insn *info = &g->info[k];
    const rb_jit_call_node *child = &g->nodes[info->child];
    unsigned slots = fn->code->register_count;
    if (ins->op == RB_Q_SEND_PROC) {
        mem64(b, 0x8b, 0, info->receiver);
        PUT(b, 0x48,0x3b,0x46,offsetof(call_work,callback));
        jump(b, JNE, L_FAILURE);
    }
    if (!g->plan.depth) {
        PUT(b, 0x41,0xff,0xca); /* dec r10d */
        jump(b, JE, L_FAILURE);
        mem64(b, 0x8d, 0, slots + child->code->register_count);
        PUT(b, 0x49,0x39,0xc3); /* cmp r11, rax */
        jump(b, JB, L_FAILURE);
    }
    for (unsigned j = 0; j < ins->right; ++j) {
        mem64(b, 0x8b, 0, ins->left + j);
        mem64(b, 0x89, 0, slots + j);
    }
    if (g->plan.depth) {
        b->base += slots;
        emit_node(b, g, info->child);
        b->base -= slots;
        return;
    }
    PUT(b, 0x48,0x81,0xc7); u32(b, slots * 8);
    local_call(b, child->start);
    PUT(b, 0x48,0x81,0xef); u32(b, slots * 8);
    PUT(b, 0x41,0xff,0xc2, 0x48,0x83,0xf8,RB_UNDEF);
    jump(b, JE, L_FAILURE);
    if (info->width == 3) {
        mem64(b, 0xc7, 0, ins->left + ins->right);
        u32(b, RB_NIL);
    }
}

static void emit_node(x64_buffer *b, rb_jit_call_ir *g, unsigned index) {
    const rb_jit_call_node *fn = &g->nodes[index];
    const rb_code *code = fn->code;
    rb_jit_region *body = &g->body;
    uint32_t constants = 0, known = 0;
    int wrapper = index + 1 == g->plan.wrapper;
    int callback = g->plan.depth && index + 1 == g->plan.block;
    uint32_t guarded = callback ? g->schedule.fix_captures : 0;
    if (!g->plan.depth) {
        bind_label(b, fn->start);
        PUT(b, 0x41,0xff,0xc9);
        jump(b, JS, L_FAILURE);
        PUT(b, 0xff,0x46,offsetof(call_work,counts) + 4 * index);
    }
    for (unsigned j = 0; j < code->register_count; ++j) {
        rb_value value = code->init_regs[j];
        if (!(fn->written & jit_slot_bit(j)) && rb_is_fixnum(value)) constants |= jit_slot_bit(j);
        if (!(fn->initial & jit_slot_bit(j))) continue;
        if (rb_is_heap(value) || rb_is_symbol(value) || rb_is_sblock(value) || value == RB_UNDEF) {
            b->failed = 1;
            return;
        }
        if ((rb_value)(int64_t)(int32_t)value == value) {
            mem64(b, 0xc7, 0, j); u32(b, (uint32_t)value);
        } else {
            PUT(b, 0x48,0xb8); u64(b, value);
            mem64(b, 0x89, 0, j);
        }
    }
    unsigned pending = 0;
    known = constants;
    if (callback) known |= jit_slot_bit(0);
    b->saved = b->acc = RB_NO_INDEX;
    for (unsigned k = fn->start; k < fn->end; k += g->info[k].width) {
        rb_jit_op *ins = &body->ops[k];
        unsigned op = ins->op, left = ins->left, right = ins->right, dst = ins->dst;
        if (body->label[k]) {
            call_steps(b, pending);
            pending = 0;
            bind_label(b, k);
            b->acc = RB_NO_INDEX;
            known = constants | (callback && g->schedule.small_input);
        }
        if (!g->plan.depth || (g->schedule.branches && !wrapper)) pending += g->info[k].steps;
        switch (op) {
        case OP_BREAK: case OP_RETURN:
            /* Invoke the unwinder in the original frame with all captures
             * and array contents as they were at the start of this batch. */
            jump(b, JMP, L_FAILURE);
            continue;
        case OP_BRANCH_TRUE: case OP_BRANCH_FALSE:
            call_steps(b, pending);
            pending = 0;
            load_reg(b, body, 0, left);
            _Static_assert((RB_NIL ^ RB_FALSE) == 8 && (RB_FALSE & 8), "truth test");
            PUT(b, 0x48,0x83,0xc8,8, 0x48,0x83,0xf8,RB_FALSE);
            jump(b, x64_cc[ins->condition], ins->target);
            b->acc = RB_NO_INDEX;
            continue;
        case OP_FINISH:
            call_steps(b, pending);
            pending = 0;
            load_reg(b, body, 0, left);
            if (!g->plan.depth) PUT(b, 0xc3);
            else if (k + 1 != fn->end) jump(b, JMP, L_GUARD);
            continue;
        case OP_GET:
            if (g->plan.depth && !wrapper && left < 2) move_reg(b, 0, left + 10);
            else PUT(b, 0x48,0x8b,0x46,left * 8);
            break;
        case OP_SET:
            /* An input guard can cover all iterations only if writes
             * preserve the tag as well. Otherwise roll back the region. */
            if (guarded & jit_slot_bit(right)) check_fix(b, &known, left);
            load_reg(b, body, 0, left);
            if (g->plan.depth && !wrapper && right < 2) move_reg(b, right + 10, 0);
            else PUT(b, 0x48,0x89,0x46,right * 8);
            b->acc = left;
            continue;
        case OP_IVAR_GET: {
            PUT(b, 0x48,0x8b,0x46,offsetof(call_work,ivars));
            unsigned off = offsetof(rb_table,shaped_values) + 8 * left;
            if (off < 128) PUT(b, 0x48,0x8b,0x40,off);
            else { PUT(b, 0x48,0x8b,0x80); u32(b, off); }
            break;
        }
        case OP_PROC: {
            for (unsigned j = 0; j < g->plan.locals; ++j) {
                const call_local *v = &g->plan.local[j];
                if (v->depth != 1) continue;
                mem64(b, 0x8b, 2, v->slot);
                PUT(b, 0x48,0x89,0x56,j * 8);
            }
            emit_schedule(b, g, left);
            for (unsigned j = 0; j < g->plan.locals; ++j) {
                const call_local *v = &g->plan.local[j];
                if (v->depth != 1 || !v->write) continue;
                PUT(b, 0x48,0x8b,0x56,j * 8);
                mem64(b, 0x89, 2, v->slot);
            }
            mem64(b, 0xc7, 0, left + right); u32(b, RB_NIL);
            known = constants;
            break;
        }
        case OP_YIELD: case RB_Q_SEND_RUBY: case RB_Q_SEND_PROC:
            emit_child(b, g, fn, k);
            if (g->info[k].width == 3) known &= ~jit_slot_bit(left + right);
            break;
        case OP_CONST: case OP_MOVE: {
            int integer = op == OP_CONST ? rb_is_fixnum(ins->literal) : !!(known & jit_slot_bit(left));
            direct(b, body, k, 0, 0);
            if (integer) known |= jit_slot_bit(dst);
            else known &= ~jit_slot_bit(dst);
            continue;
        }
        case RB_Q_FIX_DIV_POW2: case RB_Q_FIX_MOD_POW2:
            check_fix(b, &known, left);
            load_reg(b, body, 0, left);
            PUT(b, 0x48,0x85,0xc0);
            jump(b, JS, L_FAILURE);
            if (op == RB_Q_FIX_DIV_POW2) {
                PUT(b, 0x48,0xc1,0xe8,right, 0x48,0x83,0xc8,0x01);
            } else {
                PUT(b, 0x48,0x25); u32(b, right);
            }
            known |= jit_slot_bit(dst);
            if (!jit_slot_has(&body->omit_store, k)) mem64(b, 0x89, 0, dst);
            b->acc = dst;
            continue;
        default: {
            check_fix(b, &known, left);
            check_fix(b, &known, right);
            rb_value v = code->init_regs[right];
            int fixed = (constants & jit_slot_bit(right)) && (rb_value)(int64_t)(int32_t)v == v;
            if (op == RB_Q_FIX_MOD_K && (!fixed || (int32_t)v < 3))
                ins->op = RB_Q_FIX_MOD;
            if (ins->op == RB_Q_FIX_MOD) fixed = 0;
            if (ins->condition) {
                call_steps(b, pending);
                pending = 0;
            }
            b->reason[k] = RB_JIT_OVERFLOW;
            if (op == RB_Q_FIX_MUL && callback && !left && g->schedule.small_input)
                jit_slot_mark(&body->bounded_mul, k);
            direct(b, body, k, fixed, (int32_t)v);
            if (ins->predicate) {
                PUT(b, 0xb8); u32(b, RB_FALSE);
                PUT(b, 0xb9); u32(b, RB_TRUE);
                PUT(b, 0x0f,x64_cc[ins->predicate] - 0x40,0xc1);
                mem64(b, 0x89, 0, dst);
                b->acc = RB_NO_INDEX;
                known &= ~jit_slot_bit(dst);
            }
            if (ins->condition) jump(b, x64_cc[ins->condition], ins->target);
            else if (!ins->predicate) known |= jit_slot_bit(dst);
            continue;
        }
        }
        known &= ~jit_slot_bit(dst);
        if (op == OP_GET && (guarded & jit_slot_bit(left))) known |= jit_slot_bit(dst);
        if (!jit_slot_has(&body->omit_store, k)) mem64(b, 0x89, 0, dst);
        b->acc = dst;
    }
}

int rb_jit_arch_emit_call(rb_jit_call_ir *ir, uint8_t *out_code, rb_jit_emit_stats *stats) {
    x64_buffer out;
    x64_buffer *b = &out;
    memset(b, 0, offsetof(x64_buffer, relocs));
    b->data = out_code;
    PUT(b, 0xf3,0x0f,0x1e,0xfa); /* endbr64 */
    if (ir->scheduled) {
        if (ir->plan.wrapper) emit_node(b, ir, ir->plan.wrapper - 1);
        else emit_schedule(b, ir, 0);
    } else {
        PUT(b, 0x45,0x31,0xc0, 0x41,0xb9); u32(b, CALL_BUDGET);
        PUT(b, 0x41,0x89,0xca, 0x49,0x89,0xd3); /* r10d = ecx, r11 = rdx */
        local_call(b, 0);
    }
    PUT(b, 0x44,0x89,0x46,offsetof(call_work,steps), 0xc3);
    if (!ir->plan.depth) for (unsigned i = 0; i < ir->plan.bodies; ++i) emit_node(b, ir, i);
    for (unsigned i = 0; i < ir->count; ++i) bind_label(b, L_FAILURE + i);
    PUT(b, 0xb8); u32(b, RB_UNDEF); PUT(b, 0xc3);
    if (ir->plan.depth && !ir->plan.iterator && !ir->schedule.scale) {
        bind_label(b, L_RETURN);
        emit(b, ir->schedule.values, ir->schedule.count * sizeof(rb_value));
    }
    if (!resolve(b)) return 0;
    *stats = (rb_jit_emit_stats){b->size, b->guard_tests, b->combined, b->forwarded};
    return 1;
}
#endif
