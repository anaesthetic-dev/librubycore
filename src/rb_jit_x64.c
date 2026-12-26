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

enum {
    MAX_INSNS = 96, MAX_TRIPS = 64, MAX_SLOTS = 256,
    L_RETURN = MAX_INSNS + 1, L_GUARD, L_FAILURE,
    LABELS = L_FAILURE + MAX_INSNS, MAX_RELOCS = MAX_SLOTS + 3 * MAX_INSNS + 8
};
_Static_assert(MAX_TRIPS * MAX_INSNS < UINT16_MAX, "native step counter");
_Static_assert(RB_JIT_PAGE < UINT16_MAX, "relative fixup width");
enum { JMP = 0, JO = 0x80, JB = 0x82, JE = 0x84, JNE = 0x85, JS = 0x88,
       JL = 0x8c, JGE = 0x8d, JLE = 0x8e, JG = 0x8f };

typedef struct { uint64_t words[MAX_SLOTS / 64]; } slots;
typedef struct {
    uint8_t op, dst, left, right, target, condition, predicate;
    rb_value literal;
} operation;
typedef struct {
    operation ops[MAX_INSNS];
    slots inputs, written, fixed, booleans;
    uint8_t reached[MAX_INSNS + 1], label[MAX_INSNS + 1];
    uint8_t pinned[MAX_SLOTS]; /* Loop-carried values in r8..r11, zero for memory. */
    int32_t value[MAX_SLOTS]; /* Tagged, equality guarded live-in constants. */
    unsigned length;
} region;

typedef struct { uint16_t at, label; } relocation;
typedef struct {
    uint16_t labels[LABELS];
    uint8_t pending[MAX_INSNS], reason[MAX_INSNS];
    unsigned acc, saved; /* Short-lived aliases in rax and rdx within a block. */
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
static int analyze(compiler *work, const rb_frame *r, const rb_value *regs, uint32_t pc) {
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
        if (!body->reached[i]) return UNSUPPORTED;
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
        case RB_Q_FIX_ADD: case RB_Q_FIX_SUB: case RB_Q_FIX_MUL:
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
        if (writes) {
            mark(&defined, dst);
            mark(&body->written, dst);
        }
        ins->op = (uint8_t)op; ins->dst = (uint8_t)dst;
        ins->left = (uint8_t)left; ins->right = (uint8_t)right;
        if (target) {
            ins->target = (uint8_t)(target - start);
            body->label[ins->target] = 1;
            if (ins->target) edge(body, incoming, ins->target, defined);
        }
        if (op != OP_JUMP) edge(body, incoming, i + width, defined);
        i += width - 1;
    }
    if (!body->reached[n]) return UNSUPPORTED;
    for (unsigned k = 0; k < code->register_count; ++k) {
        if (!has(&body->inputs, k)) continue;
        if (!rb_is_fixnum(regs[k])) return RETRY;
        if (k >= code->local_count && !has(&body->written, k) &&
            (int64_t)regs[k] >= INT32_MIN && (int64_t)regs[k] <= INT32_MAX) {
            mark(&body->fixed, k);
            body->value[k] = (int32_t)regs[k];
        }
    }
    for (unsigned i = 0; i < n; ++i) {
        const operation *ins = &body->ops[i];
        if (ins->op == RB_Q_FIX_MOD_K &&
            (!has(&body->fixed, ins->right) || body->value[ins->right] < 5))
            return UNSUPPORTED;
    }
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
    for (unsigned i = 0; i < MAX_SLOTS; ++i) {
        if (!has(&body->inputs, i)) continue;
        if (has(&body->fixed, i)) {
            mem64(b, 0x81, 7, i); u32(b, (uint32_t)body->value[i]); /* cmp qword, imm32 */
            jump(b, JNE, L_GUARD);
        } else {
            memory(b, 0xf6, 0, i); PUT(b, 1); /* test byte, 1 */
            jump(b, JE, L_GUARD);
        }
    }
}
static uint64_t reciprocal(uint32_t divisor) { return UINT64_MAX / divisor + 1; }

