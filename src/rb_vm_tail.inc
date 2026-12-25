/* Clang preserve_none + musttail tail-call sealed bytecode interpreter.
 * Keeps all 7 hot VM values (s, pc, regs, code, r, cd, h) in hardware
 * registers across per-opcode indirect tail calls with independent per-handler
 * register allocation and zero stack-frame spills on leaf opcodes. */

#define RB_TC_CC __attribute__((preserve_none))
#define TC_ARGS rb_state *s, const uint32_t *pc, rb_value *regs, rb_code *code, rb_frame *r, uint32_t cd, uint32_t h
#define TC_PASS s, pc, regs, code, r, cd, h

typedef RB_TC_CC rb_step (*rb_tc_fn)(TC_ARGS);

typedef struct rb_tc_leaf_res {
    rb_value val;
    uint32_t eff;
    int ok;
} rb_tc_leaf_res;

typedef struct rb_tc_cold_res {
    rb_step step;
    int stay;
} rb_tc_cold_res;

static RB_NOINLINE rb_tc_leaf_res tc_call_hash_leaf(rb_state *s, unsigned id, rb_value recv,
                                                    const rb_value *av, uint32_t argc, uint32_t flags) {
    rb_tc_leaf_res res = { RB_NIL, 0u, 0 };
    res.ok = rb_hash_leaf(s, id, recv, av, (rb_leaf_args){argc, flags}, &res.val, &res.eff);
    return res;
}

static RB_NOINLINE rb_tc_leaf_res tc_call_str_add(rb_state *s, rb_value recv, rb_value other, uint32_t flags) {
    rb_tc_leaf_res res = { RB_NIL, 0u, 0 };
    res.ok = rb_string_add_quick(s, recv, other, flags, &res.val, &res.eff);
    return res;
}

static RB_NOINLINE rb_tc_cold_res tc_call_cold_op(rb_state *s, rb_fiber *f, rb_frame *r, rb_code *code,
                                                  uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    rb_tc_cold_res res = { RB_STEP_DISPATCH, 0 };
    res.step = vm_cold_op(s, f, r, code, op, a, b, c, &res.stay);
    return res;
}

static const rb_tc_fn tc_dispatch[256];

static RB_TC_CC rb_step tc_reload_frame(TC_ARGS);
static RB_TC_CC rb_step tc_enter_simple(TC_ARGS);
static RB_TC_CC rb_step tc_do_poll(TC_ARGS);
static RB_TC_CC rb_step tc_bad_pc(TC_ARGS);
static RB_TC_CC rb_step tc_abc_send(TC_ARGS);
static RB_TC_CC rb_step tc_wide_slow(TC_ARGS);

#if RB_QUICKEN_FIXNUM
static RB_ALWAYS_INLINE uint32_t tc_quicken_fixnum_word(rb_state *s, const rb_frame *r, rb_code *code,
                                                        const uint32_t *insnp, uint32_t h, uint32_t site_args,
                                                        uint32_t cd, unsigned fop) {
    uint32_t cur_op = h & 255u;
    if (RB_UNLIKELY(cur_op == OP_SEND || (cur_op >= RB_Q_FIX_ADD && cur_op <= RB_Q_LAST))) {
        if (site_args <= 255u && (cd & 1u)) {
            if (!(cd & 2u))
                cd = (cd & ~2u) | vm_quicken_fixnum(s, r, code, insnp, fop);
            else if (cur_op == OP_SEND)
                code->words[insnp - code->words] = (h & ~255u) | (RB_Q_FIX_ADD + fop - 1u);
        }
    } else if (RB_UNLIKELY(cur_op == RB_I_WIDE16) && (cd & 1u)) {
        if (!(cd & 2u))
            cd = (cd & ~2u) | vm_quicken_fixnum(s, r, code, insnp, fop);
        else {
            uint32_t *tail = code->words + (code->word_count >> 2) + 1;
            uint32_t at = h >> 8;
            if ((tail[at] & UINT16_MAX) == OP_SEND)
                tail[at] = (tail[at] & ~UINT16_MAX) | (RB_Q_FIX_ADD + fop - 1u);
        }
    }
    return cd;
}
#else
static RB_ALWAYS_INLINE uint32_t tc_quicken_fixnum_word(rb_state *s, const rb_frame *r, rb_code *code,
                                                        const uint32_t *insnp, uint32_t h, uint32_t site_args,
                                                        uint32_t cd, unsigned fop) {
    (void)s; (void)r; (void)code; (void)insnp; (void)h; (void)site_args; (void)fop;
    return cd;
}
#endif

#define TC_DIRECT() (cd & 1u)
#define TC_QUICK_OK() (cd & 2u)
#define TC_POLL_SOON() (cd = 4u | (cd & 3u))
#define TC_BACKEDGE(t) do { \
    if (RB_UNLIKELY(s->gc.phase != RB_GC_IDLE || rb_gc_observed)) { \
        if ((t) < pc) TC_POLL_SOON(); \
    } \
} while (0)
#define TC_PC_LOGICAL() ((uint32_t)(pc - code->words) << 2)

#define TC_NEXT() do { \
    cd -= 4u; \
    if (RB_UNLIKELY(cd < 4u)) { \
        __attribute__((musttail)) return tc_do_poll(s, pc, regs, code, r, cd, 0u); \
    } \
    ++s->instructions; \
    h = *pc++; \
    __attribute__((musttail)) return tc_dispatch[h & 255u](TC_PASS); \
} while (0)

#define TC_STORE_NEXT(slot, val) do { \
    uint32_t _dst = (slot); \
    rb_value _val = (val); \
    regs[_dst] = _val; \
    if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(_val) || rb_is_symbol(_val)))) \
        vm_reg_barrier(s, r->base + _dst, _val); \
    TC_NEXT(); \
} while (0)

#define TC_ENTER_FRAME(fib, nf) do { \
    if (RB_UNLIKELY(rb_gc_observed)) { \
        __attribute__((musttail)) return tc_enter_simple(TC_PASS); \
    } \
    r = (nf); \
    code = r->code; \
    regs = (fib)->values + r->base; \
    pc = code->words + (r->pc >> 2); \
    cd = (cd & ~3u) | vm_quick_bit(s, r, code, 1u) | 1u; \
    TC_NEXT(); \
} while (0)

static RB_TC_CC rb_step tc_reload_frame(TC_ARGS) {
    rb_fiber *f = s->current;
    uint32_t end_ip, ip, direct;
    (void)pc; (void)regs; (void)code; (void)r; (void)cd; (void)h;
    assert(f->request.receiver == RB_NIL && f->request.selector == RB_NIL &&
        f->request.block == RB_NIL && f->request.keywords == RB_UNDEF &&
        !f->request.argc && !f->request.lookup_origin);
    r = &f->frames[f->frame_count - 1];
    if (RB_UNLIKELY(r->flags & RB_F_BUILTIN)) {
        rb_gc_poll(s); ++s->instructions;
        return rb_builtin_step(s, f->frame_count - 1);
    }
    code = r->code;
    if (RB_UNLIKELY(!(code->h.flags & RB_CODE_SEALED) || !(code->flags & C_WORD_MASK)))
        return vm_exec_general(s, 0, s->run_limit);
    if (RB_LIKELY(!rb_gc_observed && s->gc.phase == RB_GC_IDLE &&
        !(s->flags & (RB_STRESS | RB_BOOT)) &&
        (s->gc.debt < 4096 || s->gc.debt < (s->gc.allocated_bytes >> 2)))) {
        s->gc.metrics.last_step = 0;
    } else {
        rb_gc_poll(s);
    }
    regs = f->values + r->base;
    end_ip = rb_code_limit(code) >> 2;
    ip = r->pc;
    if (RB_UNLIKELY(ip & 3u)) end_ip = 0;
    ip >>= 2;
    direct = (uint32_t)rb_direct_local(r);
    cd = ((RB_UNLIKELY(s->flags & RB_STRESS) ? 2u : 65u) << 2) | vm_quick_bit(s, r, code, direct) | direct;
    if (RB_UNLIKELY(ip >= end_ip)) {
        ++s->instructions;
        r->pc = ip << 2;
        return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
    }
    pc = code->words + ip;
    TC_NEXT();
}

static RB_TC_CC rb_step tc_enter_simple(TC_ARGS) {
    rb_fiber *f = s->current;
    (void)pc; (void)regs; (void)code; (void)r; (void)cd; (void)h;
    r = &f->frames[f->frame_count - 1];
    code = r->code;
    if (RB_LIKELY(!rb_gc_observed && s->gc.phase == RB_GC_IDLE &&
        !(s->flags & (RB_STRESS | RB_BOOT)) &&
        (s->gc.debt < 4096 || s->gc.debt < (s->gc.allocated_bytes >> 2)))) {
        s->gc.metrics.last_step = 0;
    } else {
        rb_gc_poll(s);
    }
    regs = f->values + r->base;
    cd = ((RB_UNLIKELY(s->flags & RB_STRESS) ? 2u : 65u) << 2) | vm_quick_bit(s, r, code, 1u) | 1u;
    pc = code->words + (r->pc >> 2);
    if (RB_UNLIKELY((r->pc >> 2) >= (rb_code_limit(code) >> 2))) {
        ++s->instructions;
        return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
    }
    TC_NEXT();
}

static RB_TC_CC rb_step tc_do_poll(TC_ARGS) {
    uint32_t direct = cd & 1u;
    (void)h;
    if (RB_LIKELY(!rb_gc_observed && s->gc.phase == RB_GC_IDLE &&
        !(s->flags & (RB_STRESS | RB_BOOT)) &&
        (s->gc.debt < 4096 || s->gc.debt < (s->gc.allocated_bytes >> 2)))) {
        s->gc.metrics.last_step = 0;
    } else {
        r->pc = TC_PC_LOGICAL();
        rb_gc_poll(s);
    }
    cd = ((RB_UNLIKELY(s->flags & RB_STRESS) ? 1u : 64u) << 2) | vm_quick_bit(s, r, code, direct) | direct;
    ++s->instructions;
    if (RB_UNLIKELY((uint32_t)(pc - code->words) >= (rb_code_limit(code) >> 2))) {
        r->pc = TC_PC_LOGICAL();
        return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
    }
    h = *pc++;
    __attribute__((musttail)) return tc_dispatch[h & 255u](TC_PASS);
}

