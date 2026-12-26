/* Linux SysV AMD64. Each published function is a leaf over a single frame's
 * register window. No helper, root, return address or code pointer escapes. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "rb_internal.h"

#if RB_ENABLE_JIT && RB_JIT_X64
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* Independent switches for measuring these passes on the same VM build. */
#ifndef RB_JIT_MERGE_GUARDS
#define RB_JIT_MERGE_GUARDS 1
#endif
#ifndef RB_JIT_REUSE_REGS
#define RB_JIT_REUSE_REGS 1
#endif

enum {
    MAX_INSNS = RB_JIT_INSNS, MAX_TRIPS = 64, MAX_SLOTS = 256,
    L_RETURN = MAX_INSNS + 1, L_GUARD, L_MISMATCH, L_FAILURE,
    LABELS = L_FAILURE + MAX_INSNS, MAX_RELOCS = MAX_SLOTS + 3 * MAX_INSNS + 8
};
_Static_assert(MAX_TRIPS * MAX_INSNS < UINT16_MAX, "native step counter");
_Static_assert(RB_JIT_PAGE < UINT16_MAX, "relative fixup width");
enum { JMP = 0, JO = 0x80, JB = 0x82, JE = 0x84, JNE = 0x85, JS = 0x88,
       JL = 0x8c, JGE = 0x8d, JLE = 0x8e, JG = 0x8f };

typedef struct { uint64_t words[MAX_SLOTS / 64]; } slots;
typedef struct {
    uint8_t op, dst, left, right, target, condition, predicate, paths;
    rb_value literal;
} operation;
typedef struct {
    operation ops[MAX_INSNS];
    slots inputs, written, fixed, booleans, specialized, proven;
    slots bounded_mul; /* Indexed by instruction, not by slot. */
    uint8_t reached[MAX_INSNS + 1], label[MAX_INSNS + 1];
    uint8_t pinned[MAX_SLOTS]; /* Loop-carried values in r8..r11, zero for memory. */
    int32_t value[MAX_SLOTS]; /* Tagged, equality guarded live-in constants. */
    unsigned length, skipped, divisor; /* One-based slot for the shared reciprocal. */
} region;

typedef struct { uint16_t at, label; } relocation;
typedef struct {
    uint16_t labels[LABELS];
    uint8_t pending[MAX_INSNS], reason[MAX_INSNS];
    unsigned acc, saved; /* Short-lived aliases in rax and rdx within a block. */
    unsigned guard_tests, combined, forwarded;
    unsigned size, count, failed;
    relocation relocs[MAX_RELOCS];
    /* The forward dataflow pass finishes before the first instruction is emitted. */
    union { slots incoming[MAX_INSNS + 1]; uint8_t data[RB_JIT_PAGE]; };
} buffer;
typedef struct { region body; buffer out; } compiler;
_Static_assert(sizeof(compiler) <= 64 * 1024, "compiler scratch budget");
size_t rb_jit_scratch_bytes(void) { return sizeof(compiler); }

static int has(const slots *set, unsigned i) {
    return (int)((set->words[i >> 6] >> (i & 63)) & 1u);
}
static void mark(slots *set, unsigned i) {
    set->words[i >> 6] |= UINT64_C(1) << (i & 63);
}
static void clear_slot(slots *set, unsigned i) {
    set->words[i >> 6] &= ~(UINT64_C(1) << (i & 63));
}

/* Prove a subset of entry equalities from the sealed, unquickened code.
 * Restrict the proof to a bounded body with a straight-line constant prefix,
 * disjoint temporary slots and an explicit list of known destinations. Scan
 * even cold blocks: they can run in the interpreter between native slices. */