/* The only live values off the VM stack at an exit are these four slots.
 * Load before the first guard and commit on every return, including misses. */
static void pin(buffer *b, region *body) {
    unsigned reg = 8;
    for (unsigned i = 0; i < MAX_SLOTS && reg < 12; ++i) {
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
static int source_reg(const buffer *b, const region *body, unsigned slot) {
    if (b->acc == slot) return 0;
    if (b->saved == slot) return 2;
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
    if (add && right == b->acc) { left = ins->right; right = ins->left; }
    if (!fixed && !add && op != OP_CONST && op != OP_MOVE) load_reg(b, body, 1, right);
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
        PUT(b, 0x48,0xff,0xc8); /* dec rax */
        if (fixed) {
            int32_t k = (tag - 1) / 2;
            if (k == 2) PUT(b, 0x48,0x01,0xc0); /* add rax,rax */
            else if (k >= INT8_MIN && k <= INT8_MAX) PUT(b, 0x48,0x6b,0xc0,(uint8_t)k);
            else { PUT(b, 0x48,0x69,0xc0); u32(b, (uint32_t)k); }
        } else {
            PUT(b, 0x48,0xd1,0xf9, 0x48,0x0f,0xaf,0xc1); /* sar rcx,1; imul rax,rcx */
        }
        jump(b, JO, failure);
        PUT(b, 0x48,0xff,0xc0); /* inc rax */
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
        if (i + 2 < body->length && (body->ops[i+2].left == ins->dst ||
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
            b->reason[i] = op == RB_Q_FIX_MOD_K ? RB_JIT_GUARD : RB_JIT_OVERFLOW;
        }
        int fixed = has(&body->fixed, ins->right);
        int32_t tag = body->value[ins->right];
#if RB_JIT_TEMPLATES
        if (mode == RB_JIT_COPY) copy_patch(b, ins, fixed, tag, L_FAILURE + i);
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
            jump(b, ins->condition, ins->target);
            ++i;
        } else ++pending;
    }
    bind_label(b, body->length);
    leave(b, body->length, RB_JIT_DONE);
    bind_label(b, L_GUARD);
    leave(b, 0, RB_JIT_GUARD);
    for (unsigned i = 0; i < body->length; ++i) {
        if (!b->reason[i]) continue;
        bind_label(b, L_FAILURE + i);
        add_steps(b, b->pending[i]);
        leave(b, i, b->reason[i]);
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
static int publish(rb_state *s, rb_jit_loop *loop, const buffer *b, unsigned handler) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    if (cache->committed + RB_JIT_PAGE > s->jit_limit ||
        s->heap_limit < RB_JIT_PAGE || s->gc.allocated_bytes > s->heap_limit - RB_JIT_PAGE ||
        sysconf(_SC_PAGESIZE) != RB_JIT_PAGE) return 0;
    void *page = mmap(NULL, RB_JIT_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) return 0;
    memcpy(page, b->data, b->size);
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
    loop->page = page;
    return 1;
}

void rb_jit_unmap(rb_state *s, rb_jit_loop *loop) {
    rb_jit_cache *cache = (rb_jit_cache *)s->jit;
    munmap(loop->page, RB_JIT_PAGE);
    s->gc.allocated_bytes -= RB_JIT_PAGE;
    cache->committed -= RB_JIT_PAGE;
    cache->used -= loop->size;
    ++cache->retired;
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
    int status = analyze(&c, r, s->current->values + r->base, site->pc);
    if (status == READY && generate(&c, s->jit_mode)) {
        if (!publish(s, loop, &c.out, r->handler)) ++cache->denied;
    } else if (status == RETRY && site->hits <= UINT32_MAX / 2) {
        loop->retry = site->hits * 2;
    }
    uint64_t finish = cpu_ns();
    if (finish >= begin && begin) cache->compile_ns += finish - begin;
}
#endif