static RB_TC_CC rb_step tc_bad_pc(TC_ARGS) {
    (void)regs; (void)cd; (void)h;
    r->pc = (uint32_t)((pc - 1) - code->words) << 2;
    return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position");
}

#if RB_QUICKEN_FIXNUM
static RB_TC_CC rb_step tc_q_fix_add(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t z;
            if (RB_LIKELY(!__builtin_add_overflow((int64_t)left, (int64_t)(right ^ UINT64_C(1)), &z))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                regs[qa] = (rb_value)z;
                TC_NEXT();
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_fix_sub(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t z;
            if (RB_LIKELY(!__builtin_sub_overflow((int64_t)left, (int64_t)(right ^ UINT64_C(1)), &z))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                regs[qa] = (rb_value)z;
                TC_NEXT();
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_fix_mul(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t z;
            if (RB_LIKELY(!__builtin_mul_overflow((int64_t)(left ^ UINT64_C(1)), rb_fixnum_get(right), &z))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                regs[qa] = (rb_value)z | UINT64_C(1);
                TC_NEXT();
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_fix_mod(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right);
            if (RB_LIKELY(y != 0)) {
                rb_value val;
                if (RB_LIKELY(((uint64_t)x | (uint64_t)y) <= UINT32_MAX))
                    val = rb_fixnum((uint32_t)x % (uint32_t)y);
                else {
                    int64_t z = x % y;
                    if (z && ((x < 0) != (y < 0))) z += y;
                    val = rb_fixnum(z);
                }
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                regs[qa] = val;
                TC_NEXT();
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_fix_div(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right);
            if (RB_LIKELY(y != 0)) {
                rb_value val;
                if (RB_LIKELY(((uint64_t)x | (uint64_t)y) <= UINT32_MAX))
                    val = rb_fixnum((uint32_t)x / (uint32_t)y);
                else {
                    int64_t z = x / y;
                    if ((x < 0) != (y < 0) && x % y) --z;
                    if (RB_UNLIKELY(!rb_fix_fits(z))) {
                        __attribute__((musttail)) return tc_abc_send(TC_PASS);
                    }
                    val = rb_fixnum(z);
                }
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                regs[qa] = val;
                TC_NEXT();
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_fix_and(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = left & right;
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_fix_or(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = left | right;
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_fix_xor(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY((left & right) & UINT64_C(1))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = (left ^ right) | UINT64_C(1);
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

#define TC_DEF_CMP(name, cmp_expr) \
static RB_TC_CC rb_step name(TC_ARGS) { \
    if (RB_LIKELY(TC_QUICK_OK())) { \
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24; \
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args]; \
        if (RB_LIKELY((left & right) & UINT64_C(1))) { \
            int yes = (cmp_expr); \
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND); \
            ++s->next_identity; \
            regs[qa] = yes ? RB_TRUE : RB_FALSE; \
            if (RB_LIKELY(cd >= 8u)) { \
                uint32_t nh = *pc, nop = nh & 255u; \
                if (((nh >> 8) & 255u) == qa && (nop == OP_BRANCH_FALSE || nop == OP_BRANCH_TRUE)) { \
                    cd -= 4u; ++s->instructions; \
                    RB_PROFILE(RB_PROF_OPCODE, nop); \
                    ++pc; \
                    if ((nop == OP_BRANCH_TRUE) == yes) { \
                        const uint32_t *t = code->words + ((nh >> 16) & 255u); \
                        if (t < pc) TC_POLL_SOON(); \
                        pc = t; \
                    } \
                    TC_NEXT(); \
                } \
                if (((nh >> 8) & 255u) == qa && \
                    (nop == OP_BRANCH_FALSE + RB_I_AD || nop == OP_BRANCH_TRUE + RB_I_AD)) { \
                    nop -= RB_I_AD; \
                    cd -= 4u; ++s->instructions; \
                    RB_PROFILE(RB_PROF_OPCODE, nop); \
                    ++pc; \
                    if ((nop == OP_BRANCH_TRUE) == yes) { \
                        const uint32_t *t = code->words + (nh >> 16); \
                        if (t < pc) TC_POLL_SOON(); \
                        pc = t; \
                    } \
                    TC_NEXT(); \
                } \
            } \
            TC_NEXT(); \
        } \
    } \
    __attribute__((musttail)) return tc_abc_send(TC_PASS); \
}

TC_DEF_CMP(tc_q_fix_eq, left == right)
TC_DEF_CMP(tc_q_fix_lt, (int64_t)left < (int64_t)right)
TC_DEF_CMP(tc_q_fix_le, (int64_t)left <= (int64_t)right)
TC_DEF_CMP(tc_q_fix_gt, (int64_t)left > (int64_t)right)
TC_DEF_CMP(tc_q_fix_ge, (int64_t)left >= (int64_t)right)
#undef TC_DEF_CMP

static RB_TC_CC rb_step tc_q_send_ruby(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK() && code->ic_epoch == s->quick_epoch)) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        const rb_site_ic *ic = &code->ics[qc];
        rb_value recv = regs[qb];
        rb_class *k = rb_fast_lookup_class(s, recv);
        if (RB_LIKELY(k == ic->klass)) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            uint32_t fl = sp->flags, argc = sp->argc;
            rb_value blk = RB_NIL;
            if (fl & 2u) {
                --argc;
                blk = regs[sp->args + argc];
                if (RB_UNLIKELY(rb_is_sblock(blk) && !(ic->target->h.flags & RB_CODE_BLOCK_BORROW))) {
                    __attribute__((musttail)) return tc_abc_send(TC_PASS);
                }
            }
            {
                rb_fiber *f = s->current;
                rb_frame *nr;
                r->pc = TC_PC_LOGICAL();
                nr = rb_quick_push_ruby(s, f, ic, recv, blk, fl, r->base + sp->args, argc, r->base + qa);
                if (RB_LIKELY(nr != NULL)) {
                    if ((fl & 2u) && rb_is_sblock(blk)) regs[sp->args + argc] = RB_NIL;
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    TC_ENTER_FRAME(f, nr);
                }
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_send_proc(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_PROC]))) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            rb_fiber *f = s->current;
            rb_frame *nr;
            r->pc = TC_PC_LOGICAL();
            nr = rb_fast_push_proc_call(s, f, (rb_proc *)rb_header_of(recv),
                                        r->base + sp->args, sp->argc, r->base + qa);
            if (RB_LIKELY(nr != NULL)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                TC_ENTER_FRAME(f, nr);
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_class_new(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK() && code->ic_epoch == s->quick_epoch)) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        const rb_site_ic *ic = &code->ics[qc];
        rb_value recv = regs[qb];
        if (RB_LIKELY(ic->klass && recv == rb_heap_value(ic->klass))) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            int ok;
            r->pc = TC_PC_LOGICAL();
            ok = rb_quick_push_new(s, s->current, ic, r->base + sp->args, sp->argc, r->base + qa);
            if (RB_LIKELY(ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                __attribute__((musttail)) return tc_enter_simple(TC_PASS);
            }
            if (RB_UNLIKELY(ok < 0)) return failed(s, RB_OOM);
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_arr_at(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
            rb_value idx = regs[((const rb_site *)code->metadata)[qc].args];
            if (RB_LIKELY(rb_is_fixnum(idx))) {
                int64_t n = rb_fixnum_get(idx);
                rb_array *arr = (rb_array *)rb_header_of(recv);
                if (RB_LIKELY(n >= -INT64_C(0x3fffffff) && n <= INT64_C(0x3fffffff))) {
                    if (n < 0) n += arr->length;
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    ++s->next_identity;
                    TC_STORE_NEXT(qa, (uint64_t)n < arr->length ? arr->items[n] : RB_NIL);
                }
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_arr_set(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
            rb_array *arr = (rb_array *)rb_header_of(recv);
            uint32_t ao = ((const rb_site *)code->metadata)[qc].args;
            rb_value idx = regs[ao];
            if (RB_LIKELY(rb_is_fixnum(idx) && !(arr->h.flags & RB_OBJ_FROZEN) && arr->mutation != UINT64_MAX)) {
                int64_t n = rb_fixnum_get(idx);
                if (n < 0 && n >= -INT64_C(0x3fffffff)) n += arr->length;
                if (RB_LIKELY((uint64_t)n < arr->length)) {
                    rb_value val = regs[ao + 1];
                    rb_gc_store_fast(s, &arr->h, &arr->items[n], val);
                    ++arr->mutation;
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    ++s->next_identity;
                    TC_STORE_NEXT(qa, val);
                }
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_arr_len(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = rb_fixnum(((rb_array *)rb_header_of(recv))->length);
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_arr_empty(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = ((rb_array *)rb_header_of(recv))->length ? RB_FALSE : RB_TRUE;
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_arr_pop(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
            rb_array *arr = (rb_array *)rb_header_of(recv);
            if (RB_LIKELY(!(arr->h.flags & RB_OBJ_FROZEN) && arr->mutation != UINT64_MAX)) {
                rb_value val = RB_NIL;
                if (RB_LIKELY(arr->length != 0)) {
                    val = arr->items[--arr->length];
                    arr->items[arr->length] = RB_NIL;
                    ++arr->mutation;
                }
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                TC_STORE_NEXT(qa, val);
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_arr_push(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_ARRAY]))) {
            rb_array *arr = (rb_array *)rb_header_of(recv);
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            uint32_t argc = sp->argc;
            if (RB_LIKELY(!(arr->h.flags & RB_OBJ_FROZEN) && arr->mutation != UINT64_MAX &&
                argc <= arr->capacity - arr->length)) {
                uint32_t i;
                const rb_value *av = regs + sp->args;
                for (i = 0; i < argc; ++i)
                    rb_gc_store_fast(s, &arr->h, &arr->items[arr->length + i], av[i]);
                arr->length += argc;
                ++arr->mutation;
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                TC_STORE_NEXT(qa, recv);
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_str_bytesize(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_STRING]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = rb_fixnum(((rb_string *)rb_header_of(recv))->length);
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_str_eq(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb], other = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_STRING]) &&
            rb_type(other, RB_T_STRING))) {
            const rb_string *ls = (const rb_string *)rb_header_of(recv);
            const rb_string *rs = (const rb_string *)rb_header_of(other);
            if (RB_LIKELY(ls->length <= 256u && rs->length <= 256u)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                regs[qa] = rb_eql_string_fast(ls, rs) ? RB_TRUE : RB_FALSE;
                TC_NEXT();
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_str_add(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_STRING]))) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            rb_tc_leaf_res res = tc_call_str_add(s, recv, regs[sp->args], sp->flags);
            if (RB_LIKELY(res.ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                if (res.eff & RB_E_ALLOCATE) TC_POLL_SOON();
                TC_STORE_NEXT(qa, res.val);
            }
            if (RB_UNLIKELY(res.ok < 0)) { r->pc = TC_PC_LOGICAL(); return failed(s, RB_OOM); }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_rng_begin(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_RANGE]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            TC_STORE_NEXT(qa, ((rb_range *)rb_header_of(recv))->first);
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_rng_end(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_RANGE]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            TC_STORE_NEXT(qa, ((rb_range *)rb_header_of(recv))->last);
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_rng_excl(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_RANGE]))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = ((rb_range *)rb_header_of(recv))->exclusive ? RB_TRUE : RB_FALSE;
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_hash_len(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_HASH]))) {
            rb_table *t = ((rb_hash *)rb_header_of(recv))->table;
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = rb_fixnum(t ? t->live : 0u);
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_hash_key(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_HASH]))) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            rb_tc_leaf_res res = tc_call_hash_leaf(s, B_HASH_KEY, recv, regs + sp->args, 1u, sp->flags);
            if (RB_LIKELY(res.ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                regs[qa] = res.val;
                TC_NEXT();
            }
            if (RB_UNLIKELY(res.ok < 0)) { r->pc = TC_PC_LOGICAL(); return failed(s, RB_OOM); }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_hash_get(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_HASH]))) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            rb_tc_leaf_res res = tc_call_hash_leaf(s, B_HASH_GET, recv, regs + sp->args, 1u, sp->flags);
            if (RB_LIKELY(res.ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                TC_STORE_NEXT(qa, res.val);
            }
            if (RB_UNLIKELY(res.ok < 0)) { r->pc = TC_PC_LOGICAL(); return failed(s, RB_OOM); }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_hash_set(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_heap(recv) && rb_header_of(recv)->klass == (rb_class *)rb_header_of(s->core[RB_CORE_HASH]))) {
            const rb_site *sp = &((const rb_site *)code->metadata)[qc];
            rb_tc_leaf_res res = tc_call_hash_leaf(s, B_HASH_SET, recv, regs + sp->args, 2u, sp->flags);
            if (RB_LIKELY(res.ok > 0)) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                if (res.eff & RB_E_ALLOCATE) TC_POLL_SOON();
                TC_STORE_NEXT(qa, res.val);
            }
            if (RB_UNLIKELY(res.ok < 0)) { r->pc = TC_PC_LOGICAL(); return failed(s, RB_OOM); }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_int_tof(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_fixnum(recv))) {
            int64_t n = rb_fixnum_get(recv);
            if (RB_LIKELY(n >= -INT64_C(9007199254740992) && n <= INT64_C(9007199254740992))) {
                double d = (double)n;
                uint64_t bits; rb_value val;
                memcpy(&bits, &d, 8);
                if (RB_LIKELY(rb_try_flonum_bits(bits, &val))) {
                    RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                    ++s->next_identity;
                    regs[qa] = val;
                    TC_NEXT();
                }
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

#define TC_DEF_FLT_BIN(name, expr) \
static RB_TC_CC rb_step name(TC_ARGS) { \
    if (RB_LIKELY(TC_QUICK_OK())) { \
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24; \
        rb_value left = regs[qb], right = regs[((const rb_site *)code->metadata)[qc].args]; \
        if (RB_LIKELY(rb_is_flonum(left) && rb_is_flonum(right))) { \
            uint64_t xb = rb_flonum_bits(left), yb = rb_flonum_bits(right), zb; \
            double x, y, z; rb_value val; \
            memcpy(&x, &xb, 8); memcpy(&y, &yb, 8); \
            z = (expr); \
            memcpy(&zb, &z, 8); \
            if (RB_LIKELY(rb_try_flonum_bits(zb, &val))) { \
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND); \
                ++s->next_identity; \
                regs[qa] = val; \
                TC_NEXT(); \
            } \
        } \
    } \
    __attribute__((musttail)) return tc_abc_send(TC_PASS); \
}

TC_DEF_FLT_BIN(tc_q_flt_add, x + y)
TC_DEF_FLT_BIN(tc_q_flt_sub, x - y)
TC_DEF_FLT_BIN(tc_q_flt_mul, x * y)
#undef TC_DEF_FLT_BIN

static RB_TC_CC rb_step tc_q_flt_abs(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_flonum(recv))) {
            uint64_t bits = rb_flonum_bits(recv) & ~RB_SIGN;
            rb_value val;
            if (RB_LIKELY(rb_try_flonum_bits(bits, &val))) {
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                regs[qa] = val;
                TC_NEXT();
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_flt_toi(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u;
        rb_value recv = regs[qb];
        if (RB_LIKELY(rb_is_flonum(recv))) {
            uint64_t bits = rb_flonum_bits(recv);
            if (RB_LIKELY(((bits >> 52) & 0x7ffu) < 1023u + 62u)) {
                double d;
                memcpy(&d, &bits, 8);
                RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                ++s->next_identity;
                regs[qa] = rb_fixnum((int64_t)d);
                TC_NEXT();
            }
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_obj_eq(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb], other = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY(recv == RB_NIL || recv == RB_TRUE || recv == RB_FALSE ||
            (rb_is_fixnum(recv) && (rb_is_fixnum(other) || other == RB_NIL)))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = (recv == other) ? RB_TRUE : RB_FALSE;
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_nil_neq(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb];
        if (RB_LIKELY(recv == RB_NIL)) {
            rb_value other = regs[((const rb_site *)code->metadata)[qc].args];
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = (other != RB_NIL) ? RB_TRUE : RB_FALSE;
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}

static RB_TC_CC rb_step tc_q_int_neq(TC_ARGS) {
    if (RB_LIKELY(TC_QUICK_OK())) {
        uint32_t qa = (h >> 8) & 255u, qb = (h >> 16) & 255u, qc = h >> 24;
        rb_value recv = regs[qb], other = regs[((const rb_site *)code->metadata)[qc].args];
        if (RB_LIKELY(rb_is_fixnum(recv) && (rb_is_fixnum(other) || other == RB_NIL))) {
            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
            ++s->next_identity;
            regs[qa] = (recv != other) ? RB_TRUE : RB_FALSE;
            TC_NEXT();
        }
    }
    __attribute__((musttail)) return tc_abc_send(TC_PASS);
}
#endif

#define TC_SEND_IMPL(a_in, b_in, c_in) do { \
    uint32_t a = (a_in), b = (b_in), c = (c_in); \
    rb_site site = ((const rb_site *)code->metadata)[c]; \
    rb_value receiver = regs[b]; \
    const rb_call_cache *resolved = NULL; \
    uint32_t arg_off = site.args; \
    RB_PROFILE(RB_PROF_OPCODE, OP_SEND); \
    if (RB_UNLIKELY(!TC_DIRECT())) { \
        rb_fiber *f = s->current; \
        if (b < code->local_count) receiver = rb_local_get(s, f->frame_count - 1, b); \
        if (site.argc && site.args < code->local_count) { \
            uint32_t tmp = a < code->local_count ? code->local_count : a; \
            if (site.argc != 1 || (site.flags & ~(1u | RB_TEXT_CHAIN)) || tmp >= r->nslot || \
                (a < code->local_count && tmp == b)) { \
                r->pc = TC_PC_LOGICAL(); \
                return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid local argument"); \
            } \
            arg_off = tmp; \
            rb_register_store(s, f, r->base + tmp, rb_local_get(s, f->frame_count - 1, site.args)); \
        } \
    } \
    if (RB_FAST_FIXNUM && RB_CALL_CACHE_SIZE && site.argc == 1 && !(site.flags & ~1u)) { \
        rb_value right = regs[arg_off]; \
        if (((receiver & right) & UINT64_C(1)) && RB_LIKELY(s->gc.phase != RB_GC_SWEEP) && \
            RB_LIKELY(s->next_identity != UINT64_MAX)) { \
            uint32_t index = (code->site_base + c) & (RB_CALL_CACHE_SIZE ? (RB_CALL_CACHE_SIZE - 1) : 0); \
            const rb_call_cache *cache = &s->call_cache[index]; \
            if (RB_LIKELY(cache->epoch == s->lookup_epoch && \
                cache->call_flags == (site.flags | RB_CACHE_SITE) && \
                cache->code == code && cache->pc == ((uint32_t)((pc - 1) - code->words) << 2) && \
                cache->cref == r->cref)) { \
                unsigned fop = s->fixnum_op[index]; \
                if (RB_LIKELY(fop != 0)) { \
                    RB_CACHE_EVENT(s, RB_CACHE_HIT); \
                    cd = tc_quicken_fixnum_word(s, r, code, pc - 1, h, site.args, cd, fop); \
                    if (fop >= RB_FOP_EQ) { \
                        int yes = fixnum_compare(fop, receiver, right); \
                        rb_value value = yes ? RB_TRUE : RB_FALSE; \
                        ++s->next_identity; \
                        RB_CACHE_EVENT(s, RB_FAST_HIT); \
                        if (RB_LIKELY(TC_DIRECT() || a >= code->local_count)) regs[a] = value; \
                        else rb_local_set(s, s->current->frame_count - 1, a, value); \
                        if (RB_LIKELY(cd >= 8u)) { \
                            uint32_t nh = *pc, nop = nh & 255u, target = 0; \
                            int fused = 0; \
                            if (((nh >> 8) & 255u) == a && (nop == OP_BRANCH_FALSE || nop == OP_BRANCH_TRUE)) { \
                                target = (nh >> 16) & 255u; fused = 1; \
                            } else if (((nh >> 8) & 255u) == a && \
                                       (nop == OP_BRANCH_FALSE + RB_I_AD || nop == OP_BRANCH_TRUE + RB_I_AD)) { \
                                nop -= RB_I_AD; target = nh >> 16; fused = 1; \
                            } else if ((nop == OP_BRANCH_FALSE + RB_I_PAIR || nop == OP_BRANCH_TRUE + RB_I_PAIR) && \
                                       (code->flags & C_WIDE)) { \
                                const uint32_t *tail = code->words + (code->word_count >> 2); \
                                uint32_t at = nh >> 8; \
                                if (at < *tail) { \
                                    uint32_t p = tail[1 + at]; \
                                    if ((p & UINT16_MAX) == a) { \
                                        nop -= RB_I_PAIR; target = p >> 16; fused = 1; \
                                    } \
                                } \
                            } \
                            if (fused) { \
                                if ((pc[-1] & 255u) < RB_I_PAIR) RB_PROFILE(RB_PROF_SEND_SUCCESSOR, nop); \
                                cd -= 4u; ++s->instructions; \
                                RB_PROFILE(RB_PROF_OPCODE, nop); \
                                ++pc; \
                                if ((nop == OP_BRANCH_TRUE) == yes) { \
                                    const uint32_t *t = code->words + target; \
                                    if (t < pc) TC_POLL_SOON(); \
                                    pc = t; \
                                } \
                                TC_NEXT(); \
                            } \
                        } \
                        TC_NEXT(); \
                    } \
                    { \
                        rb_value value = fixnum_arith(fop, receiver, right); \
                        if (RB_LIKELY(value != RB_UNDEF)) { \
                            ++s->next_identity; \
                            RB_CACHE_EVENT(s, RB_FAST_HIT); \
                            if (RB_LIKELY(TC_DIRECT() || a >= code->local_count)) regs[a] = value; \
                            else rb_local_set(s, s->current->frame_count - 1, a, value); \
                            TC_NEXT(); \
                        } \
                    } \
                    resolved = cache; \
                    RB_CACHE_EVENT(s, RB_FAST_MISS); \
                } \
            } \
        } \
    } \
    r->pc = TC_PC_LOGICAL(); \
    { \
        uint32_t base = r->base; \
        if (RB_CALL_CACHE_SIZE && RB_LIKELY(!resolved)) { \
            int fast = rb_fast_send_site(s, r, c, receiver, base + arg_off, base + a); \
            if (RB_LIKELY(fast != 0)) { \
                if (fast == 1) { __attribute__((musttail)) return tc_reload_frame(TC_PASS); } \
                if (RB_UNLIKELY(fast < 0)) return failed(s, RB_OOM); \
                if (fast == 3) TC_POLL_SOON(); \
                if (RB_QUICKEN_FIXNUM && RB_UNLIKELY(!TC_QUICK_OK())) \
                    cd = (cd & ~2u) | vm_quick_bit(s, r, code, cd & 1u); \
                TC_NEXT(); \
            } \
        } \
        return vm_send_slow(s, s->current, r, code, a, site, receiver, base + arg_off, resolved, 0); \
    } \
} while (0)

#if !RB_CALL_CACHE_SIZE || !RB_FAST_FIXNUM
/* Keep TC_SEND_IMPL valid even when call_cache / fixnum_op fields are absent. */
#undef TC_SEND_IMPL
#define TC_SEND_IMPL(a_in, b_in, c_in) do { \
    uint32_t a = (a_in), b = (b_in), c = (c_in); \
    rb_site site = ((const rb_site *)code->metadata)[c]; \
    rb_value receiver = regs[b]; \
    uint32_t arg_off = site.args; \
    RB_PROFILE(RB_PROF_OPCODE, OP_SEND); \
    if (RB_UNLIKELY(!TC_DIRECT())) { \
        rb_fiber *f = s->current; \
        if (b < code->local_count) receiver = rb_local_get(s, f->frame_count - 1, b); \
        if (site.argc && site.args < code->local_count) { \
            uint32_t tmp = a < code->local_count ? code->local_count : a; \
            if (site.argc != 1 || (site.flags & ~(1u | RB_TEXT_CHAIN)) || tmp >= r->nslot || \
                (a < code->local_count && tmp == b)) { \
                r->pc = TC_PC_LOGICAL(); \
                return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid local argument"); \
            } \
            arg_off = tmp; \
            rb_register_store(s, f, r->base + tmp, rb_local_get(s, f->frame_count - 1, site.args)); \
        } \
    } \
    r->pc = TC_PC_LOGICAL(); \
    if (RB_CALL_CACHE_SIZE) { \
        int fast = rb_fast_send_site(s, r, c, receiver, r->base + arg_off, r->base + a); \
        if (RB_LIKELY(fast != 0)) { \
            if (fast == 1) { __attribute__((musttail)) return tc_reload_frame(TC_PASS); } \
            if (RB_UNLIKELY(fast < 0)) return failed(s, RB_OOM); \
            if (fast == 3) TC_POLL_SOON(); \
            TC_NEXT(); \
        } \
    } \
    return vm_send_slow(s, s->current, r, code, a, site, receiver, r->base + arg_off, NULL, 0); \
} while (0)
#endif

static RB_TC_CC rb_step tc_abc_send(TC_ARGS) {
    TC_SEND_IMPL((h >> 8) & 255u, (h >> 16) & 255u, h >> 24);
}

static RB_TC_CC rb_step tc_abc_get(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u, b = (h >> 16) & 255u, c = h >> 24;
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_GET);
    if (RB_LIKELY(!b && TC_DIRECT())) {
        TC_STORE_NEXT(a, regs[c]);
    }
    if (!b) value = rb_local_get(s, s->current->frame_count - 1, c);
    else if (RB_LIKELY(r->flags & RB_F_LIVE_OUTER)) {
        rb_fiber *f = s->current;
        uint32_t idx = r->outer_frame;
        const rb_frame *owner = &f->frames[idx];
        if (RB_LIKELY(b == 1)) {
            value = RB_LIKELY(rb_direct_local(owner)) ? f->values[owner->base + c] : rb_local_get(s, idx, c);
        } else {
            uint32_t d = b - 1u;
            while (d && (owner->flags & RB_F_LIVE_OUTER)) {
                idx = owner->outer_frame;
                owner = &f->frames[idx];
                --d;
            }
            if (!d) {
                value = RB_LIKELY(rb_direct_local(owner)) ? f->values[owner->base + c] : rb_local_get(s, idx, c);
            } else {
                rb_env *e = owner->env;
                rb_upvalue *u;
                if (owner->flags & RB_F_LAZY_ENV) --d;
                while (d--) e = e->outer;
                u = e->cells[c];
                assert(u);
                value = u->state == RB_UV_CLOSED ? u->closed : u->owner->values[u->slot];
            }
        }
    } else if (b == 1 && (r->flags & RB_F_LAZY_ENV)) {
        rb_upvalue *u = r->env->cells[c];
        assert(u);
        value = u->state == RB_UV_CLOSED ? u->closed : u->owner->values[u->slot];
    } else value = env_get(s, r, b, c);
    TC_STORE_NEXT(a, value);
}

static RB_TC_CC rb_step tc_abc_set(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u, b = (h >> 16) & 255u, c = h >> 24;
    rb_value value = regs[a];
    RB_PROFILE(RB_PROF_OPCODE, OP_SET);
    if (RB_LIKELY(!b && TC_DIRECT())) {
        TC_STORE_NEXT(c, value);
    }
    if (!b) rb_local_set(s, s->current->frame_count - 1, c, value);
    else if (RB_LIKELY(r->flags & RB_F_LIVE_OUTER)) {
        rb_fiber *f = s->current;
        uint32_t idx = r->outer_frame;
        const rb_frame *owner = &f->frames[idx];
        if (RB_UNLIKELY(b > 1)) {
            uint32_t d = b - 1u;
            while (d && (owner->flags & RB_F_LIVE_OUTER)) {
                idx = owner->outer_frame;
                owner = &f->frames[idx];
                --d;
            }
            if (RB_UNLIKELY(d)) { env_set(s, r, b, c, value); TC_NEXT(); }
        }
        if (RB_LIKELY(rb_direct_local(owner))) {
            uint32_t slot = owner->base + c;
            f->values[slot] = value;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value))))
                vm_reg_barrier(s, slot, value);
        } else rb_local_set(s, idx, c, value);
    } else if (b == 1 && (r->flags & RB_F_LAZY_ENV)) {
        rb_upvalue *u = r->env->cells[c];
        assert(u);
        if (u->state == RB_UV_CLOSED) {
            if (RB_UNLIKELY(rb_gc_marking(s) && u->h.epoch == s->gc.epoch && (rb_is_heap(value) || rb_is_symbol(value))))
                rb_gc_shade_value(s, value);
            u->closed = value;
        } else {
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(value) || rb_is_symbol(value))))
                rb_gc_shade_value(s, value);
            u->owner->values[u->slot] = value;
        }
    } else env_set(s, r, b, c, value);
    TC_NEXT();
}

static RB_TC_CC rb_step tc_abc_bfalse(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u, b = (h >> 16) & 255u;
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_FALSE);
    value = RB_LIKELY(TC_DIRECT() || a >= code->local_count) ? regs[a] : rb_local_get(s, s->current->frame_count - 1, a);
    if (!rb_truthy(value)) {
        const uint32_t *t = code->words + b;
        if (t < pc) TC_POLL_SOON();
        pc = t;
    }
    TC_NEXT();
}

static RB_TC_CC rb_step tc_ad_bfalse(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u, b = h >> 16;
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_FALSE);
    value = RB_LIKELY(TC_DIRECT() || a >= code->local_count) ? regs[a] : rb_local_get(s, s->current->frame_count - 1, a);
    if (!rb_truthy(value)) {
        const uint32_t *t = code->words + b;
        if (t < pc) TC_POLL_SOON();
        pc = t;
    }
    TC_NEXT();
}

