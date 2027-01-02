/* Linux SysV AMD64 backend. Only safepoint regions call leaf helpers.
 * No helper, root, return address or code pointer escapes. */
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

/* ============================================================================
 * 1. Linux W^X page mapping
 * ============================================================================ */

void *rb_jit_arch_alloc_page(void) {
    if (sysconf(_SC_PAGESIZE) != RB_JIT_PAGE) return NULL;
    void *page = mmap(NULL, RB_JIT_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return page == MAP_FAILED ? NULL : page;
}

int rb_jit_arch_seal_page(void *page, int writable) {
    return mprotect(page, RB_JIT_PAGE, writable ? (PROT_READ | PROT_WRITE) : (PROT_READ | PROT_EXEC)) == 0;
}

void rb_jit_arch_unmap(void *page) {
    munmap(page, RB_JIT_PAGE);
}

/* ============================================================================
 * 2. Low-level x86-64 assembler, relocations and register helpers
 * ============================================================================ */

/* Forward references use checked, page-relative displacements. All sizes
 * are bounded before writing even when a candidate cannot fit a page. */
static RB_NOINLINE void emit(x64_buffer *b, const void *bytes, unsigned n) {
    if (b->failed || n > RB_JIT_PAGE - b->size) { b->failed = 1; return; }
    memcpy(b->data + b->size, bytes, n);
    b->size += n;
}
#define PUT(b,...) do { const uint8_t bytes[] = {__VA_ARGS__}; emit((b),bytes,sizeof(bytes)); } while (0)
static RB_NOINLINE void u32(x64_buffer *b, uint32_t x) { emit(b, &x, 4); }
static RB_NOINLINE void u64(x64_buffer *b, uint64_t x) { emit(b, &x, 8); }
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
static RB_NOINLINE void jump(x64_buffer *b, unsigned condition, unsigned label) {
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
static RB_NOINLINE void memory(x64_buffer *b, unsigned op, unsigned reg, unsigned slot) {
    unsigned d = (b->base + slot) * 8;
    if (d < 128) PUT(b, op, 0x47u | (reg << 3), d);
    else { PUT(b, op, 0x87u | (reg << 3)); u32(b, d); }
}
static RB_NOINLINE void mem64(x64_buffer *b, unsigned op, unsigned reg, unsigned slot) {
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
        body->objects.has_shapes || body->objects.capture || body->objects.array ? 11 : 12;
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

_Static_assert(offsetof(rb_table,shaped_values) + RB_INLINE_FIELDS * 8 <= 256, "inline field offset bound");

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
            unsigned off = (unsigned)offsetof(rb_table,shaped_values) + 8u * t->slot;
            if (off < 128) PUT(b, 0x48,0x8b,0x42 + 8 * reg,(uint8_t)off);
            else { PUT(b, 0x48,0x8b,0x82 + 8 * reg); u32(b, off); }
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
            if (off < 128) PUT(b, 0x48,0x89,0x42,(uint8_t)off);
            else { PUT(b, 0x48,0x89,0x82); u32(b, off); }
            b->reason[i] = 0;
            b->acc = ins->left;
            return;
        }
        if (off < 128) PUT(b, 0x48,0x8b,0x42,(uint8_t)off);
        else { PUT(b, 0x48,0x8b,0x82); u32(b, off); }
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
    if (body->objects.has_shapes || body->objects.array || body->objects.capture)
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
    else if (g->plan.iterator == ITER_FIND) {
        /* RB_NIL (0x04) and RB_FALSE (0x0c) are the only values with (v & ~8) == 4. */
        PUT(b, 0x48,0x89,0xc2, 0x48,0x83,0xe2,0xf7, 0x48,0x83,0xfa,0x04);
        jump(b, JNE, L_FAILURE);
        ++b->guard_tests;
    }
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
            _Static_assert((RB_NIL ^ RB_FALSE) == 8 && (RB_FALSE & 8) != 0, "truth test");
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

/* ============================================================================
 * 5. Safepoint loop and method/block body codegen (C-helper callouts)
 * ============================================================================ */

enum {
    SF_L_RETURN = RB_JIT_SF_INSNS + 1,
    SF_L_HEXIT, SF_L_HGUARD, SF_L_HOOM, SF_L_VMAT,
#if RB_JIT_NEURAL
    SF_L_LICM_FAIL, SF_L_VMAT_V11,
    SF_L_FAIL = SF_L_VMAT_V11 + 1,
#else
    SF_L_FAIL = SF_L_VMAT + 1,
#endif
    SF_LABELS = SF_L_FAIL + RB_JIT_SF_INSNS + 1,
    SF_MAX_RELOCS = 8 * RB_JIT_SF_INSNS + 32
};

typedef struct {
    uint16_t labels[SF_LABELS];
    uint8_t pending[RB_JIT_SF_INSNS], fail_kind[RB_JIT_SF_INSNS];
    unsigned size, count, failed, guard_tests;
    uint8_t *data;
#if RB_JIT_NEURAL
    const rb_jit_sf_ir *allocation;
    unsigned next, used, slots[4], assigned, reused;
#endif
    relocation relocs[SF_MAX_RELOCS];
} sf_buffer;

enum { SF_FAIL_NONE = 0, SF_FAIL_GUARD, SF_FAIL_HELPER, SF_FAIL_SIDE };

static RB_NOINLINE void sf_emit(sf_buffer *b, const void *bytes, unsigned n) {
    if (b->failed || n > RB_JIT_PAGE - b->size) { b->failed = 1; return; }
    memcpy(b->data + b->size, bytes, n);
    b->size += n;
}
#define SF_PUT(b,...) do { const uint8_t bytes[] = {__VA_ARGS__}; sf_emit((b), bytes, sizeof(bytes)); } while (0)
static RB_NOINLINE void sf_u32(sf_buffer *b, uint32_t x) { sf_emit(b, &x, 4); }
static RB_NOINLINE void sf_u64(sf_buffer *b, uint64_t x) { sf_emit(b, &x, 8); }
static void sf_bind(sf_buffer *b, unsigned id) { b->labels[id] = (uint16_t)b->size; }
static void sf_reloc(sf_buffer *b, unsigned at, unsigned label) {
    if (b->count >= SF_MAX_RELOCS || label >= SF_LABELS || at + 4 > b->size) {
        b->failed = 1;
        return;
    }
    b->relocs[b->count++] = (relocation){(uint16_t)at, (uint16_t)label};
}
static RB_NOINLINE void sf_jump(sf_buffer *b, unsigned cond, unsigned label) {
    if (cond == JMP) SF_PUT(b, 0xe9);
    else SF_PUT(b, 0x0f, (uint8_t)cond);
    unsigned at = b->size;
    sf_u32(b, 0);
    sf_reloc(b, at, label);
}
static int sf_resolve(sf_buffer *b) {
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

#if RB_JIT_NEURAL
/* Only these templates use rax/rcx/rdx exclusively as scratch. Write through
 * on every definition so guard exits and GC always see precise roots. */
static int sf_local_op(const rb_jit_sf_op *ins) {
    unsigned k=ins->op;
    return k==OP_MOVE || k==OP_SELF || k==SF_OP_CONST_IMM || k==SF_OP_CONST_TBL ||
           k==SF_OP_VLOAD || k==SF_OP_VNOP || ((k==OP_GET || k==OP_SET) && !ins->b) ||
           (k>=RB_Q_FIX_ADD && k<=RB_Q_FIX_GE) || k==RB_Q_FIX_MOD_K ||
           k==RB_Q_FIX_DIV_POW2 || k==RB_Q_FIX_MOD_POW2;
}

/* Extended non-helper inline ops that never touch r8..r11 and write at most
 * one result unconditionally via sf_reg_mem. Helper ops clear r8..r11. */
static int sf_xreg_safe(const rb_jit_sf_op *ins) {
    unsigned k=ins->op;
    return sf_local_op(ins) || k==RB_Q_ARR_AT || k==RB_Q_ARR_LEN || k==RB_Q_ARR_EMPTY ||
           k==RB_Q_STR_BYTESIZE || k==RB_Q_HASH_LEN || k==RB_Q_OBJ_EQ || k==RB_Q_OBJ_NEQ ||
           k==OP_BRANCH_FALSE || k==OP_BRANCH_TRUE || k==RB_Q_FIX_LT_BF || k==RB_Q_FIX_GT_BF ||
           k==SF_OP_CORE || k==SF_OP_HASH_CACHED || k==OP_ARG_CONVERT || k==SF_OP_VARRAY ||
           k==RB_Q_SEND_RUBY ||
           (k==RB_Q_HASH_SET && (ins->opt & (SF_OPT_HASH_FRESH0 | SF_OPT_HASH_FRESH1)));
}

static unsigned sf_next_use(const rb_jit_sf_ir *ir, unsigned next, unsigned slot, int ext) {
    unsigned limit = ext ? next + 16u : next + 8u;
    for (unsigned j=next; j<ir->length && j<limit; j+=ir->ops[j].width) {
        const rb_jit_sf_op *ins=&ir->ops[j];
        if (ir->label[j] || !(ext ? sf_xreg_safe(ins) : sf_local_op(ins))) break;
        unsigned k=ins->op;
        if (k==SF_OP_VNOP) continue;
        if ((k==OP_MOVE && ins->b==slot) || (k==OP_GET && !ins->b && ins->c==slot) ||
            (k==OP_SET && !ins->b && ins->a==slot)) return j - next + 1u;
        if (((k>=RB_Q_FIX_ADD && k<=RB_Q_FIX_GE) || k==RB_Q_FIX_MOD_K) &&
            (ins->b==slot || (!(ins->opt & SF_OPT_C_IMM) && ins->c==slot))) return j - next + 1u;
        if ((k==RB_Q_FIX_DIV_POW2 || k==RB_Q_FIX_MOD_POW2) && ins->b==slot) return j - next + 1u;
        if (ext) {
            if ((k==RB_Q_ARR_AT || k==RB_Q_OBJ_EQ || k==RB_Q_OBJ_NEQ) &&
                (ins->b==slot || (!(ins->opt & SF_OPT_C_IMM) && ins->c==slot))) return j - next + 1u;
            if ((k==RB_Q_ARR_LEN || k==RB_Q_ARR_EMPTY || k==RB_Q_STR_BYTESIZE ||
                 k==RB_Q_HASH_LEN || k==OP_ARG_CONVERT || k==RB_Q_SEND_RUBY) && ins->b==slot)
                return j - next + 1u;
            if ((k==OP_BRANCH_FALSE || k==OP_BRANCH_TRUE) && ins->a==slot) return j - next + 1u;
            if ((k==RB_Q_FIX_LT_BF || k==RB_Q_FIX_GT_BF) &&
                (ins->a==slot || (!(ins->opt & SF_OPT_C_IMM) && ins->b==slot))) return j - next + 1u;
            if (k==RB_Q_HASH_SET && (ins->b==slot || ins->c==slot || ins->c+1u==slot))
                return j - next + 1u;
            if (k==SF_OP_VARRAY && slot>=ins->b && slot<ins->b+ins->c) return j - next + 1u;
        }
        if (k!=OP_BRANCH_FALSE && k!=OP_BRANCH_TRUE && k!=RB_Q_FIX_LT_BF && k!=RB_Q_FIX_GT_BF &&
            k!=SF_OP_VARRAY && (k==OP_SET ? ins->c : ins->dst)==slot) break;
    }
    return 0;
}

static int sf_read_soon(const rb_jit_sf_ir *ir, unsigned next, unsigned slot) {
    return sf_next_use(ir, next, slot, (ir->plan & SF_PLAN_XREGS) != 0) != 0;
}

/* Match the write-through allocator's definition and read window. A later
 * rewrite or displacement can still affect the actual number of forwards. */
unsigned rb_jit_arch_reg_opportunities(const rb_jit_sf_ir *ir) {
    unsigned n=0;
    for (unsigned i=0;i<ir->length;i+=ir->ops[i].width) {
        const rb_jit_sf_op *ins=&ir->ops[i];
        if (sf_local_op(ins) && ins->op!=SF_OP_VNOP &&
            sf_next_use(ir,i+ins->width,ins->op==OP_SET ? ins->c : ins->dst,0)) ++n;
    }
    return n;
}

unsigned rb_jit_arch_xreg_opportunities(const rb_jit_sf_ir *ir) {
    unsigned n=0;
    for (unsigned i=0;i<ir->length;i+=ir->ops[i].width) {
        const rb_jit_sf_op *ins=&ir->ops[i];
        unsigned k=ins->op;
        if (!sf_xreg_safe(ins) || k==SF_OP_VNOP || k==OP_BRANCH_FALSE || k==OP_BRANCH_TRUE ||
            k==RB_Q_FIX_LT_BF || k==RB_Q_FIX_GT_BF || k==SF_OP_VARRAY) continue;
        if (sf_next_use(ir,i+ins->width,k==OP_SET ? ins->c : ins->dst,1)) ++n;
    }
    return n;
}
#endif

/* [r12 + slot*8]: r12 = regs (f->values + r->base). */
static RB_NOINLINE void sf_reg_mem(sf_buffer *b, unsigned op, unsigned reg, unsigned slot) {
#if RB_JIT_NEURAL
    if (b->allocation && (reg <= 2u || reg == 6u) && (op==0x89 || op==0x8b)) {
        for (unsigned j=0;j<4;++j) {
            if (b->slots[j]!=slot+1) continue;
            if (op==0x8b) {
                SF_PUT(b,0x4c,0x89,0xc0 | (j<<3) | reg); /* r8..r11 -> scratch */
                ++b->reused;
                return;
            }
            b->slots[j]=0;
        }
        if (op==0x89 && sf_read_soon(b->allocation,b->next,slot)) {
            unsigned j=b->used++ & 3u;
            if (b->allocation->plan & SF_PLAN_XREGS) {
                unsigned best_dist=0;
                for (unsigned k=0;k<4;++k) {
                    if (!b->slots[k]) { j=k; break; }
                    unsigned d=sf_next_use(b->allocation,b->next,b->slots[k]-1u,1);
                    if (!d) { j=k; break; }
                    if (d>best_dist) { best_dist=d; j=k; }
                }
            }
            SF_PUT(b,0x49,0x89,0xc0 | (reg<<3) | j);
            b->slots[j]=slot+1;
            ++b->assigned;
        }
    }
#endif
    unsigned d = slot * 8u;
    uint8_t rex = (uint8_t)(0x49u | ((reg >> 3) << 2));
    if (d < 128) SF_PUT(b, rex, op, (uint8_t)(0x44u | ((reg & 7u) << 3)), 0x24, (uint8_t)d);
    else { SF_PUT(b, rex, op, (uint8_t)(0x84u | ((reg & 7u) << 3)), 0x24); sf_u32(b, d); }
}
/* [rbx + slot*8]: rbx = outer_regs (NULL if non-direct outer). */
static RB_NOINLINE void sf_outer_mem(sf_buffer *b, unsigned op, unsigned reg, unsigned slot) {
    unsigned d = slot * 8u;
    uint8_t rex = (uint8_t)(0x48u | ((reg >> 3) << 2));
    if (d < 128) SF_PUT(b, rex, op, (uint8_t)(0x43u | ((reg & 7u) << 3)), (uint8_t)d);
    else { SF_PUT(b, rex, op, (uint8_t)(0x83u | ((reg & 7u) << 3))); sf_u32(b, d); }
}
/* [r13 + disp]: r13 = rb_jit_sf_ctx *. */
static RB_NOINLINE void sf_ctx_mem(sf_buffer *b, unsigned op, unsigned reg, unsigned disp) {
    uint8_t rex = (uint8_t)(0x49u | ((reg >> 3) << 2));
    if (disp < 128) SF_PUT(b, rex, op, (uint8_t)(0x45u | ((reg & 7u) << 3)), (uint8_t)disp);
    else { SF_PUT(b, rex, op, (uint8_t)(0x85u | ((reg & 7u) << 3))); sf_u32(b, disp); }
}
static RB_NOINLINE void sf_add_steps(sf_buffer *b, unsigned steps) {
    if (!steps) return;
    if (steps <= INT8_MAX) SF_PUT(b, 0x41, 0x83, 0xc6, (uint8_t)steps);
    else { SF_PUT(b, 0x41, 0x81, 0xc6); sf_u32(b, steps); }
}
static RB_NOINLINE void sf_mov_imm32(sf_buffer *b, unsigned reg, uint32_t imm) {
    if (reg >= 8) SF_PUT(b, 0x41, (uint8_t)(0xb8u + (reg & 7u)));
    else SF_PUT(b, (uint8_t)(0xb8u + reg));
    sf_u32(b, imm);
}
static RB_NOINLINE void sf_leave(sf_buffer *b, unsigned rel_ip, unsigned reason) {
    SF_PUT(b, 0xb8); sf_u32(b, rel_ip | (reason << 16));
    sf_jump(b, JMP, SF_L_RETURN);
}

/* Indirect call to ctx->fns->helper with rdi = ctx already set by caller args. */
static RB_NOINLINE void sf_call_helper(sf_buffer *b, unsigned helper_off, unsigned i,
                           unsigned pending, int can_fail) {
    SF_PUT(b, 0x4c, 0x89, 0xef); /* mov rdi, r13 */
    sf_ctx_mem(b, 0x8b, 0, (unsigned)offsetof(rb_jit_sf_ctx, fns));
    if (helper_off < 128) SF_PUT(b, 0xff, 0x50, (uint8_t)helper_off);
    else { SF_PUT(b, 0xff, 0x90); sf_u32(b, helper_off); }
    if (can_fail) {
        b->pending[i] = (uint8_t)pending;
        b->fail_kind[i] = SF_FAIL_HELPER;
        SF_PUT(b, 0x83, 0xf8, 0x01); /* cmp eax, 1 */
        sf_jump(b, JNE, SF_L_FAIL + i);
    }
}

/* Guard heap receiver in rdx against expected class at [r13 + cls_off]. */
static RB_NOINLINE void sf_guard_class(sf_buffer *b, unsigned cls_off, unsigned fail_label) {
    SF_PUT(b, 0x48, 0x85, 0xd2); /* test rdx, rdx */
    sf_jump(b, JE, fail_label);
    SF_PUT(b, 0xf6, 0xc2, 0x07); /* test dl, 7 */
    sf_jump(b, JNE, fail_label);
    SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_header, klass));
    sf_ctx_mem(b, 0x3b, 0, cls_off); /* cmp rax, [r13 + cls_off] */
    sf_jump(b, JNE, fail_label);
    b->guard_tests += 3;
}

/* A monomorphic zero-argument reader in a safepoint loop. Keep every
 * intermediate in scratch registers. A guard resumes at the original SEND
 * with the receiver, destination and invocation counter untouched. */
static void sf_emit_reader(sf_buffer *b, const rb_jit_inline_method *m,
                           const rb_jit_sf_op *ins, unsigned fail) {
    sf_reg_mem(b, 0x8b, 2, ins->b);
    sf_guard_class(b, (unsigned)offsetof(rb_jit_sf_ctx, reader_class), fail);
    SF_PUT(b, 0x80, 0x7a, offsetof(rb_header, type), RB_T_OBJECT);
    sf_jump(b, JNE, fail);
    SF_PUT(b, 0x48, 0x8b, 0x52, offsetof(rb_header, ivars), 0x48, 0x85, 0xd2);
    sf_jump(b, JE, fail);
    SF_PUT(b, 0xf6, 0x42, offsetof(rb_header, flags), RB_TABLE_SHAPED);
    sf_jump(b, JE, fail);
    SF_PUT(b, 0x48, 0x8b, 0x42, offsetof(rb_table, shape));
    sf_ctx_mem(b, 0x3b, 0, (unsigned)offsetof(rb_jit_sf_ctx, reader_shape));
    sf_jump(b, JNE, fail);
    b->guard_tests += 4;
    for (unsigned j = 0; j < m->n; ++j) {
        const rb_jit_term *t = &m->terms[j];
        unsigned reg = j != 0;
        if (t->kind == RB_JIT_TERM_CONST) {
            SF_PUT(b, 0x48, 0xc7, 0xc0 + reg);
            sf_u32(b, (uint32_t)t->value);
        } else {
#if RB_JIT_NEURAL
            if (t->kind == RB_JIT_TERM_ARG) sf_reg_mem(b,0x8b,reg,ins->a);
            else
#endif
            {
                assert(t->kind == RB_JIT_TERM_FIELD);
                unsigned off = (unsigned)offsetof(rb_table, shaped_values) + 8u * t->slot;
                if (off < 128) SF_PUT(b, 0x48, 0x8b, 0x42 + 8 * reg, (uint8_t)off);
                else { SF_PUT(b, 0x48, 0x8b, 0x82 + 8 * reg); sf_u32(b, off); }
            }
            if (m->n > 1) {
                SF_PUT(b, 0xf6, 0xc0 + reg, 1);
                sf_jump(b, JE, fail);
                ++b->guard_tests;
            }
        }
        if (!j) continue;
        if (t->op == RB_Q_FIX_MUL) {
            SF_PUT(b, 0x48,0xff,0xc8, 0x48,0xd1,0xf9, 0x48,0x0f,0xaf,0xc1);
            sf_jump(b, JO, fail);
            SF_PUT(b, 0x48,0xff,0xc0);
        } else {
            SF_PUT(b, 0x48,0xff,0xc9, 0x48,t->op == RB_Q_FIX_ADD ? 0x01 : 0x29,0xc8);
            sf_jump(b, JO, fail);
        }
    }
    sf_reg_mem(b, 0x89, 0, ins->dst);
    SF_PUT(b, 0x41, 0xff, 0x45, offsetof(rb_jit_sf_ctx, reader_hits));
}

static RB_NOINLINE void sf_guard_fixpair(sf_buffer *b, unsigned left, unsigned right,
                             unsigned opt, unsigned fail_label) {
    sf_reg_mem(b, 0x8b, 0, left);  /* mov rax, [r12 + left*8] */
    sf_reg_mem(b, 0x8b, 1, right); /* mov rcx, [r12 + right*8] */
    if ((opt & (SF_OPT_B_FIX | SF_OPT_C_FIX)) == (SF_OPT_B_FIX | SF_OPT_C_FIX)) return;
    if (opt & SF_OPT_B_FIX) {
        SF_PUT(b, 0xf6, 0xc1, 0x01); /* test cl, 1 */
    } else if (opt & SF_OPT_C_FIX) {
        SF_PUT(b, 0xa8, 0x01);       /* test al, 1 */
    } else {
        SF_PUT(b, 0x48, 0x89, 0xc2, 0x48, 0x21, 0xca, 0xf6, 0xc2, 0x01);
    }
    sf_jump(b, JE, fail_label);
    ++b->guard_tests;
}

static RB_NOINLINE void sf_rax_imm(sf_buffer *b, uint8_t modrm8, uint8_t op32, int64_t imm) {
    if (imm >= INT8_MIN && imm <= INT8_MAX) {
        SF_PUT(b, 0x48, 0x83, modrm8, (uint8_t)(int8_t)imm);
    } else {
        SF_PUT(b, 0x48, op32);
        sf_u32(b, (uint32_t)(int32_t)imm);
    }
}

/* Emit a short relative forward branch within one instruction; patch at end. */
static RB_NOINLINE unsigned sf_jcc8_begin(sf_buffer *b, uint8_t op) {
    SF_PUT(b, op, 0);
    return b->size;
}
static RB_NOINLINE void sf_jcc8_end(sf_buffer *b, unsigned from) {
    if (b->failed) return;
    unsigned delta = b->size - from;
    if (delta > 127) { b->failed = 1; return; }
    b->data[from - 1] = (uint8_t)delta;
}
static RB_NOINLINE unsigned sf_jcc32_begin(sf_buffer *b, unsigned cond) {
    if (cond == JMP) SF_PUT(b, 0xe9);
    else SF_PUT(b, 0x0f, (uint8_t)cond);
    sf_u32(b, 0);
    return b->size;
}

/* Generational write-barrier guard for inline heap container stores.
 * Branches to slow helper when container in rdx is OLD and not yet remembered.
 * Clobbers eax (free at all three call sites). */
static RB_NOINLINE unsigned sf_emit_wb_guard(sf_buffer *b) {
    SF_PUT(b, 0x0f, 0xb6, 0x42, (uint8_t)offsetof(rb_header, color)); /* movzx eax, byte [rdx+color] */
    SF_PUT(b, 0x24, (uint8_t)(RB_GEN_OLD | RB_GEN_REMEMBERED));       /* and al, OLD|REMEMBERED */
    SF_PUT(b, 0x3c, (uint8_t)RB_GEN_OLD);                             /* cmp al, OLD */
    return sf_jcc32_begin(b, JE);
}
static RB_NOINLINE void sf_jcc32_end(sf_buffer *b, unsigned from) {
    if (b->failed) return;
    uint32_t delta = b->size - from;
    memcpy(b->data + from - 4, &delta, 4);
}

/* Inline heap-class check jumping to a local slow path instead of a guard stub. */
static RB_NOINLINE unsigned sf_guard_class_slow(sf_buffer *b, unsigned cls_off, unsigned *slows, unsigned n) {
    SF_PUT(b, 0x48, 0x85, 0xd2); /* test rdx, rdx */
    slows[n++] = sf_jcc32_begin(b, JE);
    SF_PUT(b, 0xf6, 0xc2, 0x07); /* test dl, 7 */
    slows[n++] = sf_jcc32_begin(b, JNE);
    SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_header, klass));
    sf_ctx_mem(b, 0x3b, 0, cls_off);
    slows[n++] = sf_jcc32_begin(b, JNE);
    b->guard_tests += 3;
    return n;
}