static void prologue_constants(region *body, const rb_code *code) {
    unsigned n = code->word_count >> 2;
    if (n > 512 || code->handler_count > 32) return;
    slots constants = {0};
    int prefix = 1;
    for (unsigned i = 0; i < n; ++i) {
        unsigned w = code->orig_words[i], op = w & 255u, a = (w >> 8) & 255u;
        if (op >= RB_I_PAIR) return;
        if (op >= RB_I_AD) op -= RB_I_AD;
        if (op != OP_CONST) prefix = 0;
        switch (op) {
        case OP_CONST:
            if (prefix && a >= code->local_count && has(&body->fixed, a) &&
                (w >> 16) < code->constant_count &&
                code->constants[w >> 16] == (rb_value)(int64_t)body->value[a]) {
                mark(&constants, a);
                break;
            }
            clear_slot(&constants, a);
            break;
        case OP_MOVE: case OP_GET: case OP_SELF: case OP_SEND:
            clear_slot(&constants, a);
            break;
        case OP_SET:
            if (!((w >> 16) & 255u)) clear_slot(&constants, w >> 24);
            break;
        case OP_BRANCH_TRUE: case OP_BRANCH_FALSE: case OP_JUMP:
        case OP_LOOP_ENTER: case OP_LOOP_LEAVE: case OP_FINISH: case OP_RETURN:
            break;
        default: return;
        }
    }
    for (unsigned i = 0; i < code->handler_count; ++i) {
        const rb_handler *h = &code->handlers[i];
        if (h->kind != RB_H_LOOP) return;
        if (h->value_slot < MAX_SLOTS) clear_slot(&constants, h->value_slot);
    }
    body->proven = constants;
}
static void edge(region *body, slots *incoming, unsigned target, slots defined) {
    if (body->reached[target]) {
        for (unsigned i = 0; i < MAX_SLOTS / 64; ++i)
            incoming[target].words[i] &= defined.words[i];
    } else {
        incoming[target] = defined;
        body->reached[target] = 1;
    }
}

/* Only compile already specialized sends. Their lookup epoch and lexical
 * context are checked at every entry. All arithmetic writes either produce
 * a Fixnum or leave before the write. Materialized boolean slots are disjoint
 * from arithmetic operands. The intersection at each forward join determines
 * which operands still need an entry tag guard. */