static RB_TC_CC rb_step tc_abc_btrue(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u, b = (h >> 16) & 255u;
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_TRUE);
    value = RB_LIKELY(TC_DIRECT() || a >= code->local_count) ? regs[a] : rb_local_get(s, s->current->frame_count - 1, a);
    if (rb_truthy(value)) {
        const uint32_t *t = code->words + b;
        if (t < pc) TC_POLL_SOON();
        pc = t;
    }
    TC_NEXT();
}

static RB_TC_CC rb_step tc_ad_btrue(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u, b = h >> 16;
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_TRUE);
    value = RB_LIKELY(TC_DIRECT() || a >= code->local_count) ? regs[a] : rb_local_get(s, s->current->frame_count - 1, a);
    if (rb_truthy(value)) {
        const uint32_t *t = code->words + b;
        if (t < pc) TC_POLL_SOON();
        pc = t;
    }
    TC_NEXT();
}

static RB_TC_CC rb_step tc_abc_jump(TC_ARGS) {
    const uint32_t *t = code->words + ((h >> 16) & 255u);
    RB_PROFILE(RB_PROF_OPCODE, OP_JUMP);
    TC_BACKEDGE(t);
    pc = t;
    TC_NEXT();
}

static RB_TC_CC rb_step tc_ad_jump(TC_ARGS) {
    const uint32_t *t = code->words + (h >> 16);
    RB_PROFILE(RB_PROF_OPCODE, OP_JUMP);
    TC_BACKEDGE(t);
    pc = t;
    TC_NEXT();
}