_Static_assert(RB_HASH_SMALL == 2, "inline small-hash emitter assumes two pairs");
_Static_assert(offsetof(rb_hash, small) + 2 * sizeof(rb_name_pair) <= 128, "disp8 hash fields");
_Static_assert(offsetof(rb_array, mutation) < 128, "disp8 array fields");
_Static_assert(offsetof(rb_string, flags) < 128 && offsetof(rb_string, encoding) < 128, "disp8 string fields");

#if RB_JIT_NEURAL
static RB_NOINLINE void sf_v11_rsp_mem(sf_buffer *b, uint8_t opcode, unsigned reg,
                                       unsigned base_off, unsigned slot) {
    unsigned off = base_off + slot * 8u;
    if (off < 128u) SF_PUT(b, 0x48, opcode, (uint8_t)(0x44 | (reg << 3)), 0x24, (uint8_t)off);
    else { SF_PUT(b, 0x48, opcode, (uint8_t)(0x84 | (reg << 3)), 0x24); sf_u32(b, off); }
}

/* Emit one pure, side-effect-free V11 inlined callee way.
 * Clobbers rax, rcx, rdx, rsi, rdi, r8, r9; preserves r12..r15 and rbx.
 * Any guard failure jumps to the end of this way (falling through to way 1 or SF_OP_CALL_RUBY)
 * with zero mutations to caller registers, steps, or identities. */