enum { UNSUPPORTED, RETRY, READY };
enum { FALL = 1, TAKEN = 2, BOTH = FALL | TAKEN };
static unsigned observed(const rb_jit_paths *paths, unsigned i) {
    return (paths->seen[i >> 3] >> (i & 7)) & 1u;
}
static int analyze(compiler *work, const rb_frame *r, const rb_value *regs, uint32_t pc,
                   const rb_jit_loop *loop, const rb_jit_paths *seen) {
    region *body = &work->body;
    slots *incoming = work->out.incoming;
    const rb_code *code = r->code;
    if (!(code->h.flags & RB_CODE_SEALED) || (code->flags & C_WORD_MASK) != C_COMPACT ||
        !code->orig_words || r->handler >= code->handler_count || r->handler > UINT16_MAX ||
        code->register_count > MAX_SLOTS || r->nslot < code->register_count) return UNSUPPORTED;
    const rb_handler *h = &code->handlers[r->handler];
    if (h->kind != RB_H_LOOP || h->start_pc != pc || h->entry_pc <= pc ||
        h->entry_pc >= code->word_count || ((pc | h->entry_pc) & 3u)) return UNSUPPORTED;
    unsigned start = pc >> 2, end = h->entry_pc >> 2, n = end - start;
    if (n > MAX_INSNS || n < 3 || (code->words[end] & 255u) != OP_LOOP_LEAVE)
        return UNSUPPORTED;
    body->length = n;
    body->reached[0] = body->label[0] = 1;
    incoming[0] = (slots){0};
    for (unsigned i = 0; i < n; ++i) {
        unsigned w = code->words[start + i], op = w & 255u;
        unsigned a = (w >> 8) & 255u, b = (w >> 16) & 255u, c = w >> 24;
        unsigned target = 0, width = 1, dst = a, left = b, right = c;
        int reads = 2, writes = 1;
        operation *ins = &body->ops[i];
        if (!body->reached[i]) { ++body->skipped; continue; }
        slots defined = incoming[i];
        if (i == n - 1 && op != OP_JUMP && op != RB_I_AD + OP_JUMP) return UNSUPPORTED;
        switch (op) {
        case OP_JUMP: case RB_I_AD + OP_JUMP:
            op = OP_JUMP;
            target = w >> 16;
            if (i == n - 1) {
                if (target != start) return UNSUPPORTED;
            } else if (target <= start + i || target >= end) return UNSUPPORTED;
            reads = writes = 0;
            break;
        case RB_Q_FIX_LT_BF: case RB_Q_FIX_GT_BF:
            /* The VM already proved that the skipped boolean is dead. Reject
             * any second incoming edge to that fused branch instruction. */
            if (i + 2 >= n || body->reached[i + 1] || c <= start + i + 1 || c > end ||
                (code->words[start + i + 1] & 255u) != OP_BRANCH_FALSE ||
                (code->words[start + i + 1] >> 16) != c) return UNSUPPORTED;
            left = a; right = b; target = c; width = 2; writes = 0;
            ins->condition = op == RB_Q_FIX_LT_BF ? JGE : JLE;
            break;
        case RB_Q_FIX_EQ: case RB_Q_FIX_LT: case RB_Q_FIX_LE:
        case RB_Q_FIX_GT: case RB_Q_FIX_GE: {
            /* Some regions (e.g. an enclosing ensure) prevent the VM from
             * proving the comparison result dead. Write its real Ruby value
             * and leave the flags intact for the immediately following branch. */
            if (i + 2 >= n || body->reached[i + 1] || a >= code->register_count ||
                has(&body->inputs, a) || has(&body->written, a)) return UNSUPPORTED;
            unsigned next = code->words[start + i + 1], jump_op = next & 255u;
            target = next >> 16;
            if (jump_op >= RB_I_AD) jump_op -= RB_I_AD;
            if ((jump_op != OP_BRANCH_TRUE && jump_op != OP_BRANCH_FALSE) ||
                ((next >> 8) & 255u) != a || target <= start + i + 1 || target > end)
                return UNSUPPORTED;
            mark(&body->booleans, a);
            unsigned pred = op == RB_Q_FIX_EQ ? JE : op == RB_Q_FIX_LT ? JL :
                            op == RB_Q_FIX_LE ? JLE : op == RB_Q_FIX_GT ? JG : JGE;
            ins->predicate = (uint8_t)pred;
            ins->condition = (uint8_t)(pred ^ (jump_op == OP_BRANCH_FALSE));
            op = RB_Q_FIX_LT_BF; /* All comparisons emit the same signed cmp. */
            width = 2; writes = 0;
            break;
        }
        case OP_GET: case OP_SET:
            if (b) return UNSUPPORTED;
            left = op == OP_GET ? c : a;
            dst = op == OP_GET ? a : c;
            op = OP_MOVE;
            reads = 1;
            break;
        case OP_MOVE:
            reads = 1;
            break;
        case OP_CONST: case RB_I_AD + OP_CONST:
            if ((w >> 16) >= code->constant_count) return UNSUPPORTED;
            ins->literal = code->constants[w >> 16];
            if (!rb_is_fixnum(ins->literal)) return UNSUPPORTED;
            op = OP_CONST; reads = 0;
            break;
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL: case RB_Q_FIX_MOD:
            break;
        case RB_Q_FIX_MOD_K: case RB_Q_FIX_MOD_POW2: {
            unsigned original = code->orig_words[start + i], ordinal = original >> 24;
            if ((original & 255u) != OP_SEND || ordinal >= code->metadata_bytes / sizeof(rb_site))
                return UNSUPPORTED;
            right = ((const rb_site *)code->metadata)[ordinal].args;
            op = RB_Q_FIX_MOD_K;
            break;
        }
        case OP_SEND:
            return RETRY; /* A cold arm can gain a specialization later. */
        default:
            return UNSUPPORTED;
        }
        if ((reads && (left >= code->register_count || has(&body->booleans, left))) ||
            (reads == 2 && (right >= code->register_count || has(&body->booleans, right))) ||
            (writes && (dst >= code->register_count || has(&body->booleans, dst)))) return UNSUPPORTED;
        if (reads && !has(&defined, left)) mark(&body->inputs, left);
        if (reads == 2 && !has(&defined, right)) mark(&body->inputs, right);
        if (op == RB_Q_FIX_MUL && has(&defined, left)) mark(&body->bounded_mul, i);
        if (writes) {
            mark(&defined, dst);
            mark(&body->written, dst);
        }
        ins->op = (uint8_t)op; ins->dst = (uint8_t)dst;
        ins->left = (uint8_t)left; ins->right = (uint8_t)right;
        /* A completed backedge already proves the main loop condition. The
         * LOOP_LEAVE itself stays in the interpreter. Internal comparisons
         * only propagate definitions to successors seen during warmup. */
        unsigned paths = BOTH;
        if (ins->condition && target != end && target != start + i + width) {
            paths = observed(seen, i) | (observed(seen, i + 1) << 1);
            if (!paths) return RETRY;
        }
        ins->paths = (uint8_t)paths;
        if (target) {
            ins->target = (uint8_t)(target - start);
            if (paths & TAKEN) {
                body->label[ins->target] = 1;
                if (ins->target) edge(body, incoming, ins->target, defined);
            }
        }
        if (op != OP_JUMP && (paths & FALL)) edge(body, incoming, i + width, defined);
        i += width - 1;
    }
    if (!body->reached[n] || !body->reached[n - 1]) return UNSUPPORTED;
    for (unsigned k = 0; k < code->register_count; ++k) {
        if (!has(&body->inputs, k)) continue;
        if (!rb_is_fixnum(regs[k])) return RETRY;
        if (k >= code->local_count && !has(&body->written, k) &&
            (int64_t)regs[k] >= INT32_MIN && (int64_t)regs[k] <= INT32_MAX) {
            mark(&body->fixed, k);
            body->value[k] = (int32_t)regs[k];
        }
    }
    slots other_writes = {0};
    for (unsigned i = 0; i < n; ++i) {
        operation *ins = &body->ops[i];
        if (!body->reached[i] || ins->condition || ins->op == OP_JUMP) continue;
        /* A multiply must have a definition on every incoming path. Keep
         * the proof only if every possible earlier writer is a remainder
         * with a positive immediate divisor smaller than 2^30. */
        if (ins->op == RB_Q_FIX_MUL && has(&other_writes, ins->left))
            clear_slot(&body->bounded_mul, i);
        if (ins->op != RB_Q_FIX_MOD_K && ins->op != RB_Q_FIX_MOD) {
            mark(&other_writes, ins->dst);
            continue;
        }
        unsigned k = ins->right;
        /* An invariant argument is worth specializing once. If a later
         * invocation changes it, the second version accepts any Fixnum. */
        if (!loop->versions && !has(&body->fixed, k) && !has(&body->written, k) &&
            regs[k] >= 5 && regs[k] <= INT32_MAX) {
            mark(&body->specialized, k);
            mark(&body->fixed, k);
            body->value[k] = (int32_t)regs[k];
        }
        ins->op = has(&body->fixed, k) && body->value[k] >= 5 ? RB_Q_FIX_MOD_K : RB_Q_FIX_MOD;
        if (ins->op == RB_Q_FIX_MOD) mark(&other_writes, ins->dst);
        if (ins->op == RB_Q_FIX_MOD && !body->divisor && !has(&body->written, k) &&
            regs[k] >= 5 && (regs[k] >> 1) <= UINT32_MAX)
            body->divisor = k + 1;
    }
    if (RB_JIT_MERGE_GUARDS) prologue_constants(body, code);
    return READY;
}