static RB_TC_CC rb_step tc_abc_const(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u, b = (h >> 16) & 255u;
    rb_value value = code->constants[b];
    RB_PROFILE(RB_PROF_OPCODE, OP_CONST);
    if (RB_UNLIKELY(rb_type(value, RB_T_STRING) && !(rb_header_of(value)->flags & RB_OBJ_FROZEN))) {
        r->pc = TC_PC_LOGICAL();
        value = rb_string_copy(s, (const rb_string *)rb_header_of(value));
        if (RB_UNLIKELY(value == RB_UNDEF)) return failed(s, RB_OOM);
        TC_POLL_SOON();
    }
    TC_STORE_NEXT(a, value);
}

static RB_TC_CC rb_step tc_ad_const(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u, b = h >> 16;
    rb_value value = code->constants[b];
    RB_PROFILE(RB_PROF_OPCODE, OP_CONST);
    if (RB_UNLIKELY(rb_type(value, RB_T_STRING) && !(rb_header_of(value)->flags & RB_OBJ_FROZEN))) {
        r->pc = TC_PC_LOGICAL();
        value = rb_string_copy(s, (const rb_string *)rb_header_of(value));
        if (RB_UNLIKELY(value == RB_UNDEF)) return failed(s, RB_OOM);
        TC_POLL_SOON();
    }
    TC_STORE_NEXT(a, value);
}