static RB_NOINLINE unsigned sf_emit_v11_way(sf_buffer *b, const rb_jit_v11_way *way,
                                            const rb_jit_sf_op *ins, unsigned rsp_off,
                                            int vobj_self, unsigned vmat_rsp_off, int multi_tbl) {
    unsigned fails[96], nf = 0;
#define V11_FAIL(cc) do { if (nf < 96u) fails[nf++] = sf_jcc32_begin(b, (cc)); else b->failed = 1; } while (0)
    if (!vobj_self) {
        /* Guard recv is heap object of guarded class ic->klass (loaded from GC-tracked v11_ics). */
        sf_reg_mem(b, 0x8b, 6, ins->b); /* rsi = recv */
        SF_PUT(b, 0x48, 0x85, 0xf6); V11_FAIL(JE);
        SF_PUT(b, 0x40, 0xf6, 0xc6, 0x07); V11_FAIL(JNE);
        SF_PUT(b, 0x80, 0x7e, (uint8_t)offsetof(rb_header, type), (uint8_t)RB_T_CLASS);
        V11_FAIL(JE);
        /* rdi = &ctx->v11_ics[way->ic_idx] */
        SF_PUT(b, 0x49, 0x8b, 0xbd); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, v11_ics));
        SF_PUT(b, 0x48, 0x85, 0xff); V11_FAIL(JE);
        uint32_t ic_off = (uint32_t)way->ic_idx * (uint32_t)sizeof(rb_jit_v11_ic);
        if (ic_off) { SF_PUT(b, 0x48, 0x81, 0xc7); sf_u32(b, ic_off); }
        /* Compare recv->klass against ic->klass (NULL when invalidated/GC-pruned -> never matches). */
        SF_PUT(b, 0x48, 0x8b, 0x46, (uint8_t)offsetof(rb_header, klass)); /* rax = recv->klass */
        SF_PUT(b, 0x48, 0x3b, 0x47, (uint8_t)offsetof(rb_jit_v11_ic, klass));
        V11_FAIL(JNE);
        b->guard_tests += 3;
        if (way->has_shape) {
            /* r8 = recv->ivars (guaranteed shaped table matching ic->shape). */
            SF_PUT(b, 0x80, 0x7e, (uint8_t)offsetof(rb_header, type), (uint8_t)RB_T_OBJECT);
            V11_FAIL(JNE);
            SF_PUT(b, 0x4c, 0x8b, 0x46, (uint8_t)offsetof(rb_header, ivars)); /* r8 = recv->ivars */
            SF_PUT(b, 0x4d, 0x85, 0xc0); V11_FAIL(JE);
            SF_PUT(b, 0x41, 0xf6, 0x40, (uint8_t)offsetof(rb_header, flags), (uint8_t)RB_TABLE_SHAPED);
            V11_FAIL(JE);
            SF_PUT(b, 0x49, 0x8b, 0x40, (uint8_t)offsetof(rb_table, shape)); /* rax = ivars->shape */
            SF_PUT(b, 0x48, 0x3b, 0x47, (uint8_t)offsetof(rb_jit_v11_ic, shape));
            V11_FAIL(JNE);
            b->guard_tests += 4;
        }
    }
    /* Copy caller arguments regs[ins->a .. ins->a + argc - 1] into callee scratch [rsp + rsp_off]. */
    for (unsigned k = 0; k < way->argc; ++k) {
        sf_reg_mem(b, 0x8b, 0, ins->a + k);
        sf_v11_rsp_mem(b, 0x89, 0, rsp_off, k);
    }

    unsigned done_jmp = 0;
    int in_sub = 0;
    for (unsigned k = 0; k < way->nops; ++k) {
        const rb_jit_v11_mop *m = &way->ops[k];
        switch (m->op) {
        case V11_MOP_MOVE:
            if (m->dst != m->a) {
                sf_v11_rsp_mem(b, 0x8b, 0, rsp_off, m->a);
                sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            }
            break;
        case V11_MOP_SELF:
            sf_v11_rsp_mem(b, 0x89, 6, rsp_off, m->dst); /* store rsi (recv) */
            break;
        case V11_MOP_CONST:
            if ((int64_t)m->literal >= INT32_MIN && (int64_t)m->literal <= INT32_MAX) {
                SF_PUT(b, 0x48, 0xc7, 0xc0); sf_u32(b, (uint32_t)m->literal);
            } else {
                SF_PUT(b, 0x48, 0xb8); sf_u64(b, m->literal);
            }
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        case V11_MOP_IVAR: {
            if (vobj_self && !in_sub) {
                sf_v11_rsp_mem(b, 0x8b, 0, vmat_rsp_off, m->slot);
            } else {
                unsigned off = (unsigned)offsetof(rb_table, shaped_values) + 8u * m->slot;
                if (off < 128u) SF_PUT(b, 0x49, 0x8b, 0x40, (uint8_t)off); /* mov rax, [r8 + off] */
                else { SF_PUT(b, 0x49, 0x8b, 0x80); sf_u32(b, off); }
            }
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        }
        case V11_MOP_IVAR_SET: {
            /* Atomic commit-at-finish shaped slot write for immediate values (no write barrier). */
            SF_PUT(b, 0xf6, 0x46, (uint8_t)offsetof(rb_header, flags), (uint8_t)RB_OBJ_FROZEN);
            V11_FAIL(JNE);
            sf_v11_rsp_mem(b, 0x8b, 0, rsp_off, m->a);
            SF_PUT(b, 0xa8, 0x01); unsigned ok1 = sf_jcc8_begin(b, 0x75);
            SF_PUT(b, 0x48, 0x83, 0xf8, RB_TRUE); unsigned ok2 = sf_jcc8_begin(b, 0x76);
            SF_PUT(b, 0x89, 0xc1, 0x80, 0xe1, 0x07, 0x80, 0xf9, (uint8_t)RB_SYMBOL_TAG);
            V11_FAIL(JNE);
            sf_jcc8_end(b, ok1); sf_jcc8_end(b, ok2);
            unsigned off = (unsigned)offsetof(rb_table, shaped_values) + 8u * m->slot;
            if (off < 128u) SF_PUT(b, 0x49, 0x89, 0x40, (uint8_t)off);
            else { SF_PUT(b, 0x49, 0x89, 0x80); sf_u32(b, off); }
            break;
        }
        case V11_MOP_FIX_ADD:
        case V11_MOP_FIX_SUB:
        case V11_MOP_FIX_MUL:
            sf_v11_rsp_mem(b, 0x8b, 0, rsp_off, m->a); /* rax */
            sf_v11_rsp_mem(b, 0x8b, 1, rsp_off, m->b); /* rcx */
            SF_PUT(b, 0x89, 0xc2, 0x21, 0xca, 0xf6, 0xc2, 0x01); /* mov edx,eax; and edx,ecx; test dl,1 */
            V11_FAIL(JE);
            if (m->op == V11_MOP_FIX_MUL) {
                SF_PUT(b, 0x48, 0xff, 0xc8, 0x48, 0xd1, 0xf9, 0x48, 0x0f, 0xaf, 0xc1);
                V11_FAIL(JO);
                SF_PUT(b, 0x48, 0xff, 0xc0);
            } else {
                SF_PUT(b, 0x48, 0xff, 0xc9, 0x48, m->op == V11_MOP_FIX_ADD ? 0x01 : 0x29, 0xc8);
                V11_FAIL(JO);
            }
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        case V11_MOP_FIX_MOD_K:
            sf_v11_rsp_mem(b, 0x8b, 0, rsp_off, m->a);
            sf_v11_rsp_mem(b, 0x8b, 1, rsp_off, m->b);
            SF_PUT(b, 0x89, 0xc2, 0x21, 0xca, 0xf6, 0xc2, 0x01); V11_FAIL(JE);
            SF_PUT(b, 0x48, 0xd1, 0xf8, 0x48, 0xd1, 0xf9); /* sar rax,1; sar rcx,1 */
            SF_PUT(b, 0x48, 0x85, 0xc0); V11_FAIL(JS);     /* require non-negative dividend */
            SF_PUT(b, 0x48, 0x85, 0xc9); V11_FAIL(JLE);    /* require positive divisor */
            SF_PUT(b, 0x31, 0xd2, 0x48, 0xf7, 0xf1);       /* xor edx,edx; div rcx */
            SF_PUT(b, 0x48, 0x8d, 0x44, 0x12, 0x01);       /* lea rax, [rdx+rdx+1] */
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        case V11_MOP_FIX_DIV_POW2:
        case V11_MOP_FIX_MOD_POW2:
            sf_v11_rsp_mem(b, 0x8b, 0, rsp_off, m->a);
            SF_PUT(b, 0xa8, 0x01); V11_FAIL(JE);
            SF_PUT(b, 0x48, 0x85, 0xc0); V11_FAIL(JS);
            if (m->op == V11_MOP_FIX_MOD_POW2) {
                SF_PUT(b, 0x48, 0x25); sf_u32(b, (uint32_t)m->slot);
            } else {
                SF_PUT(b, 0x48, 0xc1, 0xe8, (uint8_t)m->slot, 0x48, 0x83, 0xc8, 0x01);
            }
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        case V11_MOP_FIX_LT: case V11_MOP_FIX_LE:
        case V11_MOP_FIX_GT: case V11_MOP_FIX_GE:
        case V11_MOP_FIX_EQ: case V11_MOP_FIX_NE: {
            static const uint8_t cmov_cc[6] = { 0x4c, 0x4e, 0x4f, 0x4d, 0x44, 0x45 };
            sf_v11_rsp_mem(b, 0x8b, 0, rsp_off, m->a);
            sf_v11_rsp_mem(b, 0x8b, 1, rsp_off, m->b);
            SF_PUT(b, 0x89, 0xc2, 0x21, 0xca, 0xf6, 0xc2, 0x01); V11_FAIL(JE);
            SF_PUT(b, 0x48, 0x39, 0xc8); /* cmp rax, rcx */
            SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
            SF_PUT(b, 0xba); sf_u32(b, RB_TRUE);
            SF_PUT(b, 0x0f, cmov_cc[m->op - V11_MOP_FIX_LT], 0xc2);
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        }
        case V11_MOP_OBJ_EQ:
        case V11_MOP_OBJ_NEQ: {
            sf_v11_rsp_mem(b, 0x8b, 0, rsp_off, m->a);
            sf_v11_rsp_mem(b, 0x8b, 1, rsp_off, m->b);
            /* Fast immediate equality (nil / bool / symbol / fixnum). */
            SF_PUT(b, 0x48, 0x83, 0xf8, RB_NIL); unsigned f1 = sf_jcc8_begin(b, 0x74);
            SF_PUT(b, 0xa8, 0x01); V11_FAIL(JE);
            SF_PUT(b, 0xf6, 0xc1, 0x01); unsigned f2 = sf_jcc8_begin(b, 0x75);
            SF_PUT(b, 0x48, 0x83, 0xf9, RB_NIL); V11_FAIL(JNE);
            sf_jcc8_end(b, f1); sf_jcc8_end(b, f2);
            SF_PUT(b, 0x48, 0x39, 0xc8);
            SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
            SF_PUT(b, 0xba); sf_u32(b, RB_TRUE);
            SF_PUT(b, 0x0f, m->op == V11_MOP_OBJ_EQ ? 0x44 : 0x45, 0xc2);
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        }
        case V11_MOP_STR_BYTESIZE:
            sf_v11_rsp_mem(b, 0x8b, 2, rsp_off, m->a); /* rdx */
            SF_PUT(b, 0x48, 0x85, 0xd2); V11_FAIL(JE);
            SF_PUT(b, 0xf6, 0xc2, 0x07); V11_FAIL(JNE);
            SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_header, klass));
            sf_ctx_mem(b, 0x3b, 0, (unsigned)offsetof(rb_jit_sf_ctx, cls_string)); V11_FAIL(JNE);
            SF_PUT(b, 0x8b, 0x42, (uint8_t)offsetof(rb_string, length));
            SF_PUT(b, 0x48, 0x8d, 0x44, 0x00, 0x01);
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        case V11_MOP_ARR_LEN:
        case V11_MOP_ARR_EMPTY:
            sf_v11_rsp_mem(b, 0x8b, 2, rsp_off, m->a);
            SF_PUT(b, 0x48, 0x85, 0xd2); V11_FAIL(JE);
            SF_PUT(b, 0xf6, 0xc2, 0x07); V11_FAIL(JNE);
            SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_header, klass));
            sf_ctx_mem(b, 0x3b, 0, (unsigned)offsetof(rb_jit_sf_ctx, cls_array)); V11_FAIL(JNE);
            SF_PUT(b, 0x8b, 0x42, (uint8_t)offsetof(rb_array, length));
            if (m->op == V11_MOP_ARR_LEN) {
                SF_PUT(b, 0x48, 0x8d, 0x44, 0x00, 0x01);
            } else {
                SF_PUT(b, 0x85, 0xc0);
                SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
                SF_PUT(b, 0xba); sf_u32(b, RB_TRUE);
                SF_PUT(b, 0x0f, 0x44, 0xc2);
            }
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        case V11_MOP_ARR_AT:
            sf_v11_rsp_mem(b, 0x8b, 2, rsp_off, m->a); /* rdx = arr */
            sf_v11_rsp_mem(b, 0x8b, 1, rsp_off, m->b); /* rcx = idx */
            SF_PUT(b, 0x48, 0x85, 0xd2); V11_FAIL(JE);
            SF_PUT(b, 0xf6, 0xc2, 0x07); V11_FAIL(JNE);
            SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_header, klass));
            sf_ctx_mem(b, 0x3b, 0, (unsigned)offsetof(rb_jit_sf_ctx, cls_array)); V11_FAIL(JNE);
            SF_PUT(b, 0xf6, 0xc1, 0x01); V11_FAIL(JE);
            SF_PUT(b, 0x48, 0xd1, 0xf9); /* sar rcx, 1 */
            SF_PUT(b, 0x8b, 0x42, (uint8_t)offsetof(rb_array, length));
            SF_PUT(b, 0x48, 0x39, 0xc1); V11_FAIL(JB ^ 1); /* jae fail */
            SF_PUT(b, 0x48, 0x8b, 0x52, (uint8_t)offsetof(rb_array, items),
                   0x48, 0x8b, 0x04, 0xca);
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        case V11_MOP_HASH_LEN:
            sf_v11_rsp_mem(b, 0x8b, 2, rsp_off, m->a);
            SF_PUT(b, 0x48, 0x85, 0xd2); V11_FAIL(JE);
            SF_PUT(b, 0xf6, 0xc2, 0x07); V11_FAIL(JNE);
            SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_header, klass));
            sf_ctx_mem(b, 0x3b, 0, (unsigned)offsetof(rb_jit_sf_ctx, cls_hash)); V11_FAIL(JNE);
            SF_PUT(b, 0x48, 0x8b, 0x4a, (uint8_t)offsetof(rb_hash, table), 0x48, 0x85, 0xc9);
            {
                unsigned sm = sf_jcc8_begin(b, 0x74);
                SF_PUT(b, 0x8b, 0x41, (uint8_t)offsetof(rb_table, live));
                unsigned tg = sf_jcc8_begin(b, 0xeb);
                sf_jcc8_end(b, sm);
                SF_PUT(b, 0x0f, 0xb7, 0x42, (uint8_t)offsetof(rb_hash, small_len));
                sf_jcc8_end(b, tg);
            }
            SF_PUT(b, 0x48, 0x8d, 0x44, 0x00, 0x01);
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        case V11_MOP_HASH_KEY:
        case V11_MOP_HASH_GET: {
            /* Compact sound hit path for Fixnum, Symbol, or plain String keys across both
             * small inline hashes (<=2 pairs) and 1-entry promoted tables (e.g. EnvFrame). */
            sf_v11_rsp_mem(b, 0x8b, 2, rsp_off, m->a); /* rdx = hash */
            sf_v11_rsp_mem(b, 0x8b, 1, rsp_off, m->b); /* rcx = key */
            SF_PUT(b, 0x48, 0x85, 0xd2); V11_FAIL(JE);
            SF_PUT(b, 0xf6, 0xc2, 0x07); V11_FAIL(JNE);
            SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_header, klass));
            sf_ctx_mem(b, 0x3b, 0, (unsigned)offsetof(rb_jit_sf_ctx, cls_hash)); V11_FAIL(JNE);
            SF_PUT(b, 0xf6, 0x42, (uint8_t)offsetof(rb_hash, flags), (uint8_t)RB_HASH_IDENTITY);
            V11_FAIL(JNE);
            /* Verify key is Fixnum, Symbol, or plain String. */
            SF_PUT(b, 0xf6, 0xc1, 0x01); unsigned kok1 = sf_jcc8_begin(b, 0x75);
            SF_PUT(b, 0x80, 0xf9, (uint8_t)RB_SYMBOL_TAG); unsigned kok2 = sf_jcc8_begin(b, 0x74);
            SF_PUT(b, 0x48, 0x85, 0xc9); V11_FAIL(JE);
            SF_PUT(b, 0xf6, 0xc1, 0x07); V11_FAIL(JNE);
            SF_PUT(b, 0x48, 0x8b, 0x41, (uint8_t)offsetof(rb_header, klass));
            sf_ctx_mem(b, 0x3b, 0, (unsigned)offsetof(rb_jit_sf_ctx, cls_string)); V11_FAIL(JNE);
            sf_jcc8_end(b, kok1); sf_jcc8_end(b, kok2);
            /* Branch on hash->table: NULL -> small[0..1], non-NULL -> 1-entry table fast path. */
            SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_hash, table)); /* rax = table */
            SF_PUT(b, 0x48, 0x85, 0xc0);
            unsigned tbl_path = sf_jcc8_begin(b, 0x75);
            /* Small inline hash: pointer match on small[0] or small[1]. */
            SF_PUT(b, 0x0f, 0xb7, 0x42, (uint8_t)offsetof(rb_hash, small_len));
            SF_PUT(b, 0x85, 0xc0); V11_FAIL(JE);
            SF_PUT(b, 0x48, 0x39, 0x4a, (uint8_t)offsetof(rb_hash, small[0].key));
            unsigned try1 = sf_jcc8_begin(b, 0x75);
            if (m->op == V11_MOP_HASH_KEY) { SF_PUT(b, 0xb8); sf_u32(b, RB_TRUE); }
            else SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_hash, small[0].value));
            unsigned hdone0 = sf_jcc32_begin(b, JMP);
            sf_jcc8_end(b, try1);
            SF_PUT(b, 0x83, 0xf8, 0x02); V11_FAIL(JB);
            SF_PUT(b, 0x48, 0x39, 0x4a, (uint8_t)offsetof(rb_hash, small[1].key));
            V11_FAIL(JNE);
            if (m->op == V11_MOP_HASH_KEY) { SF_PUT(b, 0xb8); sf_u32(b, RB_TRUE); }
            else SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_hash, small[1].value));
            unsigned hdone1 = sf_jcc32_begin(b, JMP);
            /* Promoted rb_table fast path: 1-entry default, or 1..8 entry scan under V11_TABLE_PROBE. */
            sf_jcc8_end(b, tbl_path);
            if (multi_tbl) {
                _Static_assert(sizeof(rb_entry) == 32, "rb_entry stride");
                unsigned nx[8], nnx = 0, hits[3], nh = 0;
                SF_PUT(b, 0x44, 0x8b, 0x58, (uint8_t)offsetof(rb_table, used)); /* mov r11d, [rax+used] */
                SF_PUT(b, 0x45, 0x85, 0xdb); V11_FAIL(JE);
                SF_PUT(b, 0x41, 0x83, 0xfb, 0x09); V11_FAIL(JB ^ 1); /* jae fail (used > 8) */
                SF_PUT(b, 0x48, 0x8b, 0x50, (uint8_t)offsetof(rb_table, entries)); /* rdx = entries */
                unsigned loop_top = b->size;
                SF_PUT(b, 0x83, 0x7a, (uint8_t)offsetof(rb_entry, state), 0x01);
                nx[nnx++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x48, 0x39, 0x4a, (uint8_t)offsetof(rb_entry, key));
                hits[nh++] = sf_jcc32_begin(b, JE);
                SF_PUT(b, 0xf6, 0xc1, 0x07); nx[nnx++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_entry, key));
                SF_PUT(b, 0x48, 0x85, 0xc0); nx[nnx++] = sf_jcc32_begin(b, JE);
                SF_PUT(b, 0xa8, 0x07); nx[nnx++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x48, 0x8b, 0x78, (uint8_t)offsetof(rb_header, klass));
                sf_ctx_mem(b, 0x3b, 7, (unsigned)offsetof(rb_jit_sf_ctx, cls_string));
                nx[nnx++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x0f, 0xb7, 0x78, (uint8_t)offsetof(rb_string, encoding));
                SF_PUT(b, 0x66, 0x3b, 0x79, (uint8_t)offsetof(rb_string, encoding));
                nx[nnx++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x8b, 0x78, (uint8_t)offsetof(rb_string, length));
                SF_PUT(b, 0x3b, 0x79, (uint8_t)offsetof(rb_string, length));
                nx[nnx++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x85, 0xff); hits[nh++] = sf_jcc32_begin(b, JE);
                SF_PUT(b, 0x49, 0x89, 0xf1, 0x49, 0x89, 0xca); /* mov r9,rsi; mov r10,rcx */
                SF_PUT(b, 0x48, 0x8b, 0x70, (uint8_t)offsetof(rb_string, bytes));
                SF_PUT(b, 0x48, 0x8b, 0x41, (uint8_t)offsetof(rb_string, bytes));
                SF_PUT(b, 0x89, 0xf9, 0x48, 0x89, 0xc7);
                SF_PUT(b, 0xfc, 0xf3, 0xa6);
                SF_PUT(b, 0x4c, 0x89, 0xce, 0x4c, 0x89, 0xd1);
                hits[nh++] = sf_jcc32_begin(b, JE);
                for (unsigned nk = 0; nk < nnx; ++nk) sf_jcc32_end(b, nx[nk]);
                SF_PUT(b, 0x48, 0x83, 0xc2, 0x20); /* add rdx, 32 */
                SF_PUT(b, 0x41, 0xff, 0xcb);       /* dec r11d */
                int32_t back_rel = (int32_t)loop_top - (int32_t)(b->size + 6u);
                SF_PUT(b, 0x0f, 0x85); sf_u32(b, (uint32_t)back_rel); /* jnz loop_top */
                V11_FAIL(JMP);
                for (unsigned hk = 0; hk < nh; ++hk) sf_jcc32_end(b, hits[hk]);
            } else {
                SF_PUT(b, 0x83, 0x78, (uint8_t)offsetof(rb_table, used), 0x01); V11_FAIL(JNE);
                SF_PUT(b, 0x48, 0x8b, 0x50, (uint8_t)offsetof(rb_table, entries)); /* rdx = entries */
                SF_PUT(b, 0x83, 0x7a, (uint8_t)offsetof(rb_entry, state), 0x01); V11_FAIL(JNE);
                SF_PUT(b, 0x48, 0x39, 0x4a, (uint8_t)offsetof(rb_entry, key)); /* cmp [rdx+key], rcx */
                unsigned hit_tptr = sf_jcc8_begin(b, 0x74);
                /* Plain-String byte equality fallback via repe cmpsb. */
                SF_PUT(b, 0xf6, 0xc1, 0x07); V11_FAIL(JNE);
                SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_entry, key)); /* rax = ek */
                SF_PUT(b, 0x48, 0x85, 0xc0); V11_FAIL(JE);
                SF_PUT(b, 0xa8, 0x07); V11_FAIL(JNE);
                SF_PUT(b, 0x48, 0x8b, 0x78, (uint8_t)offsetof(rb_header, klass));
                sf_ctx_mem(b, 0x3b, 7, (unsigned)offsetof(rb_jit_sf_ctx, cls_string)); V11_FAIL(JNE);
                SF_PUT(b, 0x0f, 0xb7, 0x78, (uint8_t)offsetof(rb_string, encoding));
                SF_PUT(b, 0x66, 0x3b, 0x79, (uint8_t)offsetof(rb_string, encoding)); V11_FAIL(JNE);
                SF_PUT(b, 0x8b, 0x78, (uint8_t)offsetof(rb_string, length));
                SF_PUT(b, 0x3b, 0x79, (uint8_t)offsetof(rb_string, length)); V11_FAIL(JNE);
                SF_PUT(b, 0x85, 0xff); unsigned hit_tempty = sf_jcc8_begin(b, 0x74);
                SF_PUT(b, 0x49, 0x89, 0xf1, 0x49, 0x89, 0xca); /* mov r9,rsi; mov r10,rcx */
                SF_PUT(b, 0x48, 0x8b, 0x70, (uint8_t)offsetof(rb_string, bytes));
                SF_PUT(b, 0x48, 0x8b, 0x41, (uint8_t)offsetof(rb_string, bytes));
                SF_PUT(b, 0x89, 0xf9, 0x48, 0x89, 0xc7);       /* mov ecx,edi; mov rdi,rax */
                SF_PUT(b, 0xfc, 0xf3, 0xa6);                   /* cld; repe cmpsb */
                SF_PUT(b, 0x4c, 0x89, 0xce, 0x4c, 0x89, 0xd1); /* mov rsi,r9; mov rcx,r10 */
                V11_FAIL(JNE);
                sf_jcc8_end(b, hit_tptr); sf_jcc8_end(b, hit_tempty);
            }
            if (m->op == V11_MOP_HASH_KEY) { SF_PUT(b, 0xb8); sf_u32(b, RB_TRUE); }
            else SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_entry, value));
            sf_jcc32_end(b, hdone0); sf_jcc32_end(b, hdone1);
            sf_v11_rsp_mem(b, 0x89, 0, rsp_off, m->dst);
            break;
        }
        case V11_MOP_GUARD_TRUTHY:
        case V11_MOP_GUARD_FALSY:
            sf_v11_rsp_mem(b, 0x8b, 0, rsp_off, m->a);
            SF_PUT(b, 0x48, 0x83, 0xf8, RB_NIL);
            if (m->op == V11_MOP_GUARD_TRUTHY) {
                V11_FAIL(JE);
                SF_PUT(b, 0x48, 0x83, 0xf8, RB_FALSE); V11_FAIL(JE);
            } else {
                unsigned is_f = sf_jcc8_begin(b, 0x74);
                SF_PUT(b, 0x48, 0x83, 0xf8, RB_FALSE); V11_FAIL(JNE);
                sf_jcc8_end(b, is_f);
            }
            break;
        case V11_MOP_SUB_GUARD: {
            /* Nested depth-2 callee receiver guard: rsi = [rsp + rsp_off + m->a*8],
             * guard klass == v11_ics[m->slot].klass and optional shape -> r8 = ivars. */
            sf_v11_rsp_mem(b, 0x8b, 6, rsp_off, m->a);
            SF_PUT(b, 0x48, 0x85, 0xf6); V11_FAIL(JE);
            SF_PUT(b, 0x40, 0xf6, 0xc6, 0x07); V11_FAIL(JNE);
            SF_PUT(b, 0x80, 0x7e, (uint8_t)offsetof(rb_header, type), (uint8_t)RB_T_CLASS);
            V11_FAIL(JE);
            SF_PUT(b, 0x49, 0x8b, 0xbd); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, v11_ics));
            uint32_t sub_off = (uint32_t)m->slot * (uint32_t)sizeof(rb_jit_v11_ic);
            if (sub_off) { SF_PUT(b, 0x48, 0x81, 0xc7); sf_u32(b, sub_off); }
            SF_PUT(b, 0x48, 0x8b, 0x46, (uint8_t)offsetof(rb_header, klass));
            SF_PUT(b, 0x48, 0x3b, 0x47, (uint8_t)offsetof(rb_jit_v11_ic, klass));
            V11_FAIL(JNE);
            b->guard_tests += 3;
            if (m->b) {
                SF_PUT(b, 0x80, 0x7e, (uint8_t)offsetof(rb_header, type), (uint8_t)RB_T_OBJECT);
                V11_FAIL(JNE);
                SF_PUT(b, 0x4c, 0x8b, 0x46, (uint8_t)offsetof(rb_header, ivars));
                SF_PUT(b, 0x4d, 0x85, 0xc0); V11_FAIL(JE);
                SF_PUT(b, 0x41, 0xf6, 0x40, (uint8_t)offsetof(rb_header, flags), (uint8_t)RB_TABLE_SHAPED);
                V11_FAIL(JE);
                SF_PUT(b, 0x49, 0x8b, 0x40, (uint8_t)offsetof(rb_table, shape));
                SF_PUT(b, 0x48, 0x3b, 0x47, (uint8_t)offsetof(rb_jit_v11_ic, shape));
                V11_FAIL(JNE);
                b->guard_tests += 4;
            }
            in_sub = 1;
            break;
        }
        case V11_MOP_RESTORE_SELF:
            in_sub = 0;
            if (!vobj_self) {
                sf_reg_mem(b, 0x8b, 6, ins->b); /* rsi = outer recv */
                if (way->has_shape)
                    SF_PUT(b, 0x4c, 0x8b, 0x46, (uint8_t)offsetof(rb_header, ivars)); /* r8 = outer ivars */
            }
            break;
        case V11_MOP_FINISH:
            sf_v11_rsp_mem(b, 0x8b, 0, rsp_off, m->a);
            sf_reg_mem(b, 0x89, 0, ins->dst);
            /* Advance ctx->identities by way->id_delta and r14 (steps) by way->steps. */
            if (way->id_delta == 1u) {
                SF_PUT(b, 0x49, 0xff, 0x85); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, identities));
            } else {
                SF_PUT(b, 0x49, 0x83, 0x85); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, identities));
                SF_PUT(b, way->id_delta);
            }
            sf_add_steps(b, way->steps);
            SF_PUT(b, 0xe9); sf_u32(b, 0); /* jmp32 over remaining ways & SF_OP_CALL_RUBY */
            done_jmp = b->size;
            break;
        default:
            b->failed = 1;
            return 0;
        }
    }