/* Forward references use checked, page-relative displacements. All sizes
 * are bounded before writing even when a candidate cannot fit a page. */
static void emit(buffer *b, const void *bytes, unsigned n) {
    if (b->failed || n > RB_JIT_PAGE - b->size) { b->failed = 1; return; }
    memcpy(b->data + b->size, bytes, n);
    b->size += n;
}
#define PUT(b,...) do { const uint8_t bytes[] = {__VA_ARGS__}; emit((b),bytes,sizeof(bytes)); } while (0)
static void u32(buffer *b, uint32_t x) { emit(b, &x, 4); }
static void u64(buffer *b, uint64_t x) { emit(b, &x, 8); }
static void bind_label(buffer *b, unsigned id) {
    b->labels[id] = (uint16_t)b->size;
}
static void relocate(buffer *b, unsigned at, unsigned label) {
    if (b->count >= MAX_RELOCS || label >= LABELS || at + 4 > b->size) {
        b->failed = 1;
        return;
    }
    b->relocs[b->count++] = (relocation){(uint16_t)at, (uint16_t)label};
}
static void jump(buffer *b, unsigned condition, unsigned label) {
    if (condition == JMP) PUT(b, 0xe9);
    else PUT(b, 0x0f, (uint8_t)condition);
    unsigned at = b->size;
    u32(b, 0);
    relocate(b, at, label);
}
static int resolve(buffer *b) {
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
static void memory(buffer *b, unsigned op, unsigned reg, unsigned slot) {
    unsigned d = slot * 8;
    if (d < 128) PUT(b, op, 0x47u | (reg << 3), d);
    else { PUT(b, op, 0x87u | (reg << 3)); u32(b, d); }
}
static void mem64(buffer *b, unsigned op, unsigned reg, unsigned slot) {
    PUT(b, 0x48); memory(b, op, reg, slot);
}
static void guards(buffer *b, const region *body) {
    unsigned tags = 0;
    for (unsigned i = 0; i < MAX_SLOTS; ++i) {
        if (!has(&body->inputs, i)) continue;
        if (has(&body->proven, i)) { ++b->combined; continue; }
        if (has(&body->fixed, i)) {
            mem64(b, 0x81, 7, i); u32(b, (uint32_t)body->value[i]); /* cmp qword, imm32 */
            jump(b, JNE, has(&body->specialized, i) ? L_MISMATCH : L_GUARD);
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
static uint64_t reciprocal(uint32_t divisor) { return UINT64_MAX / divisor + 1; }

/* The only live values off the VM stack at an exit are these four slots.
 * Load before the first guard and commit on every return, including misses. */
static void pin(buffer *b, region *body) {
    unsigned reg = 8;
    unsigned limit = body->divisor ? 10 : 12;
    for (unsigned i = 0; i < MAX_SLOTS && reg < limit; ++i) {
        if (!has(&body->inputs, i) || !has(&body->written, i)) continue;
        body->pinned[i] = (uint8_t)reg;
        PUT(b, 0x4c); memory(b, 0x8b, reg++ - 8, i);
    }
}
static void commit(buffer *b, const region *body) {
    for (unsigned i = 0; i < MAX_SLOTS; ++i) {
        if (!body->pinned[i]) continue;
        PUT(b, 0x4c); memory(b, 0x89, body->pinned[i] - 8, i);
    }
}
static void move_reg(buffer *b, unsigned dst, unsigned src) {
    if (dst != src)
        PUT(b, 0x48u | ((src >> 3) << 2) | (dst >> 3), 0x89,
            0xc0u | ((src & 7u) << 3) | (dst & 7u));
}
static int source_reg(buffer *b, const region *body, unsigned slot) {
    if (RB_JIT_REUSE_REGS && b->acc == slot) { ++b->forwarded; return 0; }
    if (RB_JIT_REUSE_REGS && b->saved == slot) { ++b->forwarded; return 2; }
    return body->pinned[slot] ? body->pinned[slot] : -1;
}
static void load_reg(buffer *b, const region *body, unsigned reg, unsigned slot) {
    int source = source_reg(b, body, slot);
    if (source < 0) mem64(b, 0x8b, reg, slot);
    else move_reg(b, reg, (unsigned)source);
}

/* Direct encoding. A tag is 2*n + 1. Drop one tag for addition and
 * subtraction, or multiply 2*x by y and re-tag only after checking OF. */
static void direct(buffer *b, const region *body, unsigned i, int fixed, int32_t tag) {
    const operation *ins = &body->ops[i];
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
        if (fixed && has(&body->bounded_mul, i)) {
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
#include "rb_jit_templates.inc"
#else
size_t rb_jit_template_bytes(void) { return 0; }
#endif

static void add_steps(buffer *b, unsigned steps) {
    if (!steps) return;
    if (steps <= INT8_MAX) PUT(b, 0x83,0xc6,steps);
    else { PUT(b, 0x81,0xc6); u32(b, steps); }
}

static void leave(buffer *b, unsigned pc, unsigned reason) {
    PUT(b, 0xb8); u32(b, pc | (reason << 16));
    jump(b, JMP, L_RETURN);
}

/* Count once per basic block. On a failed guard the out-of-line exit adds
 * only the successful prefix, then resumes the untouched failing instruction. */
static int generate(compiler *c, unsigned mode) {
    const region *body = &c->body;
    buffer *b = &c->out;
    unsigned pending = 0;
    PUT(b, 0xf3,0x0f,0x1e,0xfa, 0x31,0xf6); /* endbr64; xor esi,esi */
    if (mode == RB_JIT_DIRECT) pin(b, &c->body);
    guards(b, body);
    for (unsigned i = 0; i < body->length; ++i) {
        const operation *ins = &body->ops[i];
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
                PUT(b, 0x81,0xfe); u32(b, MAX_TRIPS << 16); /* cmp esi, budget */
                jump(b, JB, 0);
                leave(b, 0, RB_JIT_POLL);
            }
            pending = 0;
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
        int fixed = op != RB_Q_FIX_MOD && has(&body->fixed, ins->right);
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
                PUT(b, 0x0f, ins->predicate - 0x40, 0xc1); /* cmovcc eax,ecx */
                mem64(b, 0x89, 0, ins->dst);
                b->acc = RB_NO_INDEX;
            }
            if (ins->paths == BOTH) jump(b, ins->condition, ins->target);
            else {
                /* The send and branch have both executed. Resume at their
                 * cold successor, never at the comparison or its predecessor. */
                b->reason[i] = RB_JIT_SIDE;
                jump(b, ins->condition ^ (ins->paths == TAKEN), L_FAILURE + i);
                if (ins->paths == TAKEN) jump(b, JMP, ins->target);
            }
            ++i;
        } else ++pending;
    }
    bind_label(b, body->length);
    leave(b, body->length, RB_JIT_DONE);
    bind_label(b, L_GUARD);
    leave(b, 0, RB_JIT_GUARD);
    for (unsigned i = 0; i < MAX_SLOTS / 64; ++i) {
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
            resume = body->ops[i].paths == TAKEN ? i + 2 : body->ops[i].target;
        leave(b, resume, b->reason[i]);
    }
    bind_label(b, L_RETURN);
    if (mode == RB_JIT_DIRECT) commit(b, body);
    PUT(b, 0x48,0xc1,0xe6,0x20, 0x48,0x09,0xf0, 0xc3); /* shl rsi,32; or rax,rsi; ret */
    return resolve(b);
}

static uint64_t cpu_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)) return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

/* No code bytes are ever simultaneously writable and executable. The only
 * owning pointer is published after the entire region is immutable. */
static int publish(rb_state *s, rb_jit_loop *loop, const buffer *b, unsigned handler,
                   const rb_jit_paths *paths) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (cache->committed + RB_JIT_PAGE > s->jit_limit ||
        s->heap_limit < RB_JIT_PAGE || s->gc.allocated_bytes > s->heap_limit - RB_JIT_PAGE ||
        sysconf(_SC_PAGESIZE) != RB_JIT_PAGE) return 0;
    void *page = mmap(NULL, RB_JIT_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) return 0;
    memcpy(page, b->data, b->size);
    memcpy((uint8_t *)page + RB_JIT_PATH_OFFSET, paths, sizeof(*paths));
    if (mprotect(page, RB_JIT_PAGE, PROT_READ | PROT_EXEC)) {
        munmap(page, RB_JIT_PAGE);
        return 0;
    }
    s->gc.allocated_bytes += RB_JIT_PAGE;
    if (s->peak_bytes < s->gc.allocated_bytes) s->peak_bytes = s->gc.allocated_bytes;
    cache->committed += RB_JIT_PAGE;
    if (cache->peak < cache->committed) cache->peak = cache->committed;
    cache->used += b->size;
    ++cache->compiled;
    loop->retry = 0;
    loop->size = (uint16_t)b->size;
    loop->handler = (uint16_t)handler;
    loop->last_use = cache->clock;
    loop->page = page;
    return 1;
}