static RB_TC_CC rb_step tc_abc_move(TC_ARGS) {
    RB_PROFILE(RB_PROF_OPCODE, OP_MOVE);
    TC_STORE_NEXT((h >> 8) & 255u, regs[(h >> 16) & 255u]);
}

static RB_TC_CC rb_step tc_ad_move(TC_ARGS) {
    RB_PROFILE(RB_PROF_OPCODE, OP_MOVE);
    TC_STORE_NEXT((h >> 8) & 255u, regs[h >> 16]);
}

static RB_TC_CC rb_step tc_abc_self(TC_ARGS) {
    RB_PROFILE(RB_PROF_OPCODE, OP_SELF);
    TC_STORE_NEXT((h >> 8) & 255u, r->self);
}

static RB_TC_CC rb_step tc_abc_finish(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u;
    rb_fiber *f = s->current;
    rb_value value = regs[a];
    uint32_t base = r->base;
    RB_PROFILE(RB_PROF_OPCODE, OP_FINISH);
    if (RB_UNLIKELY(f->frame_count - 1 <= s->run_limit || r->handler != RB_NO_INDEX || r->destination >= base ||
        (r->flags & ~(unsigned)(RB_F_LAMBDA | RB_F_CONSTRUCT | RB_F_CONVERT_PROC | RB_F_LIVE_OUTER)) != (RB_F_BYTECODE | RB_F_LAZY_ENV) ||
        f->transfer.kind != RB_X_NONE)) {
        r->pc = TC_PC_LOGICAL();
        return returned(s, value);
    }
    --f->frame_count;
    {
        rb_value res = (r->flags & RB_F_CONSTRUCT) ? r->self : value;
        uint32_t dst = r->destination;
        rb_frame *caller = &f->frames[f->frame_count - 1];
        if (RB_LIKELY(rb_direct_local(caller))) {
            f->values[dst] = res;
            if (RB_UNLIKELY(rb_gc_marking(s) && (rb_is_heap(res) || rb_is_symbol(res))))
                rb_gc_shade_value(s, res);
            f->value_count = base; f->cont_count = r->unwind_base;
            if (RB_LIKELY((caller->flags & RB_F_BYTECODE) && (caller->code->h.flags & RB_CODE_SEALED) &&
                (caller->code->flags & C_WORD_MASK) && !(caller->pc & 3u))) {
                TC_ENTER_FRAME(f, caller);
            }
            __attribute__((musttail)) return tc_reload_frame(TC_PASS);
        }
        rb_call_store(s, f, dst, res);
    }
    f->value_count = base; f->cont_count = r->unwind_base;
    __attribute__((musttail)) return tc_reload_frame(TC_PASS);
}

#define TC_YIELD_IMPL(a_in, b_in) do { \
    uint32_t a = (a_in), b = (b_in); \
    rb_fiber *f = s->current; \
    rb_site site = ((const rb_site *)code->metadata)[b]; \
    uint32_t base = r->base, args; \
    RB_PROFILE(RB_PROF_OPCODE, OP_YIELD); \
    if (RB_LIKELY(rb_is_sblock(r->block))) { \
        args = base + site.args; \
        if (RB_UNLIKELY(!TC_DIRECT() && site.argc && site.args < code->local_count)) { \
            args = base + a; \
            rb_register_store(s, f, args, rb_local_get(s, f->frame_count - 1, site.args)); \
        } \
        r->pc = TC_PC_LOGICAL(); \
        if (RB_LIKELY(site.flags == RB_META_YIELD)) { \
            rb_frame *nr = rb_fast_push_sblock(s, f, r, args, site.argc, base + a); \
            if (RB_LIKELY(nr != NULL)) TC_ENTER_FRAME(f, nr); \
        } \
        return vm_yield_slow(s, f, r, site, a, args); \
    } \
    if (RB_UNLIKELY(!rb_type(r->block, RB_T_PROC))) { \
        r->pc = TC_PC_LOGICAL(); \
        return vm_error(s, RB_CORE_LOCAL_JUMP_ERROR, "no block given"); \
    } \
    args = base + site.args; \
    if (RB_UNLIKELY(!TC_DIRECT() && site.argc && site.args < code->local_count)) { \
        args = base + a; \
        rb_register_store(s, f, args, rb_local_get(s, f->frame_count - 1, site.args)); \
    } \
    r->pc = TC_PC_LOGICAL(); \
    if (RB_LIKELY(site.flags == RB_META_YIELD && \
        rb_fast_push_proc(s, f, (rb_proc *)rb_header_of(r->block), args, site.argc, base + a))) { \
        __attribute__((musttail)) return tc_reload_frame(TC_PASS); \
    } \
    return vm_yield_slow(s, f, r, site, a, args); \
} while (0)

static RB_TC_CC rb_step tc_abc_yield(TC_ARGS) {
    TC_YIELD_IMPL((h >> 8) & 255u, (h >> 16) & 255u);
}

static RB_TC_CC rb_step tc_ad_yield(TC_ARGS) {
    TC_YIELD_IMPL((h >> 8) & 255u, h >> 16);
}