#undef V11_FAIL
    for (unsigned k = 0; k < nf; ++k) sf_jcc32_end(b, fails[k]);
    return done_jmp;
}
#endif

int rb_jit_arch_emit_safepoint(const rb_jit_sf_ir *ir, uint8_t *out_code, rb_jit_emit_stats *stats) {
    sf_buffer out;
    sf_buffer *b = &out;
    memset(b, 0, offsetof(sf_buffer, relocs));
    b->data = out_code;
    unsigned pending = 0;

    /* SysV AMD64 prologue: 5 callee-saved pushes give 16-byte stack alignment. */
    SF_PUT(b, 0xf3, 0x0f, 0x1e, 0xfa); /* endbr64 */
    SF_PUT(b, 0x53, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57); /* push rbx,r12..r15 */
    unsigned frame_bytes = (ir->flags & SF_META_VIRTUAL) ? (SF_VARR_MAX * 8u) : 0u;
#if RB_JIT_NEURAL
    unsigned v11_rsp_off = frame_bytes;
    if (ir->v11_ncalls) frame_bytes += V11_MAX_INLINE_REGS * 8u;
    unsigned v11_vmat_rsp_off = frame_bytes;
    int has_v11_vmat = ir->v11_vhash.active || ir->v11_vobj.active;
    if (has_v11_vmat) frame_bytes += 10u * 8u; /* 80 B, keeps 16-byte stack alignment */
#endif
    if (frame_bytes) {
        if (frame_bytes < 128u) SF_PUT(b, 0x48, 0x83, 0xec, (uint8_t)frame_bytes);
        else { SF_PUT(b, 0x48, 0x81, 0xec); sf_u32(b, frame_bytes); }
    }
    SF_PUT(b, 0x49, 0x89, 0xfc);       /* mov r12, rdi (regs) */
    SF_PUT(b, 0x49, 0x89, 0xf5);       /* mov r13, rsi (ctx) */
    SF_PUT(b, 0x45, 0x31, 0xf6);       /* xor r14d, r14d (steps) */
    SF_PUT(b, 0x45, 0x31, 0xff);       /* xor r15d, r15d (trips) */
    if (ir->flags & SF_META_OUTER)
        sf_ctx_mem(b, 0x8b, 3, (unsigned)offsetof(rb_jit_sf_ctx, outer_regs)); /* mov rbx, ctx->outer_regs */
#if RB_JIT_NEURAL
    if (has_v11_vmat) {
        SF_PUT(b, 0x31, 0xc0);
        sf_v11_rsp_mem(b, 0x89, 0, v11_vmat_rsp_off, 6u); /* vobj_live = 0 */
        SF_PUT(b, 0x48, 0xc7, 0xc0, 0xff, 0xff, 0xff, 0xff);
        sf_v11_rsp_mem(b, 0x89, 0, v11_vmat_rsp_off, 9u); /* vhash_nset = ~0ULL */
    }
    if (ir->v11_licm_n) {
        for (unsigned k = 0; k < ir->v11_licm_n; ++k) {
            unsigned sl = ir->v11_licm_slot[k], kd = ir->v11_licm_kind[k];
            if (kd == 1u) {
                sf_reg_mem(b, 0x8b, 0, sl);
                SF_PUT(b, 0xa8, 0x01); /* test al, 1 */
                sf_jump(b, JE, SF_L_LICM_FAIL);
                ++b->guard_tests;
            } else {
                unsigned coff = kd == 2u ? (unsigned)offsetof(rb_jit_sf_ctx, cls_string) :
                                kd == 3u ? (unsigned)offsetof(rb_jit_sf_ctx, cls_array) :
                                           (unsigned)offsetof(rb_jit_sf_ctx, cls_hash);
                sf_reg_mem(b, 0x8b, 2, sl);
                sf_guard_class(b, coff, SF_L_LICM_FAIL);
            }
        }
    }
#endif

    for (unsigned i = 0; i < ir->length; ) {
        const rb_jit_sf_op *ins = &ir->ops[i];
        unsigned op = ins->op, fail = SF_L_FAIL + i;
#if RB_JIT_NEURAL
        if (ir->plan & (SF_PLAN_REGS | SF_PLAN_XREGS)) {
            int ok = (ir->plan & SF_PLAN_XREGS) ? sf_xreg_safe(ins) : sf_local_op(ins);
            b->allocation = ok ? ir : NULL;
            if (ir->label[i] || !b->allocation) memset(b->slots,0,sizeof(b->slots));
            b->next=i+ins->width;
        }
#endif
        if (ir->label[i]) {
            sf_add_steps(b, pending);
            pending = 0;
            sf_bind(b, i);
        }
#if RB_JIT_NEURAL
        if (ir->v11_vobj.active && i == ir->v11_vobj.end_ip) {
            SF_PUT(b, 0x31, 0xc0);
            sf_v11_rsp_mem(b, 0x89, 0, v11_vmat_rsp_off, 6u); /* vobj_live = 0 */
        }
        if (ir->v11_vhash.active && i == ir->v11_vhash.end_ip) {
            SF_PUT(b, 0x48, 0xc7, 0xc0, 0xff, 0xff, 0xff, 0xff);
            sf_v11_rsp_mem(b, 0x89, 0, v11_vmat_rsp_off, 9u); /* vhash_nset = ~0ULL */
        }
#endif
        switch (op) {
        case OP_FINISH:
        case OP_RETURN:
        case SF_OP_EXIT:
            /* The VM still executes and charges the return at this PC. */
            sf_add_steps(b, pending);
            pending = 0;
            if (op == OP_FINISH && ir->has_tail) {
                SF_PUT(b, 0x41, 0x8b, 0x85); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, tail_depth));
                SF_PUT(b, 0x41, 0x01, 0x85); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, nested_hits));
                if (ir->tail_fin_steps == 2) SF_PUT(b, 0x01, 0xc0); /* add eax, eax */
                SF_PUT(b, 0x41, 0x01, 0xc6); /* add r14d, eax */
                SF_PUT(b, 0x41, 0xc7, 0x85); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, tail_depth)); sf_u32(b, 0);
            }
            sf_leave(b, i, (op == OP_FINISH || op == OP_RETURN) ? RB_JIT_DONE : RB_JIT_SIDE);
            break;
        case OP_ARG_CONVERT:
            sf_reg_mem(b, 0x8b, 2, ins->b);
            b->pending[i] = (uint8_t)pending;
            b->fail_kind[i] = SF_FAIL_GUARD;
            sf_guard_class(b, (unsigned)offsetof(rb_jit_sf_ctx, cls_array), fail);
            sf_reg_mem(b, 0x89, 2, ins->dst);
            pending += 2;
            break;
        case OP_MOVE:
            sf_reg_mem(b, 0x8b, 0, ins->b);
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case OP_SELF:
            sf_ctx_mem(b, 0x8b, 0, (unsigned)offsetof(rb_jit_sf_ctx, self));
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case SF_OP_CONST_IMM:
            if (ins->literal <= UINT32_MAX) { SF_PUT(b, 0xb8); sf_u32(b, (uint32_t)ins->literal); }
            else { SF_PUT(b, 0x48, 0xb8); sf_u64(b, ins->literal); }
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case SF_OP_CONST_TBL: {
            unsigned off = (unsigned)ins->b * 8u;
            sf_ctx_mem(b, 0x8b, 2, (unsigned)offsetof(rb_jit_sf_ctx, constants));
            if (off < 128) SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)off);
            else { SF_PUT(b, 0x48, 0x8b, 0x82); sf_u32(b, off); }
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        }
        case SF_OP_CONST_STR:
            sf_mov_imm32(b, 6, ins->b);        /* esi = kidx */
            sf_reg_mem(b, 0x8d, 2, ins->dst);  /* rdx = &regs[dst] */
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, const_str), i, pending, 1);
            ++pending;
            break;
        case OP_GET:
            if (!ins->b) {
                sf_reg_mem(b, 0x8b, 0, ins->c);
                sf_reg_mem(b, 0x89, 0, ins->dst);
            } else if (ins->b == 1) {
                SF_PUT(b, 0x48, 0x85, 0xdb); /* test rbx, rbx */
                unsigned slow = sf_jcc8_begin(b, 0x74); /* jz slow */
                sf_outer_mem(b, 0x8b, 0, ins->c);
                sf_reg_mem(b, 0x89, 0, ins->dst);
                unsigned done = sf_jcc8_begin(b, 0xeb); /* jmp done */
                sf_jcc8_end(b, slow);
                sf_mov_imm32(b, 6, ins->b);
                sf_mov_imm32(b, 2, ins->c);
                sf_reg_mem(b, 0x8d, 1, ins->dst);
                sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, get_outer), i, pending, 1);
                sf_jcc8_end(b, done);
            } else {
                sf_mov_imm32(b, 6, ins->b);
                sf_mov_imm32(b, 2, ins->c);
                sf_reg_mem(b, 0x8d, 1, ins->dst);
                sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, get_outer), i, pending, 1);
            }
            ++pending;
            break;
        case OP_SET:
            if (!ins->b) {
                sf_reg_mem(b, 0x8b, 0, ins->a);
                sf_reg_mem(b, 0x89, 0, ins->c);
            } else if (ins->b == 1) {
                SF_PUT(b, 0x48, 0x85, 0xdb); /* test rbx, rbx */
                unsigned slow = sf_jcc8_begin(b, 0x74);
                sf_reg_mem(b, 0x8b, 0, ins->a);
                sf_outer_mem(b, 0x89, 0, ins->c);
                unsigned done = sf_jcc8_begin(b, 0xeb);
                sf_jcc8_end(b, slow);
                sf_mov_imm32(b, 6, ins->b);
                sf_mov_imm32(b, 2, ins->c);
                sf_reg_mem(b, 0x8b, 1, ins->a);
                sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, set_outer), i, pending, 1);
                sf_jcc8_end(b, done);
            } else {
                sf_mov_imm32(b, 6, ins->b);
                sf_mov_imm32(b, 2, ins->c);
                sf_reg_mem(b, 0x8b, 1, ins->a);
                sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, set_outer), i, pending, 1);
            }
            ++pending;
            break;
        case OP_IVAR_GET: {
            unsigned slow[6], ns = 0, done = 0;
            if (!ins->c && (ins->field_slot >= 0 || ins->a)) {
                unsigned foff;
                if (ins->a) {
                    /* Reload after mutations, nested calls and tail switches.
                     * Compare the full Symbol, including its generation. */
                    unsigned slot = ins->a - 1u;
                    sf_ctx_mem(b, 0x8b, 2, (unsigned)offsetof(rb_jit_sf_ctx, self));
                    SF_PUT(b, 0x48, 0x85, 0xd2); slow[ns++] = sf_jcc8_begin(b, 0x74);
                    SF_PUT(b, 0xf6, 0xc2, 7); slow[ns++] = sf_jcc8_begin(b, 0x75);
                    SF_PUT(b, 0x48, 0x8b, 0x52, (uint8_t)offsetof(rb_header, ivars));
                    SF_PUT(b, 0x48, 0x85, 0xd2); slow[ns++] = sf_jcc8_begin(b, 0x74);
                    SF_PUT(b, 0xf6, 0x42, (uint8_t)offsetof(rb_header, flags), RB_TABLE_PAIRS);
                    slow[ns++] = sf_jcc8_begin(b, 0x74);
                    SF_PUT(b, 0x83, 0x7a, (uint8_t)offsetof(rb_table, used), (uint8_t)slot);
                    slow[ns++] = sf_jcc8_begin(b, 0x76); /* used <= slot */
                    SF_PUT(b, 0x48, 0x8b, 0x52, (uint8_t)offsetof(rb_table, pairs));
                    sf_ctx_mem(b, 0x8b, 1, (unsigned)offsetof(rb_jit_sf_ctx, constants));
                    SF_PUT(b, 0x48, 0x8b, 0x89); sf_u32(b, 8u * ins->b);
                    foff = slot * (unsigned)sizeof(rb_name_pair);
                    SF_PUT(b, 0x48, 0x39, 0x8a); sf_u32(b, foff);
                    slow[ns++] = sf_jcc8_begin(b, 0x75);
                    foff += (unsigned)offsetof(rb_name_pair, value);
                } else {
                    foff = (unsigned)offsetof(rb_table, shaped_values) + 8u * (unsigned)ins->field_slot;
                    sf_ctx_mem(b, 0x8b, 2, (unsigned)offsetof(rb_jit_sf_ctx, self_ivars));
                    SF_PUT(b, 0x48, 0x85, 0xd2); slow[ns++] = sf_jcc8_begin(b, 0x74);
                }
                if (foff < 128) SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)foff);
                else { SF_PUT(b, 0x48, 0x8b, 0x82); sf_u32(b, foff); }
                sf_reg_mem(b, 0x89, 0, ins->dst);
                done = sf_jcc8_begin(b, 0xeb);
                while (ns) sf_jcc8_end(b, slow[--ns]);
            }
            sf_mov_imm32(b, 6, ins->b);
            if (ins->c) sf_mov_imm32(b, 2, ins->c);
            else SF_PUT(b, 0x31, 0xd2); /* xor edx, edx */
            sf_reg_mem(b, 0x8d, 1, ins->dst);
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, ivar_get), i, pending, 0);
            if (done) sf_jcc8_end(b, done);
            ++pending;
            break;
        }
        case OP_IVAR_SET:
            sf_mov_imm32(b, 6, ins->b);
            sf_reg_mem(b, 0x8b, 2, ins->a);
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, ivar_set), i, pending, 1);
            ++pending;
            break;
        case SF_OP_CORE:
            sf_ctx_mem(b, 0x8b, 2, (unsigned)offsetof(rb_jit_sf_ctx, s));
            SF_PUT(b, 0x48, 0x8b, 0x82); /* mov rax, [rdx + core[id]] */
            sf_u32(b, (unsigned)offsetof(rb_state, core) + ins->b * 8u);
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case SF_OP_CLASS_MATCH:
            /* r10 survives only the proven branch, jump and next core load.
             * All VM-visible temporaries still live in their usual slots. */
            if (!ins->cond) {
                sf_reg_mem(b, 0x8b, 6, ins->c);
                sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, case_class), i, pending, 0);
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
                SF_PUT(b, 0x48, 0x85, 0xc0); /* test rax, rax */
                sf_jump(b, JE, fail);
                ++b->guard_tests;
                SF_PUT(b, 0x49, 0x89, 0xc2); /* mov r10, rax */
            }
            SF_PUT(b, 0x41, 0xff, 0x45, offsetof(rb_jit_sf_ctx, builtin_sends)); /* incl */
            sf_reg_mem(b, 0x3b, 10, ins->b); /* cmp r10, regs[klass] */
            sf_mov_imm32(b, 0, RB_FALSE);
            sf_mov_imm32(b, 2, RB_TRUE);
            SF_PUT(b, 0x0f, 0x44, 0xc2); /* cmove eax, edx */
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case OP_CONSTANT:
            sf_mov_imm32(b, 6, ins->b);
            sf_reg_mem(b, 0x8d, 2, ins->dst);
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, const_get), i, pending, 1);
            ++pending;
            break;
        case OP_HASH:
            sf_reg_mem(b, 0x8d, 6, ins->dst); /* rsi = &regs[dst] */
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, hash_new), i, pending, 1);
            ++pending;
            break;
        case SF_OP_VARRAY:
            for (unsigned k = 0; k < ins->c; ++k) {
                sf_reg_mem(b, 0x8b, 0, ins->b + k);
                if (!k) SF_PUT(b, 0x48, 0x89, 0x04, 0x24); /* mov [rsp], rax */
                else SF_PUT(b, 0x48, 0x89, 0x44, 0x24, (uint8_t)(k * 8u)); /* mov [rsp+k*8], rax */
            }
            ++pending;
            break;
        case SF_OP_VLOAD:
            if (!ins->b) SF_PUT(b, 0x48, 0x8b, 0x04, 0x24); /* mov rax, [rsp] */
            else SF_PUT(b, 0x48, 0x8b, 0x44, 0x24, (uint8_t)(ins->b * 8u));
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case SF_OP_VNOP:
            ++pending;
            break;