void rb_jit_unmap(rb_state *s, rb_jit_loop *loop) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    munmap(loop->page, RB_JIT_PAGE);
    s->gc.allocated_bytes -= RB_JIT_PAGE;
    cache->committed -= RB_JIT_PAGE;
    cache->used -= loop->size;
    loop->page = NULL;
    loop->size = 0;
    ++cache->retired;
}

/* Every region retains exactly one page. The common denominator cancels:
 * estimate two ns saved per reached bytecode, less the measured build cost.
 * Cap history and halve the resident's weight every 4096 other backedges.
 * The wrapping clock is only a ranking hint, never an execution guard. */
static int64_t benefit(const rb_jit_cache *cache, const rb_jit_loop *loop) {
    uint32_t hits = cache->profile.sites[loop - cache->loops].hits;
    if (hits > 16384) hits = 16384;
    if (loop->page) {
        uint32_t age = (cache->clock - loop->last_use) >> 12;
        hits >>= age > 14 ? 14 : age;
    }
    return (int64_t)hits * loop->weight * 2 - 1000 * (int64_t)loop->cost_us;
}

static uint32_t reconsider(uint32_t hits) {
    return hits > UINT32_MAX / 4 ? UINT32_MAX : hits * 4;
}

static int make_room(rb_state *s, rb_jit_loop *loop, uint32_t hits) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (loop->page) {
        rb_jit_unmap(s, loop);
        return 1;
    }
    if (cache->committed + RB_JIT_PAGE <= s->jit_limit) return 1;
    if (hits >= RB_JIT_HOT * 4) {
        rb_jit_loop *victim = NULL;
        ++cache->ranked;
        for (unsigned i = 0; i < RB_JIT_CAPACITY; ++i) {
            rb_jit_loop *p = &cache->loops[i];
            if (p->page && (!victim || benefit(cache, p) < benefit(cache, victim))) victim = p;
        }
        int64_t gain = benefit(cache, loop);
        if (victim && gain > 0 && gain * 4 > benefit(cache, victim) * 5) {
            uint32_t old = cache->profile.sites[victim - cache->loops].hits;
            victim->retry = victim->versions < RB_JIT_VERSIONS ? reconsider(old) : UINT32_MAX;
            rb_jit_unmap(s, victim);
            ++cache->evicted;
            return 1;
        }
    }
    loop->retry = reconsider(hits);
    return 0;
}