#define TC_IVAR_GET_IMPL(a_in, b_in, c_in) do { \
    uint32_t a = (a_in), b = (b_in), c = (c_in); \
    rb_value self = r->self, name = code->constants[b], value; \
    rb_table *table = rb_is_heap(self) ? rb_header_of(self)->ivars : NULL; \
    RB_PROFILE(RB_PROF_OPCODE, OP_IVAR_GET); \
    if (RB_LIKELY(table && (table->h.flags & RB_TABLE_SHAPED))) { \
        const rb_shape *shape = table->shape; \
        if (RB_LIKELY(shape != NULL)) { \
            rb_ivar_cache *ic = &s->ivar_cache[(code->site_base + b) & (RB_IVAR_CACHE_SIZE - 1)]; \
            if (RB_LIKELY(ic->shape == shape && ic->name == name && ic->epoch == s->shape_epoch)) { \
                value = table->shaped_values[ic->slot]; \
            } else { \
                const rb_shape *cur = shape; \
                while (cur && cur->name != name) cur = cur->parent; \
                if (cur) { \
                    ic->shape = shape; ic->name = name; ic->slot = cur->slot; ic->epoch = s->shape_epoch; \
                    value = table->shaped_values[cur->slot]; \
                } else value = RB_UNDEF; \
            } \
        } else value = RB_UNDEF; \
    } else value = table ? rb_table_get(table, name) : RB_UNDEF; \
    value = c ? (value == RB_UNDEF ? RB_FALSE : RB_TRUE) : (value == RB_UNDEF ? RB_NIL : value); \
    TC_STORE_NEXT(a, value); \
} while (0)

static RB_TC_CC rb_step tc_abc_ivar_get(TC_ARGS) {
    TC_IVAR_GET_IMPL((h >> 8) & 255u, (h >> 16) & 255u, h >> 24);
}

static RB_TC_CC rb_step tc_ad_ivar_get(TC_ARGS) {
    TC_IVAR_GET_IMPL((h >> 8) & 255u, h >> 16, 0u);
}

#define TC_IVAR_SET_IMPL(a_in, b_in) do { \
    uint32_t a = (a_in), b = (b_in); \
    int res; \
    RB_PROFILE(RB_PROF_OPCODE, OP_IVAR_SET); \
    if (RB_IVAR_SHAPES) { \
        rb_value self = r->self; \
        if (RB_LIKELY(rb_is_heap(self))) { \
            rb_header *owner = rb_header_of(self); \
            rb_table *table = owner->ivars; \
            if (RB_LIKELY(!(owner->flags & RB_OBJ_FROZEN) && owner->type != RB_T_BIGINT && owner->type != RB_T_FLOAT && \
                table && (table->h.flags & RB_TABLE_SHAPED))) { \
                rb_shape *cur = table->shape; \
                rb_value name = code->constants[b]; \
                rb_ivar_set_cache *ic = &s->ivar_set_cache[(code->site_base + b) & (RB_IVAR_CACHE_SIZE - 1)]; \
                if (RB_LIKELY(ic->epoch == s->shape_epoch && ic->old_shape == cur && ic->name == name && ic->new_shape)) { \
                    rb_value val = RB_LIKELY(TC_DIRECT() || a >= code->local_count) ? regs[a] : rb_local_get(s, s->current->frame_count - 1, a); \
                    rb_shape *ns = ic->new_shape; \
                    if (ns != cur) { \
                        ++ns->references; \
                        if (cur) --cur->references; \
                        table->shape = ns; \
                        if (RB_UNLIKELY(rb_gc_marking(s) && table->h.epoch == s->gc.epoch)) \
                            rb_gc_shade_value(s, name); \
                    } \
                    rb_gc_store_fast(s, &table->h, &table->shaped_values[ic->slot], val); \
                    TC_NEXT(); \
                } \
            } \
        } \
    } \
    r->pc = TC_PC_LOGICAL(); \
    res = vm_ivar_set_step(s, s->current, r, code, a, b); \
    if (RB_UNLIKELY(res <= 0)) return failed(s, (rb_status)(-res)); \
    if (res == 2) TC_POLL_SOON(); \
    TC_NEXT(); \
} while (0)

static RB_TC_CC rb_step tc_abc_ivar_set(TC_ARGS) {
    TC_IVAR_SET_IMPL((h >> 8) & 255u, (h >> 16) & 255u);
}

static RB_TC_CC rb_step tc_ad_ivar_set(TC_ARGS) {
    TC_IVAR_SET_IMPL((h >> 8) & 255u, h >> 16);
}

static RB_TC_CC rb_step tc_abc_hash(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u;
    rb_value value;
    RB_PROFILE(RB_PROF_OPCODE, OP_HASH);
    r->pc = TC_PC_LOGICAL();
    value = rb_hash_new(s);
    if (RB_UNLIKELY(value == RB_UNDEF)) return failed(s, RB_OOM);
    TC_POLL_SOON();
    TC_STORE_NEXT(a, value);
}

#define TC_COLD_RUN(op_in, a_in, b_in, c_in) do { \
    rb_fiber *_f = s->current; \
    rb_tc_cold_res _cr; \
    r->pc = TC_PC_LOGICAL(); \
    _cr = tc_call_cold_op(s, _f, r, code, (op_in), (a_in), (b_in), (c_in)); \
    if (!_cr.stay) return _cr.step; \
    if (_cr.stay == 2) TC_POLL_SOON(); \
    r = &_f->frames[_f->frame_count - 1]; \
    regs = _f->values + r->base; \
    { \
        uint32_t _dir = (uint32_t)rb_direct_local(r); \
        cd = (cd & ~3u) | vm_quick_bit(s, r, code, _dir) | _dir; \
    } \
    pc = code->words + (r->pc >> 2); \
    if (RB_UNLIKELY((r->pc >> 2) >= (rb_code_limit(code) >> 2))) { \
        cd -= 4u; \
        if (cd < 4u) { \
            __attribute__((musttail)) return tc_do_poll(s, pc, regs, code, r, cd, 0u); \
        } \
        ++s->instructions; \
        return vm_error(s, RB_CORE_RUNTIME_ERROR, "invalid instruction position"); \
    } \
    TC_NEXT(); \
} while (0)

#define TC_CONSTANT_IMPL(a_in, b_in) do { \
    uint32_t a = (a_in), b = (b_in); \
    RB_PROFILE(RB_PROF_OPCODE, OP_CONSTANT); \
    if (RB_CALL_CACHE_SIZE) { \
        rb_value name = code->constants[b]; \
        if (RB_LIKELY(s->gc.phase != RB_GC_SWEEP)) { \
            uint32_t idx = (rb_symbol_index(name) ^ (uint32_t)((uintptr_t)r->cref >> 5)) & (RB_CONST_CACHE_SIZE - 1); \
            const rb_const_cache *cc = &s->const_cache[idx]; \
            if (RB_LIKELY(cc->epoch == s->lookup_epoch && cc->cref == r->cref && cc->name == name)) { \
                TC_STORE_NEXT(a, cc->value); \
            } \
        } \
    } \
    TC_COLD_RUN(OP_CONSTANT, a, b, 0u); \
} while (0)

#if !RB_CALL_CACHE_SIZE
#undef TC_CONSTANT_IMPL
#define TC_CONSTANT_IMPL(a_in, b_in) do { \
    uint32_t a = (a_in), b = (b_in); \
    RB_PROFILE(RB_PROF_OPCODE, OP_CONSTANT); \
    TC_COLD_RUN(OP_CONSTANT, a, b, 0u); \
} while (0)
#endif

static RB_TC_CC rb_step tc_abc_constant(TC_ARGS) {
    TC_CONSTANT_IMPL((h >> 8) & 255u, (h >> 16) & 255u);
}

static RB_TC_CC rb_step tc_ad_constant(TC_ARGS) {
    TC_CONSTANT_IMPL((h >> 8) & 255u, h >> 16);
}

static RB_TC_CC rb_step tc_abc_arg_convert(TC_ARGS) {
    uint32_t a = (h >> 8) & 255u, b = (h >> 16) & 255u, c = h >> 24;
    RB_PROFILE(RB_PROF_OPCODE, OP_ARG_CONVERT);
    if (c == 1 && !(s->flags & RB_STRESS) &&
        *pc == (OP_ARG_CHECK | a << 8 | b << 16 | 1u << 24) &&
        (TC_DIRECT() || b >= code->local_count)) {
        rb_value value = regs[b];
        if (value == RB_NIL || rb_type(value, RB_T_PROC) || rb_is_sblock(value)) {
            ++pc;
            TC_STORE_NEXT(a, value);
        }
    }
    TC_COLD_RUN(OP_ARG_CONVERT, a, b, c);
}

#define TC_PROC_IMPL(a_in, b_in, c_in) do { \
    uint32_t a = (a_in), b = (b_in), c = (c_in); \
    RB_PROFILE(RB_PROF_OPCODE, OP_PROC); \
    if (RB_LIKELY(!c && !(s->flags & RB_STRESS) && a >= code->local_count && b <= 0xffffffu)) { \
        uint32_t nh = *pc, nop = nh & 255u; \
        if (RB_LIKELY(nop == OP_SEND || (nop >= RB_Q_FIX_ADD && nop <= RB_Q_LAST))) { \
            const rb_site *ns = &((const rb_site *)code->metadata)[nh >> 24]; \
            rb_value kv = code->constants[b]; \
            rb_fiber *f = s->current; \
            if (RB_LIKELY(rb_type(kv, RB_T_CODE) && \
                (ns->flags & (2u | RB_CALL_LITERAL)) == (2u | RB_CALL_LITERAL) && \
                !(ns->flags & (RB_ARGS_PACKED | RB_ARGS_KEYWORDS)) && \
                ns->argc >= 1 && ns->args + ns->argc - 1 == a && \
                ((nh >> 16) & 255u) != a && f->frame_count <= 0xffffffu)) { \
                rb_code *bcode = (rb_code *)rb_header_of(kv); \
                if (RB_LIKELY((bcode->h.flags & RB_CODE_SIMPLE_PARAMETERS) && (bcode->flags & C_BLOCK))) { \
                    regs[a] = rb_sblock(f->frame_count - 1, b); \
                    TC_NEXT(); \
                } \
            } \
        } \
    } \
    TC_COLD_RUN(OP_PROC, a, b, c); \
} while (0)

static RB_TC_CC rb_step tc_abc_proc(TC_ARGS) {
    TC_PROC_IMPL((h >> 8) & 255u, (h >> 16) & 255u, h >> 24);
}