#if RB_JIT_NEURAL
        case SF_OP_VHASH_NEW:
            SF_PUT(b, 0x31, 0xc0);
            sf_v11_rsp_mem(b, 0x89, 0, v11_vmat_rsp_off, 9u); /* vhash_nset = 0 */
            ++pending;
            break;
        case SF_OP_VHASH_SET: {
            unsigned vslot = ins->cond & 1u;
            sf_reg_mem(b, 0x8b, 0, ins->c + 1u);
            sf_v11_rsp_mem(b, 0x89, 0, v11_vmat_rsp_off, 7u + vslot);
            if (ins->dst != ins->c + 1u) sf_reg_mem(b, 0x89, 0, ins->dst);
            sf_mov_imm32(b, 0, vslot + 1u);
            sf_v11_rsp_mem(b, 0x89, 0, v11_vmat_rsp_off, 9u); /* vhash_nset = vslot + 1 */
            ++pending;
            break;
        }
        case SF_OP_VHASH_GET:
            sf_v11_rsp_mem(b, 0x8b, 0, v11_vmat_rsp_off, 7u + (ins->b & 1u));
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case SF_OP_VOBJ_NEW: {
            b->pending[i] = (uint8_t)pending;
            b->fail_kind[i] = SF_FAIL_GUARD;
            SF_PUT(b, 0x49, 0x8b, 0xbd); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, v11_ics));
            SF_PUT(b, 0x48, 0x85, 0xff); sf_jump(b, JE, fail);
            uint32_t ic_off = (uint32_t)ir->v11_vobj.ic_idx * (uint32_t)sizeof(rb_jit_v11_ic);
            if (ic_off) { SF_PUT(b, 0x48, 0x81, 0xc7); sf_u32(b, ic_off); }
            sf_reg_mem(b, 0x8b, 0, ins->b); /* rax = recv (class) */
            SF_PUT(b, 0x48, 0x3b, 0x47, (uint8_t)offsetof(rb_jit_v11_ic, klass));
            sf_jump(b, JNE, fail);
            ++b->guard_tests;
            for (unsigned fk = 0; fk < ir->v11_vobj.nfields; ++fk) {
                if (ir->v11_vobj.field_kind[fk] == 1u) {
                    sf_reg_mem(b, 0x8b, 0, ir->v11_vobj.args_base + ir->v11_vobj.field_arg[fk]);
                } else {
                    rb_value cv = ir->v11_vobj.field_const[fk];
                    if ((int64_t)cv >= INT32_MIN && (int64_t)cv <= INT32_MAX) {
                        SF_PUT(b, 0x48, 0xc7, 0xc0); sf_u32(b, (uint32_t)cv);
                    } else {
                        SF_PUT(b, 0x48, 0xb8); sf_u64(b, cv);
                    }
                }
                sf_v11_rsp_mem(b, 0x89, 0, v11_vmat_rsp_off, fk);
            }
            SF_PUT(b, 0xb8, 0x01, 0x00, 0x00, 0x00);
            sf_v11_rsp_mem(b, 0x89, 0, v11_vmat_rsp_off, 6u); /* vobj_live = 1 */
            SF_PUT(b, 0x49, 0x83, 0x85); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, identities));
            SF_PUT(b, 0x02); /* ctx->identities += 2 */
            sf_add_steps(b, ir->v11_vobj.init_steps);
            ++pending;
            break;
        }