RB_NOINLINE void rb_jit_compile(rb_state *s, const rb_frame *r, rb_jit_site *site, rb_jit_loop *loop) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    uint64_t begin = cpu_ns();
    compiler c;
    /* Labels start unbound. Only emitted bytes and recorded fixups are read. */
    memset(&c.body, 0, sizeof(c.body));
    memset(&c.out, 0, offsetof(buffer, relocs));
    ++cache->attempts;
    loop->retry = UINT32_MAX;
    rb_jit_paths paths = cache->recorded == site ? cache->paths : (rb_jit_paths){0};
    int status = analyze(&c, r, s->current->values + r->base, site->pc, loop, &paths);
    if (status == READY && generate(&c, s->jit_mode) && c.out.size <= RB_JIT_PATH_OFFSET) {
        loop->weight = (uint8_t)(c.body.length - c.body.skipped);
        if (!make_room(s, loop, site->hits) || !publish(s, loop, &c.out, r->handler, &paths)) {
            ++cache->denied;
        } else {
            if (loop->versions) ++cache->recompiled;
            ++loop->versions;
            loop->misses = 0;
            cache->skipped += c.body.skipped;
            cache->guard_tests += c.out.guard_tests;
            cache->combined += c.out.combined;
            cache->forwarded += c.out.forwarded;
        }
    } else if (loop->page) {
        /* The cold arm needs the interpreter. Retain the original path and
         * spend the second version budget so it cannot trigger another build. */
        loop->versions = RB_JIT_VERSIONS;
        loop->retry = 0;
    } else if (status == RETRY && site->hits <= UINT32_MAX / 2) {
        loop->retry = site->hits * 2;
    }
    uint64_t finish = cpu_ns();
    if (finish >= begin && begin) {
        uint64_t ns = finish - begin;
        cache->compile_ns += ns;
        loop->cost_us = ns / 1000 >= UINT8_MAX ? UINT8_MAX : (uint8_t)(ns / 1000 + 1);
    }
}
#endif