static RB_TC_CC rb_step tc_ad_proc(TC_ARGS) {
    TC_PROC_IMPL((h >> 8) & 255u, h >> 16, 0u);
}

static RB_TC_CC rb_step tc_pair_jump(TC_ARGS) {
    uint32_t at = h >> 8, extent;
    const uint32_t *tail;
    if (RB_UNLIKELY(!(code->flags & C_WIDE))) {
        __attribute__((musttail)) return tc_bad_pc(TC_PASS);
    }
    tail = code->words + (code->word_count >> 2);
    extent = *tail++;
    if (RB_UNLIKELY(at >= extent)) {
        __attribute__((musttail)) return tc_bad_pc(TC_PASS);
    }
    RB_PROFILE(RB_PROF_OPCODE, OP_JUMP);
    {
        const uint32_t *t = code->words + (tail[at] >> 16);
        TC_BACKEDGE(t);
        pc = t;
    }
    TC_NEXT();
}

static RB_TC_CC rb_step tc_wide16(TC_ARGS) {
    uint32_t at = h >> 8, extent;
    const uint32_t *tail;
    uint32_t op, a, b, c;
    if (RB_UNLIKELY(!(code->flags & C_WIDE))) {
        __attribute__((musttail)) return tc_bad_pc(TC_PASS);
    }
    tail = code->words + (code->word_count >> 2);
    extent = *tail++;
    if (RB_UNLIKELY(at >= extent || extent - at < 2)) {
        __attribute__((musttail)) return tc_bad_pc(TC_PASS);
    }
    {
        uint32_t p = tail[at], q = tail[at + 1];
        op = p & UINT16_MAX;
        a = p >> 16; b = q & UINT16_MAX; c = q >> 16;
    }
#if RB_QUICKEN_FIXNUM
    if (RB_LIKELY(op >= RB_Q_FIX_ADD && op <= RB_Q_FIX_GE)) {
        if (RB_LIKELY(TC_QUICK_OK())) {
            rb_value left = regs[b], right = regs[((const rb_site *)code->metadata)[c].args];
            if (RB_LIKELY((left & right) & UINT64_C(1))) {
                if (op == RB_Q_FIX_ADD) {
                    int64_t z;
                    if (RB_LIKELY(!__builtin_add_overflow((int64_t)left, (int64_t)(right ^ UINT64_C(1)), &z))) {
                        RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                        ++s->next_identity;
                        regs[a] = (rb_value)z;
                        TC_NEXT();
                    }
                    __attribute__((musttail)) return tc_wide_slow(TC_PASS);
                }
                if (op == RB_Q_FIX_MOD) {
                    int64_t x = rb_fixnum_get(left), y = rb_fixnum_get(right);
                    if (RB_LIKELY(y != 0)) {
                        rb_value val;
                        if (RB_LIKELY(((uint64_t)x | (uint64_t)y) <= UINT32_MAX))
                            val = rb_fixnum((uint32_t)x % (uint32_t)y);
                        else {
                            int64_t z = x % y;
                            if (z && ((x < 0) != (y < 0))) z += y;
                            val = rb_fixnum(z);
                        }
                        RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                        ++s->next_identity;
                        regs[a] = val;
                        TC_NEXT();
                    }
                    __attribute__((musttail)) return tc_wide_slow(TC_PASS);
                }
                {
                    unsigned fop = op - RB_Q_FIX_ADD + 1u;
                    if (fop >= RB_FOP_EQ) {
                        int yes = (op == RB_Q_FIX_LT) ? ((int64_t)left < (int64_t)right) : fixnum_compare(fop, left, right);
                        RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                        ++s->next_identity;
                        regs[a] = yes ? RB_TRUE : RB_FALSE;
                        if (RB_LIKELY(cd >= 8u)) {
                            uint32_t nh = *pc, nop = nh & 255u;
                            if (nop == OP_BRANCH_FALSE + RB_I_PAIR || nop == OP_BRANCH_TRUE + RB_I_PAIR) {
                                uint32_t bat = nh >> 8;
                                if (RB_LIKELY(bat < extent)) {
                                    uint32_t bp = tail[bat];
                                    if ((bp & UINT16_MAX) == a) {
                                        cd -= 4u; ++s->instructions;
                                        RB_PROFILE(RB_PROF_OPCODE, nop - RB_I_PAIR);
                                        ++pc;
                                        if ((nop == OP_BRANCH_TRUE + RB_I_PAIR) == yes) {
                                            const uint32_t *t = code->words + (bp >> 16);
                                            if (t < pc) TC_POLL_SOON();
                                            pc = t;
                                        }
                                        TC_NEXT();
                                    }
                                }
                            }
                        }
                        TC_NEXT();
                    }
                    {
                        rb_value val = fixnum_arith(fop, left, right);
                        if (RB_LIKELY(val != RB_UNDEF)) {
                            RB_PROFILE(RB_PROF_OPCODE, OP_SEND);
                            ++s->next_identity;
                            regs[a] = val;
                            TC_NEXT();
                        }
                    }
                }
            }
        }
    }
#endif
    __attribute__((musttail)) return tc_wide_slow(TC_PASS);
}

static RB_TC_CC rb_step tc_wide_slow(TC_ARGS) {
    uint32_t at = h >> 8, extent, op = h & 255u, a = 0, b = 0, c = 0;
    const uint32_t *tail;
    if (RB_UNLIKELY(!(code->flags & C_WIDE))) {
        __attribute__((musttail)) return tc_bad_pc(TC_PASS);
    }
    tail = code->words + (code->word_count >> 2);
    extent = *tail++;
    if (RB_UNLIKELY(at >= extent)) {
        __attribute__((musttail)) return tc_bad_pc(TC_PASS);
    }
    if (op == RB_I_WIDE16 && extent - at >= 2) {
        uint32_t p = tail[at], q = tail[at + 1];
        op = p & UINT16_MAX;
        a = p >> 16; b = q & UINT16_MAX; c = q >> 16;
#if RB_QUICKEN_FIXNUM
        if (op >= RB_Q_FIX_ADD && op <= RB_Q_FIX_GE) op = OP_SEND;
#endif
        if (RB_UNLIKELY(op >= OP_COUNT)) {
            __attribute__((musttail)) return tc_bad_pc(TC_PASS);
        }
    } else if (op < 3 * OP_COUNT) {
        uint32_t p = tail[at];
        op -= RB_I_PAIR;
        a = p & UINT16_MAX;
        if (rb_pair_third(op)) { b = 0; c = p >> 16; }
        else { b = p >> 16; c = 0; }
    } else if (op == RB_I_WIDE32 && extent - at >= 4) {
        op = tail[at]; a = tail[at + 1]; b = tail[at + 2]; c = tail[at + 3];
        if (RB_UNLIKELY(op >= OP_COUNT)) {
            __attribute__((musttail)) return tc_bad_pc(TC_PASS);
        }
        if (op == OP_SEND) c >>= 4;
        else if (op == OP_YIELD) b >>= 4;
        else if (op >= OP_CLASS_EXT) {
            if (op == OP_JUMP || op == OP_BRANCH_FALSE || op == OP_BRANCH_TRUE) b >>= 2;
            else if (rb_b_shift(op, c)) {
                RB_PROFILE(RB_PROF_OPCODE, op);
                TC_COLD_RUN(op, a, b, c);
            }
        }
    } else {
        __attribute__((musttail)) return tc_bad_pc(TC_PASS);
    }
    switch (op) {
    case OP_SEND: TC_SEND_IMPL(a, b, c);
    case OP_GET: {
        rb_value value;
        RB_PROFILE(RB_PROF_OPCODE, OP_GET);
        if (RB_LIKELY(!b && TC_DIRECT())) TC_STORE_NEXT(a, regs[c]);
        value = !b ? rb_local_get(s, s->current->frame_count - 1, c) : env_get(s, r, b, c);
        TC_STORE_NEXT(a, value);
    }
    case OP_SET: {
        rb_value value = regs[a];
        RB_PROFILE(RB_PROF_OPCODE, OP_SET);
        if (RB_LIKELY(!b && TC_DIRECT())) TC_STORE_NEXT(c, value);
        if (!b) rb_local_set(s, s->current->frame_count - 1, c, value);
        else env_set(s, r, b, c, value);
        TC_NEXT();
    }
    case OP_BRANCH_FALSE: {
        rb_value value;
        RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_FALSE);
        value = RB_LIKELY(TC_DIRECT() || a >= code->local_count) ? regs[a] : rb_local_get(s, s->current->frame_count - 1, a);
        if (!rb_truthy(value)) {
            const uint32_t *t = code->words + b;
            if (t < pc) TC_POLL_SOON();
            pc = t;
        }
        TC_NEXT();
    }
    case OP_BRANCH_TRUE: {
        rb_value value;
        RB_PROFILE(RB_PROF_OPCODE, OP_BRANCH_TRUE);
        value = RB_LIKELY(TC_DIRECT() || a >= code->local_count) ? regs[a] : rb_local_get(s, s->current->frame_count - 1, a);
        if (rb_truthy(value)) {
            const uint32_t *t = code->words + b;
            if (t < pc) TC_POLL_SOON();
            pc = t;
        }
        TC_NEXT();
    }
    case OP_JUMP: {
        const uint32_t *t = code->words + b;
        RB_PROFILE(RB_PROF_OPCODE, OP_JUMP);
        TC_BACKEDGE(t);
        pc = t;
        TC_NEXT();
    }
    case OP_CONST: {
        rb_value value = code->constants[b];
        RB_PROFILE(RB_PROF_OPCODE, OP_CONST);
        if (RB_UNLIKELY(rb_type(value, RB_T_STRING) && !(rb_header_of(value)->flags & RB_OBJ_FROZEN))) {
            r->pc = TC_PC_LOGICAL();
            value = rb_string_copy(s, (const rb_string *)rb_header_of(value));
            if (RB_UNLIKELY(value == RB_UNDEF)) return failed(s, RB_OOM);
            TC_POLL_SOON();
        }
        TC_STORE_NEXT(a, value);
    }
    case OP_MOVE: RB_PROFILE(RB_PROF_OPCODE, OP_MOVE); TC_STORE_NEXT(a, regs[b]);
    case OP_SELF: RB_PROFILE(RB_PROF_OPCODE, OP_SELF); TC_STORE_NEXT(a, r->self);
    case OP_FINISH: {
        rb_fiber *f = s->current;
        rb_value value = regs[a];
        uint32_t base = r->base;
        RB_PROFILE(RB_PROF_OPCODE, OP_FINISH);
        if (RB_UNLIKELY(f->frame_count - 1 <= s->run_limit || r->handler != RB_NO_INDEX || r->destination >= base ||
            (r->flags & ~(unsigned)(RB_F_LAMBDA | RB_F_CONSTRUCT | RB_F_CONVERT_PROC | RB_F_LIVE_OUTER)) != (RB_F_BYTECODE | RB_F_LAZY_ENV) ||
            f->transfer.kind != RB_X_NONE)) {
            r->pc = TC_PC_LOGICAL();
            return returned(s, value);
        }
        --f->frame_count;
        rb_call_store(s, f, r->destination, (r->flags & RB_F_CONSTRUCT) ? r->self : value);
        f->value_count = base; f->cont_count = r->unwind_base;
        __attribute__((musttail)) return tc_reload_frame(TC_PASS);
    }
    case OP_YIELD: TC_YIELD_IMPL(a, b);
    case OP_IVAR_GET: TC_IVAR_GET_IMPL(a, b, c);
    case OP_IVAR_SET: TC_IVAR_SET_IMPL(a, b);
    case OP_HASH: {
        rb_value value;
        RB_PROFILE(RB_PROF_OPCODE, OP_HASH);
        r->pc = TC_PC_LOGICAL();
        value = rb_hash_new(s);
        if (RB_UNLIKELY(value == RB_UNDEF)) return failed(s, RB_OOM);
        TC_POLL_SOON();
        TC_STORE_NEXT(a, value);
    }
    case OP_CONSTANT: TC_CONSTANT_IMPL(a, b);
    case OP_ARG_CONVERT:
        RB_PROFILE(RB_PROF_OPCODE, OP_ARG_CONVERT);
        TC_COLD_RUN(OP_ARG_CONVERT, a, b, c);
    case OP_PROC: TC_PROC_IMPL(a, b, c);
    default:
        RB_PROFILE(RB_PROF_OPCODE, op);
        if (op >= OP_CLASS_EXT) b <<= rb_b_shift(op, c);
        TC_COLD_RUN(op, a, b, c);
    }
}