#endif
        case OP_ARRAY:
            sf_reg_mem(b, 0x8d, 6, ins->b);   /* rsi = &regs[b] */
            sf_mov_imm32(b, 2, ins->c);        /* edx = count */
            sf_reg_mem(b, 0x8d, 1, ins->dst);  /* rcx = &regs[dst] */
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, array_new), i, pending, 1);
            ++pending;
            break;
        case OP_JUMP:
            if (ir->is_loop && ins->target == 0 && i + 1 == ir->length) {
                sf_add_steps(b, pending + 1);
                pending = 0;
                SF_PUT(b, 0x41, 0xff, 0xc7); /* inc r15d */
                _Static_assert(RB_JIT_MAX_TRIPS <= INT8_MAX, "signed trip limit immediate");
                SF_PUT(b, 0x41, 0x83, 0xff, RB_JIT_MAX_TRIPS); /* cmp r15d, limit */
                sf_jump(b, JB, 0);
                sf_leave(b, 0, RB_JIT_POLL);
            } else {
                sf_add_steps(b, pending + 1);
                pending = 0;
                sf_jump(b, JMP, ins->target);
            }
            break;
        case OP_KEY_DEFAULT: {
            sf_add_steps(b, pending + 1);
            pending = 0;
            /* Match rb_hash_symbol_get on the keyword packet. Values in
             * locals can already have been changed by earlier defaults. */
            _Static_assert(RB_HASH_SMALL == 2, "two inline keyword slots");
            sf_ctx_mem(b, 0x8b, 2, offsetof(rb_jit_sf_ctx, keywords)); /* rdx = kw */
            SF_PUT(b, 0xf6, 0xc2, 0x07); /* absent keywords are immediate */
            unsigned absent = sf_jcc8_begin(b, 0x75);
            SF_PUT(b, 0x48, 0x85, 0xd2);
            unsigned null_kw = sf_jcc8_begin(b, 0x74);
            SF_PUT(b, 0x80, 0x7a, offsetof(rb_header, type), RB_T_HASH);
            unsigned other = sf_jcc8_begin(b, 0x75);
            SF_PUT(b, 0x48, 0x83, 0x7a, offsetof(rb_hash, table), 0);
            unsigned table = sf_jcc8_begin(b, 0x75);
            sf_ctx_mem(b, 0x8b, 0, offsetof(rb_jit_sf_ctx, code));
            SF_PUT(b, 0x48, 0x8b, 0x40, offsetof(rb_code, local_names));
            SF_PUT(b, 0x48, 0x8b, 0x80); sf_u32(b, ins->a * 8u); /* rax = name */
            for (unsigned k = 0; k < RB_HASH_SMALL; ++k) {
                SF_PUT(b, 0x66, 0x83, 0x7a, offsetof(rb_hash, small_len), (uint8_t)k);
                unsigned done = sf_jcc8_begin(b, 0x76); /* small_len <= k */
                SF_PUT(b, 0x48, 0x39, 0x42, (uint8_t)(offsetof(rb_hash, small[0].key) +
                        k * sizeof(rb_name_pair)));
                unsigned next = sf_jcc8_begin(b, 0x75);
                SF_PUT(b, 0x48, 0x83, 0x7a, (uint8_t)(offsetof(rb_hash, small[0].value) +
                        k * sizeof(rb_name_pair)), RB_UNDEF);
                sf_jump(b, JNE, ins->target);
                sf_jcc8_end(b, next);
                sf_jcc8_end(b, done);
            }
            unsigned miss = sf_jcc8_begin(b, 0xeb);
            sf_jcc8_end(b, table);
            sf_mov_imm32(b, 6, ins->a);
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, key_given), i, 0, 0);
            SF_PUT(b, 0x85, 0xc0); /* test eax, eax */
            sf_jump(b, JNE, ins->target);
            sf_jcc8_end(b, miss);
            sf_jcc8_end(b, other);
            sf_jcc8_end(b, null_kw);
            sf_jcc8_end(b, absent);
            break;
        }
        case OP_BRANCH_FALSE: case OP_BRANCH_TRUE:
            if (ins->opt & SF_OPT_FOLD_CONST) {
                if (ins->literal) {
                    sf_add_steps(b, pending + 1);
                    pending = 0;
                    sf_jump(b, JMP, ins->target);
                } else {
                    ++pending;
                }
                break;
            }
            sf_add_steps(b, pending + 1);
            pending = 0;
            sf_reg_mem(b, 0x8b, 0, ins->a);
            _Static_assert((RB_NIL ^ RB_FALSE) == 8 && (RB_FALSE & 8) != 0, "truth test");
            SF_PUT(b, 0x48, 0x83, 0xc8, 0x08, 0x48, 0x83, 0xf8, RB_FALSE);
            sf_jump(b, op == OP_BRANCH_FALSE ? JE : JNE, ins->target);
            break;
        case RB_Q_FIX_LT_BF: case RB_Q_FIX_GT_BF: {
            unsigned opt = ins->opt;
            int need_fail = !((opt & (SF_OPT_B_FIX | SF_OPT_C_FIX)) == (SF_OPT_B_FIX | SF_OPT_C_FIX));
            if (need_fail) {
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
            }
            if (opt & SF_OPT_C_IMM) {
                sf_reg_mem(b, 0x8b, 0, ins->a);
                if (!(opt & SF_OPT_B_FIX)) {
                    SF_PUT(b, 0xa8, 0x01);
                    sf_jump(b, JE, fail);
                    ++b->guard_tests;
                }
                sf_add_steps(b, pending + 2);
                pending = 0;
                sf_rax_imm(b, 0xf8, 0x3d, (int64_t)ins->literal);
            } else {
                sf_guard_fixpair(b, ins->a, ins->b, opt, fail);
                sf_add_steps(b, pending + 2);
                pending = 0;
                SF_PUT(b, 0x48, 0x39, 0xc8); /* cmp rax, rcx */
            }
            sf_jump(b, op == RB_Q_FIX_LT_BF ? JGE : JLE, ins->target);
            break;
        }
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
        case RB_Q_FIX_AND: case RB_Q_FIX_OR: case RB_Q_FIX_XOR:
        case RB_Q_FIX_DIV: case RB_Q_FIX_MOD: case RB_Q_FIX_MOD_K: {
            unsigned opt = ins->opt;
            int can_ovf = (op == RB_Q_FIX_ADD || op == RB_Q_FIX_SUB || op == RB_Q_FIX_MUL ||
                           op == RB_Q_FIX_DIV || op == RB_Q_FIX_MOD || op == RB_Q_FIX_MOD_K);
            int need_fail = can_ovf ||
                ((opt & (SF_OPT_B_FIX | SF_OPT_C_FIX)) != (SF_OPT_B_FIX | SF_OPT_C_FIX));
            if (need_fail) {
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
            }
            if (opt & SF_OPT_C_IMM) {
                int64_t imm = (int64_t)ins->literal;
                sf_reg_mem(b, 0x8b, 0, ins->b);
                if (!(opt & SF_OPT_B_FIX)) {
                    SF_PUT(b, 0xa8, 0x01);
                    sf_jump(b, JE, fail);
                    ++b->guard_tests;
                }
                if (op == RB_Q_FIX_ADD) {
                    if (imm) { sf_rax_imm(b, 0xc0, 0x05, imm); sf_jump(b, JO, fail); }
                } else if (op == RB_Q_FIX_SUB) {
                    if (imm) { sf_rax_imm(b, 0xe8, 0x2d, imm); sf_jump(b, JO, fail); }
                } else if (op == RB_Q_FIX_MUL) {
                    SF_PUT(b, 0x48, 0xff, 0xc8); /* dec rax */
                    if (imm >= INT8_MIN && imm <= INT8_MAX)
                        SF_PUT(b, 0x48, 0x6b, 0xc0, (uint8_t)(int8_t)imm);
                    else { SF_PUT(b, 0x48, 0x69, 0xc0); sf_u32(b, (uint32_t)(int32_t)imm); }
                    sf_jump(b, JO, fail);
                    SF_PUT(b, 0x48, 0xff, 0xc0); /* inc rax */
                } else if (op == RB_Q_FIX_AND) {
                    sf_rax_imm(b, 0xe0, 0x25, imm);
                } else if (op == RB_Q_FIX_OR) {
                    sf_rax_imm(b, 0xc8, 0x0d, imm);
                } else { /* RB_Q_FIX_XOR (imm has tag bit cleared) */
                    sf_rax_imm(b, 0xf0, 0x35, imm);
                }
                sf_reg_mem(b, 0x89, 0, ins->dst);
                ++pending;
                break;
            }
            sf_guard_fixpair(b, ins->b, ins->c, opt, fail);
            if (op == RB_Q_FIX_ADD) {
                SF_PUT(b, 0x48, 0xff, 0xc9, 0x48, 0x01, 0xc8);
                sf_jump(b, JO, fail);
            } else if (op == RB_Q_FIX_SUB) {
                SF_PUT(b, 0x48, 0xff, 0xc9, 0x48, 0x29, 0xc8);
                sf_jump(b, JO, fail);
            } else if (op == RB_Q_FIX_MUL) {
                SF_PUT(b, 0x48, 0xff, 0xc8, 0x48, 0xd1, 0xf9, 0x48, 0x0f, 0xaf, 0xc1);
                sf_jump(b, JO, fail);
                SF_PUT(b, 0x48, 0xff, 0xc0);
            } else if (op == RB_Q_FIX_AND) {
                SF_PUT(b, 0x48, 0x21, 0xc8);
            } else if (op == RB_Q_FIX_OR) {
                SF_PUT(b, 0x48, 0x09, 0xc8);
            } else if (op == RB_Q_FIX_XOR) {
                SF_PUT(b, 0x48, 0x31, 0xc8, 0x48, 0x83, 0xc8, 0x01);
            } else if (op == RB_Q_FIX_DIV) {
                SF_PUT(b, 0x48, 0xd1, 0xf8, 0x48, 0xd1, 0xf9); /* sar rax,1; sar rcx,1 */
                sf_jump(b, JE, fail);
                SF_PUT(b, 0x48, 0x99, 0x48, 0xf7, 0xf9,        /* cqo; idiv rcx */
                       0x48, 0x85, 0xd2, 0x74, 0x08,           /* test rdx,rdx; jz +8 */
                       0x48, 0x31, 0xca, 0x79, 0x03,           /* xor rdx,rcx; jns +3 */
                       0x48, 0xff, 0xc8,                       /* dec rax */
                       0x48, 0x01, 0xc0);                      /* add rax, rax */
                sf_jump(b, JO, fail);
                SF_PUT(b, 0x48, 0x83, 0xc8, 0x01);             /* or rax, 1 */
            } else { /* RB_Q_FIX_MOD / RB_Q_FIX_MOD_K */
                SF_PUT(b, 0x48, 0xd1, 0xf8, 0x48, 0xd1, 0xf9);
                sf_jump(b, JE, fail);
                SF_PUT(b, 0x48, 0x99, 0x48, 0xf7, 0xf9,
                       0x48, 0x85, 0xd2, 0x74, 0x0b,
                       0x48, 0x89, 0xd0, 0x48, 0x31, 0xc8,
                       0x79, 0x03, 0x48, 0x01, 0xca,
                       0x48, 0x8d, 0x44, 0x12, 0x01);
            }
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        }
        case RB_Q_FIX_MOD_POW2: case RB_Q_FIX_DIV_POW2: {
            unsigned opt = ins->opt;
            int need_fail = !((opt & (SF_OPT_B_FIX | SF_OPT_B_NONNEG)) == (SF_OPT_B_FIX | SF_OPT_B_NONNEG));
            if (need_fail) {
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
            }
            sf_reg_mem(b, 0x8b, 0, ins->b);
            if (!(opt & SF_OPT_B_FIX)) {
                SF_PUT(b, 0xa8, 0x01);
                sf_jump(b, JE, fail);
                ++b->guard_tests;
            }
            if (!(opt & SF_OPT_B_NONNEG)) {
                SF_PUT(b, 0x48, 0x85, 0xc0);
                sf_jump(b, JS, fail);
                ++b->guard_tests;
            }
            if (op == RB_Q_FIX_MOD_POW2) {
                SF_PUT(b, 0x48, 0x25); sf_u32(b, ins->c);
            } else {
                SF_PUT(b, 0x48, 0xc1, 0xe8, (uint8_t)ins->c, 0x48, 0x83, 0xc8, 0x01);
            }
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        }
        case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
        case RB_Q_FIX_GT: case RB_Q_FIX_GE: {
            unsigned opt = ins->opt;
            int need_fail = ((opt & (SF_OPT_B_FIX | SF_OPT_C_FIX)) != (SF_OPT_B_FIX | SF_OPT_C_FIX));
            if (need_fail) {
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
            }
            if (opt & SF_OPT_C_IMM) {
                sf_reg_mem(b, 0x8b, 0, ins->b);
                if (!(opt & SF_OPT_B_FIX)) {
                    SF_PUT(b, 0xa8, 0x01);
                    sf_jump(b, JE, fail);
                    ++b->guard_tests;
                }
                sf_rax_imm(b, 0xf8, 0x3d, (int64_t)ins->literal);
            } else {
                sf_guard_fixpair(b, ins->b, ins->c, opt, fail);
                SF_PUT(b, 0x48, 0x39, 0xc8); /* cmp rax, rcx */
            }
            SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
            SF_PUT(b, 0xba); sf_u32(b, RB_TRUE);
            SF_PUT(b, 0x0f, (uint8_t)(x64_cc[ins->cond] - 0x40), 0xc2); /* cmovcc eax, edx */
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        }
        case RB_Q_OBJ_EQ: case RB_Q_OBJ_NEQ: {
            unsigned opt = ins->opt;
            if (opt & SF_OPT_FOLD_CONST) {
                SF_PUT(b, 0xb8); sf_u32(b, (uint32_t)ins->literal);
                sf_reg_mem(b, 0x89, 0, ins->dst);
                ++pending;
                break;
            }
            if (opt & SF_OPT_C_NIL) {
                sf_reg_mem(b, 0x8b, 0, ins->b);
                SF_PUT(b, 0x48, 0x83, 0xf8, RB_NIL);
                if (ins->cond) {
                    SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
                    SF_PUT(b, 0xba); sf_u32(b, RB_TRUE);
                    SF_PUT(b, 0x0f, op == RB_Q_OBJ_EQ ? 0x44 : 0x45, 0xc2);
                    sf_reg_mem(b, 0x89, 0, ins->dst);
                    ++pending;
                    break;
                }
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
                unsigned is_nil = sf_jcc8_begin(b, 0x74);
                unsigned non_nil1 = 0, non_nil2 = 0, non_nil3 = 0;
                if (op == RB_Q_OBJ_EQ) {
                    SF_PUT(b, 0x48, 0x83, 0xf8, RB_TRUE);
                    non_nil1 = sf_jcc8_begin(b, 0x74);
                    SF_PUT(b, 0x48, 0x83, 0xf8, RB_FALSE);
                    non_nil2 = sf_jcc8_begin(b, 0x74);
                    SF_PUT(b, 0x3c, (uint8_t)RB_SYMBOL_TAG); /* cmp al, RB_SYMBOL_TAG */
                    non_nil3 = sf_jcc8_begin(b, 0x74);
                }
                SF_PUT(b, 0xa8, 0x01); /* test al, 1 */
                sf_jump(b, JE, fail);
                if (op == RB_Q_OBJ_EQ) {
                    sf_jcc8_end(b, non_nil1); sf_jcc8_end(b, non_nil2); sf_jcc8_end(b, non_nil3);
                }
                SF_PUT(b, 0xb8); sf_u32(b, op == RB_Q_OBJ_EQ ? RB_FALSE : RB_TRUE);
                unsigned done = sf_jcc8_begin(b, 0xeb);
                sf_jcc8_end(b, is_nil);
                SF_PUT(b, 0xb8); sf_u32(b, op == RB_Q_OBJ_EQ ? RB_TRUE : RB_FALSE);
                sf_jcc8_end(b, done);
                sf_reg_mem(b, 0x89, 0, ins->dst);
                ++b->guard_tests;
                ++pending;
                break;
            }
            if (ins->cond == 2) {
                sf_reg_mem(b, 0x8b, 0, ins->b);
                sf_reg_mem(b, 0x8b, 1, ins->c);
                SF_PUT(b, 0x48, 0x39, 0xc8); /* cmp rax, rcx */
                SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
                SF_PUT(b, 0xba); sf_u32(b, RB_TRUE);
                SF_PUT(b, 0x0f, op == RB_Q_OBJ_EQ ? 0x44 : 0x45, 0xc2);
                sf_reg_mem(b, 0x89, 0, ins->dst);
                ++pending;
                break;
            }
            b->pending[i] = (uint8_t)pending;
            b->fail_kind[i] = SF_FAIL_GUARD;
            sf_reg_mem(b, 0x8b, 0, ins->b); /* recv */
            sf_reg_mem(b, 0x8b, 1, ins->c); /* other */
            SF_PUT(b, 0x48, 0x83, 0xf8, RB_NIL);
            unsigned fast1 = sf_jcc8_begin(b, 0x74);
            unsigned fast2 = 0, fast3 = 0, fast3b = 0;
            if (op == RB_Q_OBJ_EQ) {
                SF_PUT(b, 0x48, 0x83, 0xf8, RB_TRUE);
                fast2 = sf_jcc8_begin(b, 0x74);
                SF_PUT(b, 0x48, 0x83, 0xf8, RB_FALSE);
                fast3 = sf_jcc8_begin(b, 0x74);
                SF_PUT(b, 0x3c, (uint8_t)RB_SYMBOL_TAG);
                fast3b = sf_jcc8_begin(b, 0x74);
            }
            SF_PUT(b, 0xa8, 0x01); /* test al, 1 */
            sf_jump(b, JE, fail);
            SF_PUT(b, 0xf6, 0xc1, 0x01); /* test cl, 1 */
            unsigned fast4 = sf_jcc8_begin(b, 0x75);
            SF_PUT(b, 0x48, 0x83, 0xf9, RB_NIL);
            sf_jump(b, JNE, fail);
            sf_jcc8_end(b, fast1);
            if (op == RB_Q_OBJ_EQ) {
                sf_jcc8_end(b, fast2); sf_jcc8_end(b, fast3); sf_jcc8_end(b, fast3b);
            }
            sf_jcc8_end(b, fast4);
            SF_PUT(b, 0x48, 0x39, 0xc8); /* cmp rax, rcx */
            SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
            SF_PUT(b, 0xba); sf_u32(b, RB_TRUE);
            SF_PUT(b, 0x0f, op == RB_Q_OBJ_EQ ? 0x44 : 0x45, 0xc2); /* cmove/cmovne eax, edx */
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++b->guard_tests;
            ++pending;
            break;
        }
        case RB_Q_STR_BYTESIZE:
            sf_reg_mem(b, 0x8b, 2, ins->b);
            if (!(ins->opt & SF_OPT_B_CLASS)) {
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
                sf_guard_class(b, (unsigned)offsetof(rb_jit_sf_ctx, cls_string), fail);
            }
            SF_PUT(b, 0x8b, 0x42, (uint8_t)offsetof(rb_string, length)); /* mov eax, [rdx+len] */
            SF_PUT(b, 0x48, 0x8d, 0x44, 0x00, 0x01); /* lea rax, [rax+rax+1] */
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case RB_Q_ARR_LEN: case RB_Q_ARR_EMPTY:
            sf_reg_mem(b, 0x8b, 2, ins->b);
            if (!(ins->opt & SF_OPT_B_CLASS)) {
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
                sf_guard_class(b, (unsigned)offsetof(rb_jit_sf_ctx, cls_array), fail);
            }
            SF_PUT(b, 0x8b, 0x42, (uint8_t)offsetof(rb_array, length));
            if (op == RB_Q_ARR_LEN) {
                SF_PUT(b, 0x48, 0x8d, 0x44, 0x00, 0x01);
            } else {
                SF_PUT(b, 0x85, 0xc0);
                SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
                SF_PUT(b, 0xba); sf_u32(b, RB_TRUE);
                SF_PUT(b, 0x0f, 0x44, 0xc2);
            }
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case RB_Q_ARR_AT: {
            unsigned opt = ins->opt;
            int need_fail = !((opt & (SF_OPT_B_CLASS | SF_OPT_IN_BOUNDS)) ==
                              (SF_OPT_B_CLASS | SF_OPT_IN_BOUNDS));
            if (need_fail) {
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
            }
            sf_reg_mem(b, 0x8b, 2, ins->b);
            if (!(opt & SF_OPT_B_CLASS))
                sf_guard_class(b, (unsigned)offsetof(rb_jit_sf_ctx, cls_array), fail);
            if (opt & SF_OPT_IN_BOUNDS) {
                unsigned off = (unsigned)ins->literal * 8u;
                SF_PUT(b, 0x48, 0x8b, 0x52, (uint8_t)offsetof(rb_array, items));
                if (off < 128) SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)off);
                else { SF_PUT(b, 0x48, 0x8b, 0x82); sf_u32(b, off); }
                sf_reg_mem(b, 0x89, 0, ins->dst);
                ++pending;
                break;
            }
            if (opt & SF_OPT_C_IMM) {
                uint32_t k = (uint32_t)ins->literal;
                unsigned off = k * 8u;
                SF_PUT(b, 0x8b, 0x42, (uint8_t)offsetof(rb_array, length)); /* mov eax, [rdx+len] */
                if (k <= 127) SF_PUT(b, 0x83, 0xf8, (uint8_t)k);
                else { SF_PUT(b, 0x3d); sf_u32(b, k); }
                sf_jump(b, 0x86, fail); /* jbe fail (length <= k) */
                ++b->guard_tests;
                SF_PUT(b, 0x48, 0x8b, 0x52, (uint8_t)offsetof(rb_array, items));
                if (off < 128) SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)off);
                else { SF_PUT(b, 0x48, 0x8b, 0x82); sf_u32(b, off); }
                sf_reg_mem(b, 0x89, 0, ins->dst);
                ++pending;
                break;
            }
            sf_reg_mem(b, 0x8b, 1, ins->c);
            if (!(opt & SF_OPT_C_FIX)) {
                SF_PUT(b, 0xf6, 0xc1, 0x01); /* test cl, 1 */
                sf_jump(b, JE, fail);
                ++b->guard_tests;
            }
            SF_PUT(b, 0x48, 0xd1, 0xf9); /* sar rcx, 1 */
            SF_PUT(b, 0x8b, 0x42, (uint8_t)offsetof(rb_array, length)); /* mov eax, [rdx+len] */
            SF_PUT(b, 0x48, 0x39, 0xc1); /* cmp rcx, rax (unsigned catches negative too!) */
            sf_jump(b, JB ^ 1, fail);    /* jae fail */
            SF_PUT(b, 0x48, 0x8b, 0x52, (uint8_t)offsetof(rb_array, items),
                   0x48, 0x8b, 0x04, 0xca); /* mov rdx,[rdx+items]; mov rax,[rdx+rcx*8] */
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++b->guard_tests;
            ++pending;
            break;
        }
        case RB_Q_HASH_LEN: {
            sf_reg_mem(b, 0x8b, 2, ins->b);
            if (!(ins->opt & SF_OPT_B_CLASS)) {
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
                sf_guard_class(b, (unsigned)offsetof(rb_jit_sf_ctx, cls_hash), fail);
            }
            SF_PUT(b, 0x48, 0x8b, 0x4a, (uint8_t)offsetof(rb_hash, table));
            SF_PUT(b, 0x48, 0x85, 0xc9);
            unsigned small = sf_jcc8_begin(b, 0x74);
            SF_PUT(b, 0x8b, 0x41, (uint8_t)offsetof(rb_table, live));
            unsigned tag = sf_jcc8_begin(b, 0xeb);
            sf_jcc8_end(b, small);
            SF_PUT(b, 0x0f, 0xb7, 0x42, (uint8_t)offsetof(rb_hash, small_len));
            sf_jcc8_end(b, tag);
            SF_PUT(b, 0x48, 0x8d, 0x44, 0x00, 0x01);
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        }
        case RB_Q_STR_ADD:
            if (ins->cond) {
                /* Polymorphic + fast path for Fixnum + Fixnum (avoids helper call). */
                sf_reg_mem(b, 0x8b, 0, ins->b); /* rax = recv */
                sf_reg_mem(b, 0x8b, 1, ins->a); /* rcx = arg */
                SF_PUT(b, 0x48, 0x89, 0xc2, 0x48, 0x21, 0xca, 0xf6, 0xc2, 0x01); /* rdx=rax&rcx; test dl,1 */
                unsigned slow1 = sf_jcc8_begin(b, 0x74); /* jz slow */
                SF_PUT(b, 0x48, 0xff, 0xc9, 0x48, 0x01, 0xc8); /* dec rcx; add rax, rcx */
                unsigned slow2 = sf_jcc8_begin(b, 0x70); /* jo slow */
                sf_reg_mem(b, 0x89, 0, ins->dst);
                unsigned done = sf_jcc32_begin(b, JMP);
                sf_jcc8_end(b, slow1);
                sf_jcc8_end(b, slow2);
                sf_reg_mem(b, 0x8b, 6, ins->b);
                sf_reg_mem(b, 0x8b, 2, ins->a);
                sf_mov_imm32(b, 1, ins->c);
                sf_reg_mem(b, 0x8d, 8, ins->dst);
                sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, str_add), i, pending, 1);
                sf_jcc32_end(b, done);
                ++pending;
                break;
            }
            sf_reg_mem(b, 0x8b, 6, ins->b);   /* rsi = recv */
            sf_reg_mem(b, 0x8b, 2, ins->a);   /* rdx = arg (sp->args) */
            sf_mov_imm32(b, 1, ins->c);       /* ecx = ordinal */
            sf_reg_mem(b, 0x8d, 8, ins->dst); /* r8 = &regs[dst] */
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, str_add), i, pending, 1);
            ++pending;
            break;
        case RB_Q_STR_EQ:
            if (ins->cond) {
                sf_reg_mem(b, 0x8b, 0, ins->b);
                SF_PUT(b, 0x48, 0x83, 0xf8, RB_NIL);
                SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
                SF_PUT(b, 0xba); sf_u32(b, RB_TRUE);
                SF_PUT(b, 0x0f, 0x44, 0xc2); /* cmove eax, edx */
                sf_reg_mem(b, 0x89, 0, ins->dst);
                ++pending;
                break;
            }
            sf_reg_mem(b, 0x8b, 6, ins->b);
            sf_reg_mem(b, 0x8b, 2, ins->c);
            sf_reg_mem(b, 0x8d, 1, ins->dst);
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, str_eq), i, pending, 1);
            ++pending;
            break;
        case RB_Q_HASH_GET:
        case RB_Q_HASH_KEY: {
            unsigned opt = ins->opt;
            int is_key = op == RB_Q_HASH_KEY;
#if RB_JIT_NEURAL
            if (!(ir->plan & SF_PLAN_NOHASH) && (opt & (SF_OPT_KEY_SYM | SF_OPT_KEY_INTERNED | SF_OPT_KEY_FIX))) {
#else
            if (opt & (SF_OPT_KEY_SYM | SF_OPT_KEY_INTERNED | SF_OPT_KEY_FIX)) {
#endif
                unsigned slows[14], ns = 0;
                sf_reg_mem(b, 0x8b, 2, ins->b); /* rdx = recv */
                if (!(opt & SF_OPT_B_CLASS))
                    ns = sf_guard_class_slow(b, (unsigned)offsetof(rb_jit_sf_ctx, cls_hash), slows, ns);
                /* !(h->flags & RB_HASH_IDENTITY) && h->table == NULL */
                SF_PUT(b, 0xf6, 0x42, (uint8_t)offsetof(rb_hash, flags), (uint8_t)RB_HASH_IDENTITY);
                slows[ns++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x48, 0x83, 0x7a, (uint8_t)offsetof(rb_hash, table), 0x00);
                slows[ns++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x0f, 0xb7, 0x42, (uint8_t)offsetof(rb_hash, small_len)); /* eax = small_len */
                sf_reg_mem(b, 0x8b, 6, ins->c); /* rsi = key */
                SF_PUT(b, 0x85, 0xc0);          /* test eax, eax */
                unsigned miss0 = sf_jcc8_begin(b, 0x74);
                SF_PUT(b, 0x48, 0x39, 0x72, (uint8_t)offsetof(rb_hash, small[0].key));
                unsigned try1 = sf_jcc8_begin(b, 0x75);
                if (is_key) {
                    if (ins->cond) {
                        SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_hash, small[0].value));
                        sf_ctx_mem(b, 0x89, 0, (unsigned)offsetof(rb_jit_sf_ctx, hash_cached_val));
                    }
                    SF_PUT(b, 0xb8); sf_u32(b, RB_TRUE);
                }
                else SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_hash, small[0].value));
                unsigned hit0 = sf_jcc32_begin(b, JMP);
                sf_jcc8_end(b, try1);
                SF_PUT(b, 0x83, 0xf8, 0x02); /* cmp eax, 2 */
                unsigned miss1 = sf_jcc8_begin(b, 0x75);
                SF_PUT(b, 0x48, 0x39, 0x72, (uint8_t)offsetof(rb_hash, small[1].key));
                unsigned miss2 = sf_jcc8_begin(b, 0x75);
                if (is_key) {
                    if (ins->cond) {
                        SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_hash, small[1].value));
                        sf_ctx_mem(b, 0x89, 0, (unsigned)offsetof(rb_jit_sf_ctx, hash_cached_val));
                    }
                    SF_PUT(b, 0xb8); sf_u32(b, RB_TRUE);
                }
                else SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_hash, small[1].value));
                unsigned hit1 = sf_jcc32_begin(b, JMP);
                sf_jcc8_end(b, miss0);
                sf_jcc8_end(b, miss1);
                sf_jcc8_end(b, miss2);
                if (!is_key && !(opt & SF_OPT_HASH_DEFAULT)) {
                    slows[ns++] = sf_jcc32_begin(b, JMP);
                } else {
                    if (opt & SF_OPT_KEY_INTERNED) {
                        /* Verify every small[0..eax-1].key is disjoint from this fstring. */
                        SF_PUT(b, 0x85, 0xc0);
                        unsigned empty = sf_jcc32_begin(b, JE);
                        SF_PUT(b, 0x4c, 0x8d, 0x42, (uint8_t)offsetof(rb_hash, small)); /* lea r8,[rdx+small] */
                        unsigned loop_top = b->size;
                        SF_PUT(b, 0x49, 0x8b, 0x08); /* mov rcx, [r8] */
                        SF_PUT(b, 0xf6, 0xc1, 0x01); /* test cl, 1 (Fixnum disjoint) */
                        unsigned dj1 = sf_jcc8_begin(b, 0x75);
                        SF_PUT(b, 0x80, 0xf9, (uint8_t)RB_SYMBOL_TAG); /* cmp cl, RB_SYMBOL_TAG */
                        unsigned dj2 = sf_jcc8_begin(b, 0x74);
                        SF_PUT(b, 0x48, 0x85, 0xc9); /* test rcx, rcx */
                        slows[ns++] = sf_jcc32_begin(b, JE);
                        SF_PUT(b, 0xf6, 0xc1, 0x07); /* test cl, 7 */
                        slows[ns++] = sf_jcc32_begin(b, JNE);
                        SF_PUT(b, 0x80, 0x79, (uint8_t)offsetof(rb_header, type), (uint8_t)RB_T_STRING);
                        slows[ns++] = sf_jcc32_begin(b, JNE);
                        SF_PUT(b, 0xf6, 0x41, (uint8_t)offsetof(rb_string, flags), (uint8_t)RB_STR_INTERNED);
                        slows[ns++] = sf_jcc32_begin(b, JE);
                        SF_PUT(b, 0x66, 0x83, 0x79, (uint8_t)offsetof(rb_string, encoding), (uint8_t)ins->field_slot);
                        slows[ns++] = sf_jcc32_begin(b, JNE);
                        sf_jcc8_end(b, dj1);
                        sf_jcc8_end(b, dj2);
                        SF_PUT(b, 0x49, 0x83, 0xc0, (uint8_t)sizeof(rb_name_pair)); /* add r8, 16 */
                        SF_PUT(b, 0xff, 0xc8); /* dec eax */
                        int8_t back = (int8_t)((int)loop_top - (int)(b->size + 2u));
                        SF_PUT(b, 0x75, (uint8_t)back); /* jnz loop_top */
                        sf_jcc32_end(b, empty);
                    }
                    if (is_key) {
                        SF_PUT(b, 0xb8); sf_u32(b, RB_FALSE);
                    } else {
                        SF_PUT(b, 0x48, 0x83, 0x7a, (uint8_t)offsetof(rb_hash, default_proc), (uint8_t)RB_NIL);
                        slows[ns++] = sf_jcc32_begin(b, JNE);
                        SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_hash, default_value));
                    }
                }
                sf_jcc32_end(b, hit0);
                sf_jcc32_end(b, hit1);
                sf_reg_mem(b, 0x89, 0, ins->dst);
                unsigned done = sf_jcc32_begin(b, JMP);
                for (unsigned k = 0; k < ns; ++k) sf_jcc32_end(b, slows[k]);
                sf_reg_mem(b, 0x8b, 6, ins->b);
                sf_reg_mem(b, 0x8b, 2, ins->c);
                sf_reg_mem(b, 0x8d, 1, ins->dst);
                sf_call_helper(b, (unsigned)(is_key ? offsetof(rb_jit_helpers, hash_key)
                                                    : offsetof(rb_jit_helpers, hash_get)),
                               i, pending, 1);
                sf_jcc32_end(b, done);
                ++pending;
                break;
            }
            sf_reg_mem(b, 0x8b, 6, ins->b);
            sf_reg_mem(b, 0x8b, 2, ins->c);
            sf_reg_mem(b, 0x8d, 1, ins->dst);
            sf_call_helper(b, (unsigned)(is_key ? offsetof(rb_jit_helpers, hash_key)
                                                : offsetof(rb_jit_helpers, hash_get)),
                           i, pending, 1);
            ++pending;
            break;
        }
        case RB_Q_HASH_SET: {
            unsigned opt = ins->opt;
            if (opt & (SF_OPT_HASH_FRESH0 | SF_OPT_HASH_FRESH1)) {
                unsigned slot = (opt & SF_OPT_HASH_FRESH0) ? 0u : 1u;
                unsigned ok = (unsigned)(slot ? offsetof(rb_hash, small[1].key)
                                              : offsetof(rb_hash, small[0].key));
                unsigned ov = (unsigned)(slot ? offsetof(rb_hash, small[1].value)
                                              : offsetof(rb_hash, small[0].value));
                sf_reg_mem(b, 0x8b, 2, ins->b);       /* rdx = fresh hash */
                sf_reg_mem(b, 0x8b, 0, ins->c);       /* rax = key */
                sf_reg_mem(b, 0x8b, 1, ins->c + 1u);  /* rcx = val */
                SF_PUT(b, 0x48, 0x89, 0x42, (uint8_t)ok);
                SF_PUT(b, 0x48, 0x89, 0x4a, (uint8_t)ov);
                SF_PUT(b, 0x66, 0xc7, 0x42, (uint8_t)offsetof(rb_hash, small_len),
                       (uint8_t)(slot + 1u), 0x00);
                sf_reg_mem(b, 0x89, 1, ins->dst);
                ++pending;
                break;
            }
#if RB_JIT_NEURAL
            if (!(ir->plan & SF_PLAN_NOHASH) && (opt & (SF_OPT_KEY_SYM | SF_OPT_KEY_INTERNED | SF_OPT_KEY_FIX))) {
#else
            if (opt & (SF_OPT_KEY_SYM | SF_OPT_KEY_INTERNED | SF_OPT_KEY_FIX)) {
#endif
                unsigned slows[12], ns = 0;
                sf_reg_mem(b, 0x8b, 2, ins->b); /* rdx = recv */
                if (!(opt & SF_OPT_B_CLASS))
                    ns = sf_guard_class_slow(b, (unsigned)offsetof(rb_jit_sf_ctx, cls_hash), slows, ns);
                SF_PUT(b, 0xf6, 0x42, (uint8_t)offsetof(rb_header, flags), (uint8_t)RB_OBJ_FROZEN);
                slows[ns++] = sf_jcc32_begin(b, JNE);
                slows[ns++] = sf_emit_wb_guard(b);
                SF_PUT(b, 0xf6, 0x42, (uint8_t)offsetof(rb_hash, flags), (uint8_t)RB_HASH_IDENTITY);
                slows[ns++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x48, 0x83, 0x7a, (uint8_t)offsetof(rb_hash, table), 0x00);
                slows[ns++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x0f, 0xb7, 0x42, (uint8_t)offsetof(rb_hash, small_len));
                SF_PUT(b, 0x85, 0xc0);
                slows[ns++] = sf_jcc32_begin(b, JE);
                sf_reg_mem(b, 0x8b, 6, ins->c);      /* rsi = key */
                sf_reg_mem(b, 0x8b, 1, ins->c + 1u); /* rcx = val */
                SF_PUT(b, 0x48, 0x39, 0x72, (uint8_t)offsetof(rb_hash, small[0].key));
                unsigned try1 = sf_jcc8_begin(b, 0x75);
                SF_PUT(b, 0x48, 0x89, 0x4a, (uint8_t)offsetof(rb_hash, small[0].value));
                unsigned hit0 = sf_jcc8_begin(b, 0xeb);
                sf_jcc8_end(b, try1);
                SF_PUT(b, 0x83, 0xf8, 0x02);
                slows[ns++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x48, 0x39, 0x72, (uint8_t)offsetof(rb_hash, small[1].key));
                slows[ns++] = sf_jcc32_begin(b, JNE);
                SF_PUT(b, 0x48, 0x89, 0x4a, (uint8_t)offsetof(rb_hash, small[1].value));
                sf_jcc8_end(b, hit0);
                sf_reg_mem(b, 0x89, 1, ins->dst);
                unsigned done = sf_jcc32_begin(b, JMP);
                for (unsigned k = 0; k < ns; ++k) sf_jcc32_end(b, slows[k]);
                sf_reg_mem(b, 0x8b, 6, ins->b);
                sf_reg_mem(b, 0x8b, 2, ins->c);
                sf_reg_mem(b, 0x8b, 1, ins->c + 1u);
                sf_reg_mem(b, 0x8d, 8, ins->dst);
                sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, hash_set), i, pending, 1);
                sf_jcc32_end(b, done);
                ++pending;
                break;
            }
            sf_reg_mem(b, 0x8b, 6, ins->b);       /* rsi = recv */
            sf_reg_mem(b, 0x8b, 2, ins->c);       /* rdx = key */
            sf_reg_mem(b, 0x8b, 1, ins->c + 1u);  /* rcx = val */
            sf_reg_mem(b, 0x8d, 8, ins->dst);     /* r8 = &regs[dst] */
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, hash_set), i, pending, 1);
            ++pending;
            break;
        }
        case RB_Q_ARR_SET: {
            unsigned opt = ins->opt;
            unsigned slows[10], ns = 0;
            sf_reg_mem(b, 0x8b, 2, ins->b); /* rdx = recv */
            if (!(opt & SF_OPT_B_CLASS))
                ns = sf_guard_class_slow(b, (unsigned)offsetof(rb_jit_sf_ctx, cls_array), slows, ns);
            SF_PUT(b, 0xf6, 0x42, (uint8_t)offsetof(rb_header, flags), (uint8_t)RB_OBJ_FROZEN);
            slows[ns++] = sf_jcc32_begin(b, JNE);
            slows[ns++] = sf_emit_wb_guard(b);
            sf_reg_mem(b, 0x8b, 1, ins->c); /* rcx = idx */
            if (!(opt & SF_OPT_C_FIX)) {
                SF_PUT(b, 0xf6, 0xc1, 0x01);
                slows[ns++] = sf_jcc32_begin(b, JE);
            }
            SF_PUT(b, 0x48, 0xd1, 0xf9); /* sar rcx, 1 */
            SF_PUT(b, 0x8b, 0x42, (uint8_t)offsetof(rb_array, length)); /* eax = length */
            SF_PUT(b, 0x48, 0x39, 0xc1); /* cmp rcx, rax */
            slows[ns++] = sf_jcc32_begin(b, JB ^ 1); /* jae slow */
            SF_PUT(b, 0x48, 0x83, 0x7a, (uint8_t)offsetof(rb_array, mutation), 0xff);
            slows[ns++] = sf_jcc32_begin(b, JE);
            SF_PUT(b, 0x48, 0x8b, 0x42, (uint8_t)offsetof(rb_array, items)); /* rax = items */
            sf_reg_mem(b, 0x8b, 6, ins->c + 1u); /* rsi = val */
            SF_PUT(b, 0x48, 0x89, 0x34, 0xc8); /* mov [rax + rcx*8], rsi */
            SF_PUT(b, 0x48, 0xff, 0x42, (uint8_t)offsetof(rb_array, mutation));
            sf_reg_mem(b, 0x89, 6, ins->dst);
            unsigned done = sf_jcc32_begin(b, JMP);
            for (unsigned k = 0; k < ns; ++k) sf_jcc32_end(b, slows[k]);
            sf_reg_mem(b, 0x8b, 6, ins->b);
            sf_reg_mem(b, 0x8b, 2, ins->c);
            sf_reg_mem(b, 0x8b, 1, ins->c + 1u);
            sf_reg_mem(b, 0x8d, 8, ins->dst);
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, arr_set), i, pending, 1);
            sf_jcc32_end(b, done);
            ++pending;
            break;
        }
        case RB_Q_ARR_PUSH:
            if (ins->c == 1) {
                unsigned opt = ins->opt;
                unsigned slows[10], ns = 0;
                sf_reg_mem(b, 0x8b, 2, ins->b); /* rdx = recv */
                if (!(opt & SF_OPT_B_CLASS))
                    ns = sf_guard_class_slow(b, (unsigned)offsetof(rb_jit_sf_ctx, cls_array), slows, ns);
                SF_PUT(b, 0xf6, 0x42, (uint8_t)offsetof(rb_header, flags), (uint8_t)RB_OBJ_FROZEN);
                slows[ns++] = sf_jcc32_begin(b, JNE);
                slows[ns++] = sf_emit_wb_guard(b);
                SF_PUT(b, 0x8b, 0x42, (uint8_t)offsetof(rb_array, length)); /* eax = length */
                SF_PUT(b, 0x3b, 0x42, (uint8_t)offsetof(rb_array, capacity)); /* cmp eax, capacity */
                slows[ns++] = sf_jcc32_begin(b, JB ^ 1); /* jae slow */
                SF_PUT(b, 0x48, 0x83, 0x7a, (uint8_t)offsetof(rb_array, mutation), 0xff);
                slows[ns++] = sf_jcc32_begin(b, JE);
                SF_PUT(b, 0x48, 0x8b, 0x4a, (uint8_t)offsetof(rb_array, items)); /* rcx = items */
                sf_reg_mem(b, 0x8b, 6, ins->a); /* rsi = arg[0] */
                SF_PUT(b, 0x48, 0x89, 0x34, 0xc1); /* mov [rcx + rax*8], rsi */
                SF_PUT(b, 0xff, 0xc0);             /* inc eax */
                SF_PUT(b, 0x89, 0x42, (uint8_t)offsetof(rb_array, length));
                SF_PUT(b, 0x48, 0xff, 0x42, (uint8_t)offsetof(rb_array, mutation));
                sf_reg_mem(b, 0x89, 2, ins->dst);
                unsigned done = sf_jcc32_begin(b, JMP);
                for (unsigned k = 0; k < ns; ++k) sf_jcc32_end(b, slows[k]);
                sf_reg_mem(b, 0x8b, 6, ins->b);
                sf_reg_mem(b, 0x8d, 2, ins->a);
                sf_mov_imm32(b, 1, ins->c);
                sf_reg_mem(b, 0x8d, 8, ins->dst);
                sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, arr_push), i, pending, 1);
                sf_jcc32_end(b, done);
                ++pending;
                break;
            }
            sf_reg_mem(b, 0x8b, 6, ins->b);   /* rsi = recv */
            sf_reg_mem(b, 0x8d, 2, ins->a);   /* rdx = &regs[sp->args] */
            sf_mov_imm32(b, 1, ins->c);       /* ecx = sp->argc */
            sf_reg_mem(b, 0x8d, 8, ins->dst); /* r8 = &regs[dst] */
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, arr_push), i, pending, 1);
            ++pending;
            break;
        case RB_Q_ARR_POP:
            sf_reg_mem(b, 0x8b, 6, ins->b);
            sf_reg_mem(b, 0x8d, 2, ins->dst);
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, arr_pop), i, pending, 1);
            ++pending;
            break;
        case SF_OP_HASH_CACHED:
            sf_ctx_mem(b, 0x8b, 0, (unsigned)offsetof(rb_jit_sf_ctx, hash_cached_val));
            sf_reg_mem(b, 0x89, 0, ins->dst);
            ++pending;
            break;
        case SF_OP_TAIL_SELF: {
            unsigned slows[12], ns = 0;
            sf_reg_mem(b, 0x8b, 2, ins->b); /* rdx = new_recv */
            SF_PUT(b, 0x48, 0x85, 0xd2); slows[ns++] = sf_jcc32_begin(b, JE);
            SF_PUT(b, 0xf6, 0xc2, 0x07); slows[ns++] = sf_jcc32_begin(b, JNE);
            SF_PUT(b, 0x80, 0x7a, (uint8_t)offsetof(rb_header, type), (uint8_t)RB_T_CLASS);
            slows[ns++] = sf_jcc32_begin(b, JE);
            sf_ctx_mem(b, 0x8b, 0, (unsigned)offsetof(rb_jit_sf_ctx, self)); /* rax = old_self */
            SF_PUT(b, 0x48, 0x85, 0xc0); slows[ns++] = sf_jcc32_begin(b, JE);
            SF_PUT(b, 0xa8, 0x07);       slows[ns++] = sf_jcc32_begin(b, JNE);
            SF_PUT(b, 0x48, 0x8b, 0x48, (uint8_t)offsetof(rb_header, klass)); /* rcx = old->klass */
            SF_PUT(b, 0x48, 0x3b, 0x4a, (uint8_t)offsetof(rb_header, klass)); /* cmp rcx, new->klass */
            slows[ns++] = sf_jcc32_begin(b, JNE);
            if (ir->self_shape) {
                sf_ctx_mem(b, 0x8b, 1, (unsigned)offsetof(rb_jit_sf_ctx, self_ivars)); /* rcx */
                SF_PUT(b, 0x48, 0x85, 0xc9); slows[ns++] = sf_jcc32_begin(b, JE);
                SF_PUT(b, 0x4c, 0x8b, 0x42, (uint8_t)offsetof(rb_header, ivars)); /* r8 = new->ivars */
                SF_PUT(b, 0x4d, 0x85, 0xc0); slows[ns++] = sf_jcc32_begin(b, JE);
                SF_PUT(b, 0x41, 0xf6, 0x40, (uint8_t)offsetof(rb_header, flags), (uint8_t)RB_TABLE_SHAPED);
                slows[ns++] = sf_jcc32_begin(b, JE);
                SF_PUT(b, 0x4c, 0x8b, 0x49, (uint8_t)offsetof(rb_table, shape)); /* r9 = old shape */
                SF_PUT(b, 0x4d, 0x3b, 0x48, (uint8_t)offsetof(rb_table, shape)); /* cmp r9, new shape */
                slows[ns++] = sf_jcc32_begin(b, JNE);
            }
            SF_PUT(b, 0x45, 0x8b, 0x8d); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, tail_depth));
            SF_PUT(b, 0x45, 0x3b, 0x8d); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, tail_max));
            slows[ns++] = sf_jcc32_begin(b, JB ^ 1); /* jae slow */
            /* Record frame snapshot for exact backtrace/unwind on cold exit. */
            SF_PUT(b, 0x44, 0x89, 0xc9, 0x48, 0xc1, 0xe1, 0x05); /* mov ecx, r9d; shl rcx, 5 */
            SF_PUT(b, 0x49, 0x8d, 0xb5); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, tail));
            SF_PUT(b, 0x48, 0x01, 0xce, 0x48, 0x89, 0x06); /* add rsi, rcx; mov [rsi], rax */
            if (ir->tail_argc >= 1) {
                sf_reg_mem(b, 0x8b, 1, 0);
                SF_PUT(b, 0x48, 0x89, 0x4e, 0x08);
            }
            if (ir->tail_argc >= 2) {
                sf_reg_mem(b, 0x8b, 1, 1);
                SF_PUT(b, 0x48, 0x89, 0x4e, 0x10);
            }
            sf_ctx_mem(b, 0x8b, 1, (unsigned)offsetof(rb_jit_sf_ctx, identities));
            SF_PUT(b, 0x48, 0xff, 0xc1);
            sf_ctx_mem(b, 0x89, 1, (unsigned)offsetof(rb_jit_sf_ctx, identities));
            SF_PUT(b, 0x48, 0x89, 0x4e, 0x18);
            SF_PUT(b, 0x41, 0xff, 0xc1);
            SF_PUT(b, 0x45, 0x89, 0x8d); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, tail_depth));
            SF_PUT(b, 0x41, 0xc7, 0x85); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, tail_info));
            sf_u32(b, i | ((uint32_t)ins->dst << 8) | ((uint32_t)ir->tail_argc << 16));
            sf_ctx_mem(b, 0x89, 2, (unsigned)offsetof(rb_jit_sf_ctx, self));
            if (ir->self_shape)
                sf_ctx_mem(b, 0x89, 8, (unsigned)offsetof(rb_jit_sf_ctx, self_ivars));
            if (ir->tail_seed_self)
                sf_reg_mem(b, 0x89, 2, ir->tail_seed_self - 1u);
            if (ir->tail_argc == 1 && ir->tail_args != 0) {
                sf_reg_mem(b, 0x8b, 0, ir->tail_args);
                sf_reg_mem(b, 0x89, 0, 0);
            } else if (ir->tail_argc == 2 && ir->tail_args != 0) {
                sf_reg_mem(b, 0x8b, 0, ir->tail_args);
                sf_reg_mem(b, 0x8b, 1, ir->tail_args + 1u);
                sf_reg_mem(b, 0x89, 0, 0);
                sf_reg_mem(b, 0x89, 1, 1);
            }
            if (ir->tail_locals > ir->tail_argc) {
                sf_mov_imm32(b, 0, RB_NIL);
                for (unsigned v = ir->tail_argc; v < ir->tail_locals; ++v)
                    sf_reg_mem(b, 0x89, 0, v);
            }
            sf_add_steps(b, pending + 1u);
            sf_jump(b, JMP, 0);
            for (unsigned k = 0; k < ns; ++k) sf_jcc32_end(b, slows[k]);
            /* Active tail hops must unwind before any nested call or exit. */
            SF_PUT(b, 0x41, 0x83, 0xbd); sf_u32(b, (uint32_t)offsetof(rb_jit_sf_ctx, tail_depth));
            SF_PUT(b, 0x00); /* cmp dword [r13+tail_depth], 0 */
            unsigned no_tail = sf_jcc8_begin(b, 0x74);
            sf_add_steps(b, pending);
            sf_leave(b, i, RB_JIT_GUARD);
            sf_jcc8_end(b, no_tail);
        }
        /* fall through */
        case SF_OP_CALL_RUBY: {
#if RB_JIT_NEURAL
            unsigned v11_done[2] = {0, 0}, v11_ndone = 0;
            int in_vmat = (ir->v11_vobj.active && i > ir->v11_vobj.alloc_ip && i < ir->v11_vobj.end_ip) ||
                          (ir->v11_vhash.active && i > ir->v11_vhash.alloc_ip && i < ir->v11_vhash.end_ip);
            int multi_tbl = !!(ir->v11_plan & V11_TABLE_PROBE);
            if (ir->v11_ncalls && ir->v11_calls && ins->cond == SF_CALL_PLAIN) {
                for (unsigned k = 0; k < ir->v11_ncalls; ++k) {
                    if (ir->v11_calls[k].ir_pc != i) continue;
                    const rb_jit_v11_call *vc = &ir->v11_calls[k];
                    if (vc->vobj_way >= 0 && vc->vobj_way < (int)vc->nways) {
                        unsigned dj = sf_emit_v11_way(b, &vc->ways[vc->vobj_way], ins, v11_rsp_off,
                                                      1, v11_vmat_rsp_off, multi_tbl);
                        if (dj) v11_done[v11_ndone++] = dj;
                    } else {
                        for (unsigned w = 0; w < vc->nways; ++w) {
                            unsigned dj = sf_emit_v11_way(b, &vc->ways[w], ins, v11_rsp_off,
                                                          0, v11_vmat_rsp_off, multi_tbl);
                            if (dj) v11_done[v11_ndone++] = dj;
                        }
                    }
                    break;
                }
            }
            if (in_vmat) {
                /* Materialize active virtual objects/hashes before exiting to interpreter. */
                b->pending[i] = (uint8_t)pending;
                b->fail_kind[i] = SF_FAIL_GUARD;
                sf_jump(b, JMP, fail);
                for (unsigned w = 0; w < v11_ndone; ++w) sf_jcc32_end(b, v11_done[w]);
                ++pending;
                break;
            }
#endif
            if (ins->cond == SF_CALL_SUPER)
                sf_ctx_mem(b, 0x8b, 6, offsetof(rb_jit_sf_ctx, self)); /* rsi = self */
            else
                sf_reg_mem(b, 0x8b, 6, ins->b); /* rsi = recv */
            sf_mov_imm32(b, 2, (uint32_t)ins->c | (((uint32_t)ins->literal & 0xffffu) << 8) |
                               ((uint32_t)ins->cond << 24)); /* edx = packed */
            sf_reg_mem(b, 0x8d, 1, ins->dst); /* rcx = &regs[dst] */
            sf_call_helper(b, ins->cond == SF_CALL_SEND ? (unsigned)offsetof(rb_jit_helpers, symbol_send) :
                           (unsigned)offsetof(rb_jit_helpers, call_ruby), i, pending, 1);
#if RB_JIT_NEURAL
            for (unsigned w = 0; w < v11_ndone; ++w) sf_jcc32_end(b, v11_done[w]);
#endif
            ++pending;
            break;
        }
        case SF_OP_LEAF:
            sf_reg_mem(b, 0x8b, 6, ins->b); /* rsi = recv */
            sf_mov_imm32(b, 2, (uint32_t)ins->c | (((uint32_t)ins->literal & 0xffffu) << 8) |
                               (((uint32_t)ins->cond & 7u) << 24) | (((uint32_t)ins->target & 7u) << 27));
            sf_reg_mem(b, 0x8d, 1, ins->dst); /* rcx = &regs[dst] */
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, leaf_call), i, pending, 1);
            ++pending;
            break;
        case RB_Q_SEND_RUBY:
            b->pending[i] = (uint8_t)pending;
            b->fail_kind[i] = SF_FAIL_GUARD;
            sf_emit_reader(b, &ir->reader, ins, fail);
            sf_add_steps(b, pending + 1u + ir->reader.steps);
            pending = 0;
            break;
        case RB_Q_CLASS_NEW:
            sf_reg_mem(b, 0x8b, 6, ins->b);   /* rsi = recv (class) */
            sf_mov_imm32(b, 2, (uint32_t)ins->c | (((uint32_t)ins->literal & 0xffffu) << 8)); /* edx = ordinal | (ip << 8) */
            sf_reg_mem(b, 0x8d, 1, ins->dst); /* rcx = &regs[dst] */
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, class_new), i, pending, 1);
            ++pending;
            break;
        case RB_Q_INT_TOF: case RB_Q_FLT_ADD: case RB_Q_FLT_SUB:
        case RB_Q_FLT_MUL: case RB_Q_FLT_ABS: case RB_Q_FLT_TOI:
            sf_mov_imm32(b, 6, op);
            sf_reg_mem(b, 0x8b, 2, ins->b);
            if (op == RB_Q_FLT_ADD || op == RB_Q_FLT_SUB || op == RB_Q_FLT_MUL)
                sf_reg_mem(b, 0x8b, 1, ins->c);
            else SF_PUT(b, 0x31, 0xc9); /* xor ecx, ecx */
            sf_reg_mem(b, 0x8d, 8, ins->dst);
            sf_call_helper(b, (unsigned)offsetof(rb_jit_helpers, flt_op), i, pending, 1);
            ++pending;
            break;
        default:
            b->failed = 1;
            return 0;
        }
        i += ins->width;
    }

#if RB_JIT_NEURAL
    b->allocation=NULL;
#endif
    /* Fallthrough at ir->length (loop exit to OP_LOOP_LEAVE or body end). */
    sf_add_steps(b, pending);
    sf_bind(b, ir->length);
    sf_leave(b, ir->length, ir->is_loop ? RB_JIT_DONE : RB_JIT_SIDE);

    /* Per-instruction failure stubs. */
    int any_helper = 0, any_vmat = 0;
#if RB_JIT_NEURAL
    int any_v11_vmat = 0;
#endif
    for (unsigned i = 0; i < ir->length; ++i) {
        if (!b->fail_kind[i]) continue;
        sf_bind(b, SF_L_FAIL + i);
        if (b->fail_kind[i] == SF_FAIL_HELPER) {
            any_helper = 1;
            if (b->pending[i]) sf_mov_imm32(b, 1, b->pending[i]);
            else SF_PUT(b, 0x31, 0xc9); /* xor ecx, ecx */
            sf_mov_imm32(b, 2, i);
            sf_jump(b, JMP, SF_L_HEXIT);
#if RB_JIT_NEURAL
        } else if (has_v11_vmat &&
                   ((ir->v11_vobj.active && i > ir->v11_vobj.alloc_ip && i < ir->v11_vobj.end_ip) ||
                    (ir->v11_vhash.active && i > ir->v11_vhash.alloc_ip && i < ir->v11_vhash.end_ip))) {
            any_v11_vmat = 1;
            sf_add_steps(b, b->pending[i]);
            sf_mov_imm32(b, 3, i); /* ebx = rel_ip */
            sf_jump(b, JMP, SF_L_VMAT_V11);
#endif
        } else if ((ir->flags & SF_META_VIRTUAL) && ir->varr_nalias &&
                   i > ir->varr_ip && i < ir->varr_end) {
            any_vmat = 1;
            sf_add_steps(b, b->pending[i]);
            sf_mov_imm32(b, 3, i); /* ebx = rel_ip (callee-saved across materialization) */
            sf_jump(b, JMP, SF_L_VMAT);
        } else {
            sf_add_steps(b, b->pending[i]);
            sf_leave(b, i, RB_JIT_GUARD);
        }
    }