static RB_TC_CC rb_step tc_abc_cold(TC_ARGS) {
    uint32_t op = h & 255u, a = (h >> 8) & 255u, b = (h >> 16) & 255u, c = h >> 24;
    RB_PROFILE(RB_PROF_OPCODE, op);
    if (op >= OP_CLASS_EXT) b <<= rb_b_shift(op, c);
    TC_COLD_RUN(op, a, b, c);
}

static RB_TC_CC rb_step tc_ad_cold(TC_ARGS) {
    uint32_t op = (h & 255u) - RB_I_AD, a = (h >> 8) & 255u, b = h >> 16;
    RB_PROFILE(RB_PROF_OPCODE, op);
    if (op >= OP_CLASS_EXT) b <<= rb_b_shift(op, 0u);
    TC_COLD_RUN(op, a, b, 0u);
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Woverride-init"
static const rb_tc_fn tc_dispatch[256] = {
    [0 ... OP_COUNT - 1] = tc_abc_cold,
    [RB_I_AD ... RB_I_PAIR - 1] = tc_ad_cold,
    [RB_I_PAIR ... 3 * OP_COUNT - 1] = tc_wide_slow,
    [3 * OP_COUNT ... 253] = tc_bad_pc,
    [RB_I_WIDE16] = tc_wide16,
    [RB_I_WIDE32] = tc_wide_slow,
    [OP_SEND] = tc_abc_send,
    [OP_GET] = tc_abc_get,
    [OP_SET] = tc_abc_set,
    [OP_BRANCH_FALSE] = tc_abc_bfalse,
    [OP_BRANCH_TRUE] = tc_abc_btrue,
    [OP_JUMP] = tc_abc_jump,
    [OP_CONST] = tc_abc_const,
    [OP_MOVE] = tc_abc_move,
    [OP_SELF] = tc_abc_self,
    [OP_FINISH] = tc_abc_finish,
    [OP_YIELD] = tc_abc_yield,
    [OP_IVAR_GET] = tc_abc_ivar_get,
    [OP_IVAR_SET] = tc_abc_ivar_set,
    [OP_HASH] = tc_abc_hash,
    [OP_CONSTANT] = tc_abc_constant,
    [OP_ARG_CONVERT] = tc_abc_arg_convert,
    [OP_PROC] = tc_abc_proc,
    [RB_I_AD + OP_BRANCH_FALSE] = tc_ad_bfalse,
    [RB_I_AD + OP_BRANCH_TRUE] = tc_ad_btrue,
    [RB_I_AD + OP_JUMP] = tc_ad_jump,
    [RB_I_AD + OP_CONST] = tc_ad_const,
    [RB_I_AD + OP_MOVE] = tc_ad_move,
    [RB_I_AD + OP_YIELD] = tc_ad_yield,
    [RB_I_AD + OP_IVAR_GET] = tc_ad_ivar_get,
    [RB_I_AD + OP_IVAR_SET] = tc_ad_ivar_set,
    [RB_I_AD + OP_CONSTANT] = tc_ad_constant,
    [RB_I_AD + OP_PROC] = tc_ad_proc,
    [RB_I_PAIR + OP_JUMP] = tc_pair_jump,
#if RB_QUICKEN_FIXNUM
    [RB_Q_FIX_ADD] = tc_q_fix_add,
    [RB_Q_FIX_SUB] = tc_q_fix_sub,
    [RB_Q_FIX_MUL] = tc_q_fix_mul,
    [RB_Q_FIX_DIV] = tc_q_fix_div,
    [RB_Q_FIX_MOD] = tc_q_fix_mod,
    [RB_Q_FIX_AND] = tc_q_fix_and,
    [RB_Q_FIX_OR]  = tc_q_fix_or,
    [RB_Q_FIX_XOR] = tc_q_fix_xor,
    [RB_Q_FIX_EQ]  = tc_q_fix_eq,
    [RB_Q_FIX_LT]  = tc_q_fix_lt,
    [RB_Q_FIX_LE]  = tc_q_fix_le,
    [RB_Q_FIX_GT]  = tc_q_fix_gt,
    [RB_Q_FIX_GE]  = tc_q_fix_ge,
    [RB_Q_SEND_RUBY] = tc_q_send_ruby,
    [RB_Q_SEND_PROC] = tc_q_send_proc,
    [RB_Q_CLASS_NEW] = tc_q_class_new,
    [RB_Q_ARR_AT] = tc_q_arr_at,
    [RB_Q_ARR_SET] = tc_q_arr_set,
    [RB_Q_ARR_LEN] = tc_q_arr_len,
    [RB_Q_ARR_EMPTY] = tc_q_arr_empty,
    [RB_Q_ARR_POP] = tc_q_arr_pop,
    [RB_Q_ARR_PUSH] = tc_q_arr_push,
    [RB_Q_STR_BYTESIZE] = tc_q_str_bytesize,
    [RB_Q_STR_EQ] = tc_q_str_eq,
    [RB_Q_STR_ADD] = tc_q_str_add,
    [RB_Q_RNG_BEGIN] = tc_q_rng_begin,
    [RB_Q_RNG_END] = tc_q_rng_end,
    [RB_Q_RNG_EXCL] = tc_q_rng_excl,
    [RB_Q_HASH_LEN] = tc_q_hash_len,
    [RB_Q_HASH_KEY] = tc_q_hash_key,
    [RB_Q_HASH_GET] = tc_q_hash_get,
    [RB_Q_HASH_SET] = tc_q_hash_set,
    [RB_Q_INT_TOF] = tc_q_int_tof,
    [RB_Q_FLT_ADD] = tc_q_flt_add,
    [RB_Q_FLT_SUB] = tc_q_flt_sub,
    [RB_Q_FLT_MUL] = tc_q_flt_mul,
    [RB_Q_FLT_ABS] = tc_q_flt_abs,
    [RB_Q_FLT_TOI] = tc_q_flt_toi,
    [RB_Q_OBJ_EQ] = tc_q_obj_eq,
    [RB_Q_NIL_NEQ] = tc_q_nil_neq,
    [RB_Q_INT_NEQ] = tc_q_int_neq,
#endif
};
#pragma clang diagnostic pop

static rb_step vm_run_loop(rb_state *s, uint32_t limit) {
    uint32_t saved_limit = s->run_limit;
    rb_step step;
    s->run_limit = limit;
    step = tc_reload_frame(s, NULL, NULL, NULL, NULL, 0u, 0u);
    s->run_limit = saved_limit;
    return step;
}

#undef TC_PROC_IMPL
#undef TC_CONSTANT_IMPL
#undef TC_COLD_RUN
#undef TC_IVAR_SET_IMPL
#undef TC_IVAR_GET_IMPL
#undef TC_YIELD_IMPL
#undef TC_SEND_IMPL
#undef TC_ENTER_FRAME
#undef TC_STORE_NEXT
#undef TC_NEXT
#undef TC_PC_LOGICAL
#undef TC_BACKEDGE
#undef TC_POLL_SOON
#undef TC_QUICK_OK
#undef TC_DIRECT
#undef TC_PASS
#undef TC_ARGS
#undef RB_TC_CC