#if RB_JIT_NEURAL
    if (any_v11_vmat) {
        uint64_t vobj_meta = 0, vhash_meta = 0;
        if (ir->v11_vobj.active) {
            uint32_t ap = 0xffffffffu;
            for (unsigned k = 0; k < ir->v11_vobj.nalias && k < SF_VARR_ALIASES; ++k)
                ap = (ap & ~(0xffu << (k * 8u))) | ((uint32_t)ir->v11_vobj.alias[k] << (k * 8u));
            vobj_meta = (uint64_t)ir->v11_vobj.ic_idx | ((uint64_t)ap << 32);
        }
        if (ir->v11_vhash.active) {
            uint32_t kp = ((uint32_t)(ir->v11_vhash.key_kidx[0] & 0xfffu)) |
                          (((uint32_t)(ir->v11_vhash.key_kidx[1] & 0xfffu)) << 12) |
                          (((uint32_t)(ir->v11_vhash.nkeys & 0xfu)) << 24);
            uint32_t ap = 0xffffffffu;
            for (unsigned k = 0; k < ir->v11_vhash.nalias && k < SF_VARR_ALIASES; ++k)
                ap = (ap & ~(0xffu << (k * 8u))) | ((uint32_t)ir->v11_vhash.alias[k] << (k * 8u));
            vhash_meta = (uint64_t)kp | ((uint64_t)ap << 32);
        }
        sf_bind(b, SF_L_VMAT_V11);
        SF_PUT(b, 0x4c, 0x89, 0xef); /* mov rdi, r13 (ctx) */
        if (!v11_vmat_rsp_off) {
            SF_PUT(b, 0x48, 0x89, 0xe6); /* mov rsi, rsp */
        } else {
            SF_PUT(b, 0x48, 0x8d, 0xb4, 0x24); sf_u32(b, v11_vmat_rsp_off); /* lea rsi, [rsp + off] */
        }
        SF_PUT(b, 0x48, 0xba); sf_u64(b, vobj_meta);  /* movabs rdx, vobj_meta */
        SF_PUT(b, 0x48, 0xb9); sf_u64(b, vhash_meta); /* movabs rcx, vhash_meta */
        sf_ctx_mem(b, 0x8b, 0, (unsigned)offsetof(rb_jit_sf_ctx, fns));
        SF_PUT(b, 0xff, 0x50, (uint8_t)offsetof(rb_jit_helpers, v11_mat));
        SF_PUT(b, 0x85, 0xc0);
        unsigned m_oom = sf_jcc8_begin(b, 0x78); /* js m_oom */
        SF_PUT(b, 0x83, 0xf8, 0x02);
        unsigned m_poll = sf_jcc8_begin(b, 0x74); /* je m_poll */
        SF_PUT(b, 0x89, 0xd8);
        SF_PUT(b, 0x0d); sf_u32(b, RB_JIT_GUARD << 16);
        sf_jump(b, JMP, SF_L_RETURN);
        sf_jcc8_end(b, m_poll);
        SF_PUT(b, 0x89, 0xd8);
        SF_PUT(b, 0x0d); sf_u32(b, RB_JIT_POLL << 16);
        sf_jump(b, JMP, SF_L_RETURN);
        sf_jcc8_end(b, m_oom);
        SF_PUT(b, 0x89, 0xd8);
        SF_PUT(b, 0x0d); sf_u32(b, RB_JIT_OOM << 16);
        sf_jump(b, JMP, SF_L_RETURN);
    }
#endif

    if (any_vmat) {
        /* Cold materialization of one shared Array into all live alias slots. */
        sf_bind(b, SF_L_VMAT);
        SF_PUT(b, 0x4c, 0x89, 0xef); /* mov rdi, r13 (ctx) */
        SF_PUT(b, 0x48, 0x89, 0xe6); /* mov rsi, rsp (saved elements) */
        sf_mov_imm32(b, 2, ir->varr_count); /* edx = count */
        sf_reg_mem(b, 0x8d, 1, ir->varr_alias[0]); /* rcx = &regs[alias[0]] */
        sf_ctx_mem(b, 0x8b, 0, (unsigned)offsetof(rb_jit_sf_ctx, fns));
        SF_PUT(b, 0xff, 0x50, (uint8_t)offsetof(rb_jit_helpers, array_new));
        SF_PUT(b, 0x85, 0xc0);       /* test eax, eax */
        unsigned mat_oom = sf_jcc8_begin(b, 0x78); /* js mat_oom */
        if (ir->varr_nalias > 1) {
            sf_reg_mem(b, 0x8b, 1, ir->varr_alias[0]); /* mov rcx, regs[alias[0]] */
            for (unsigned k = 1; k < ir->varr_nalias; ++k)
                sf_reg_mem(b, 0x89, 1, ir->varr_alias[k]); /* preserve exact object identity */
        }
        SF_PUT(b, 0x83, 0xf8, 0x02); /* cmp eax, 2 */
        unsigned mat_poll = sf_jcc8_begin(b, 0x74); /* je mat_poll */
        SF_PUT(b, 0x89, 0xd8);       /* mov eax, ebx */
        SF_PUT(b, 0x0d); sf_u32(b, RB_JIT_GUARD << 16);
        sf_jump(b, JMP, SF_L_RETURN);
        sf_jcc8_end(b, mat_poll);
        SF_PUT(b, 0x89, 0xd8);
        SF_PUT(b, 0x0d); sf_u32(b, RB_JIT_POLL << 16);
        sf_jump(b, JMP, SF_L_RETURN);
        sf_jcc8_end(b, mat_oom);
        SF_PUT(b, 0x89, 0xd8);
        SF_PUT(b, 0x0d); sf_u32(b, RB_JIT_OOM << 16);
        sf_jump(b, JMP, SF_L_RETURN);
    }

    if (any_helper) {
        sf_bind(b, SF_L_HEXIT);
        SF_PUT(b, 0x41, 0x01, 0xce); /* add r14d, ecx */
        SF_PUT(b, 0x85, 0xc0);       /* test eax, eax */
        sf_jump(b, JE, SF_L_HGUARD);
        SF_PUT(b, 0x41, 0xff, 0xc6); /* inc r14d */
        SF_PUT(b, 0xff, 0xc2);       /* inc edx */
        SF_PUT(b, 0x85, 0xc0);       /* test eax, eax */
        sf_jump(b, JS, SF_L_HOOM);
        SF_PUT(b, 0x81, 0xca); sf_u32(b, RB_JIT_POLL << 16);
        SF_PUT(b, 0x89, 0xd0);
        sf_jump(b, JMP, SF_L_RETURN);
        sf_bind(b, SF_L_HOOM);
        SF_PUT(b, 0x81, 0xca); sf_u32(b, RB_JIT_OOM << 16);
        SF_PUT(b, 0x89, 0xd0);
        sf_jump(b, JMP, SF_L_RETURN);
        sf_bind(b, SF_L_HGUARD);
        SF_PUT(b, 0x81, 0xca); sf_u32(b, RB_JIT_GUARD << 16);
        SF_PUT(b, 0x89, 0xd0);
        sf_jump(b, JMP, SF_L_RETURN);
    }

#if RB_JIT_NEURAL
    if (ir->v11_licm_n) {
        sf_bind(b, SF_L_LICM_FAIL);
        sf_leave(b, 0, RB_JIT_GUARD);
    }
#endif
    /* Pack (trips << 48) | ((steps & 0xffff) << 32) | (reason << 16) | exit_rel_ip. */
    sf_bind(b, SF_L_RETURN);
    SF_PUT(b, 0x44, 0x89, 0xfa,             /* mov edx, r15d */
              0x48, 0xc1, 0xe2, 0x30,       /* shl rdx, 48 */
              0x44, 0x89, 0xf1,             /* mov ecx, r14d */
              0x81, 0xe1, 0xff, 0xff, 0x00, 0x00, /* and ecx, 0xffff */
              0x48, 0xc1, 0xe1, 0x20,       /* shl rcx, 32 */
              0x48, 0x09, 0xc8,             /* or rax, rcx */
              0x48, 0x09, 0xd0);            /* or rax, rdx */
    if (frame_bytes) {
        if (frame_bytes < 128u) SF_PUT(b, 0x48, 0x83, 0xc4, (uint8_t)frame_bytes);
        else { SF_PUT(b, 0x48, 0x81, 0xc4); sf_u32(b, frame_bytes); }
    }
    SF_PUT(b, 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5b, 0xc3);
    if (!sf_resolve(b)) return 0;
    *stats = (rb_jit_emit_stats){b->size, b->guard_tests, 0, 0};
#if RB_JIT_NEURAL
    stats->combined=b->assigned;
    stats->forwarded=b->reused;
#endif
    return 1;
}

size_t rb_jit_arch_buffer_bytes(void) {
    return sizeof(sf_buffer) > sizeof(x64_buffer) ? sizeof(sf_buffer) : sizeof(x64_buffer);
}
#endif
