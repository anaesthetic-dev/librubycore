#include "rb_internal.h"

/* All three quickening paths must initialize the same allocation, including
 * the optional rejection bits. An IC miss is never a language-level OOM. */
RB_NOINLINE int rb_prepare_sites(rb_state *s, rb_code *code, uint32_t ordinal) {
    if (!code->ics) {
        uint32_t count=code->metadata_bytes/(uint32_t)sizeof(rb_site);
        rb_value saved=s->pending_error;
        if (count>256u) count=256u;
        if (ordinal>=count) return 0;
        size_t size=rb_site_bytes(count);
        code->ics=rb_mem(s,NULL,0,size);
        if (!code->ics) { s->pending_error=saved; return 0; }
        memset(code->ics,0,size);
        code->ic_count=(uint16_t)count;
        code->ic_epoch=s->quick_epoch;
    } else if (code->ic_epoch!=s->quick_epoch) {
        memset(code->ics,0,(size_t)code->ic_count*sizeof(*code->ics));
        code->ic_epoch=s->quick_epoch;
    }
    return ordinal<code->ic_count;
}

/* A logical PC addresses the opcode, never an operand or the end marker. */
static int entry(const rb_code *c, uint32_t pc) { return !(pc&3u) && pc<c->word_count; }

/* Derive the same body entry when sealing and when unwinding into a live Proc.
 * A caller paused in its header hasn't entered the body, even at the last skip. */
uint32_t rb_code_redo_body(const rb_code *c) {
    uint32_t pc=0,op,end,n=c->word_count;
    if (!c->words || !n || (n&3u) || (c->flags & C_WORD_MASK)==C_WORD_MASK ||
        (c->flags & (C_PROC|C_METHOD|C_CLASS|C_RAW_ARGS))!=C_PROC) return RB_NO_INDEX;
    if (c->flags & C_DECOMPOSE) {
        pc=rb_decompose_header(c); if (!pc) return RB_NO_INDEX;
    } else if (c->flags & C_FOR) {
        if (n<8 || rb_code_word(c,0)!=OP_SET) return RB_NO_INDEX;
        pc=4;
    }
    if (rb_code_word(c,pc)==OP_AUTOSPLIT) {pc+=4; if (pc>=n) return RB_NO_INDEX;}
    while ((op=rb_code_word(c,pc))==OP_DEFAULT || op==OP_KEY_DEFAULT || op==OP_PATTERN) {
        end=rb_code_word(c,pc+2);
        if ((c->flags & (C_FOR|C_DECOMPOSE)) || end<=pc || !entry(c,end)) return RB_NO_INDEX;
        pc=end;
    }
    return op==OP_CONST || op==OP_ENTER ? pc : RB_NO_INDEX;
}

static int region_valid(const rb_code *c, uint32_t id) {
    const rb_handler *h=c->handlers+id; const uint32_t *w=c->words;
    uint32_t start=h->start_pc,body=h->end_pc,leave=h->entry_pc,resume=h->resume_pc;
    if (h->value_slot<c->local_count || h->value_slot>=c->register_count || h->transfer_mask ||
        (h->next!=RB_NO_INDEX && h->next>=id) || !entry(c,resume) || ((start|body|leave)&3u) ||
        start>=resume || body>=resume || leave>=resume) return 0;
    if (h->kind==RB_H_LOOP) {
        return start>=4 && start<body && body<leave && resume-leave==4 &&
            w[start-4]==OP_LOOP_ENTER && w[start-3]==id &&
            (w[body-4]==OP_BRANCH_TRUE || w[body-4]==OP_BRANCH_FALSE) && w[body-2]==leave &&
            w[leave-4]==OP_JUMP && w[leave-2]==start && w[leave]==OP_LOOP_LEAVE && w[leave+1]==id;
    }
    if ((h->kind & ~(RB_H_RESCUE|RB_H_ENSURE)) || w[start]!=OP_ENTER || w[start+1]!=id) return 0;
    if (h->kind & RB_H_ENSURE) {
        if (body<=start || w[resume-4]!=OP_END_ENSURE || w[resume-3]!=id) return 0;
    } else if (body) return 0;
    if (h->kind & RB_H_RESCUE) return leave>start && (!body || leave<body) && w[leave]==OP_CAUGHT && w[leave+2]==id;
    return leave==body;
}

/* Verify that a simple method never escapes its incoming block (either
 * r->block or a trailing &block parameter). Only OP_YIELD and immediate
 * OP_ARG_CONVERT + OP_ARG_CHECK + OP_SEND block-forwarding may touch it. */
static int code_can_borrow_block(const rb_code *c, const rb_parameters *params) {
    const uint32_t *w = c->words;
    uint32_t n = c->word_count, pc;
    uint32_t blk_slot = (c->flags & C_ARGMAP) ? params->block : RB_NO_INDEX;
    uint32_t fwd_pcs[8];
    unsigned fwd_count = 0, fi;
    for (pc = 0; pc < n; pc += 4) {
        uint32_t op = w[pc];
        if (op == OP_NAMED || op == OP_PROC || op == OP_SUPER ||
            op == OP_FORWARD || op == OP_DEF || op == OP_DEF_EXT ||
            op == OP_CLASS || op == OP_CLASS_EXT || op == OP_PROBE)
            return 0;
    }
    if (blk_slot == RB_NO_INDEX) return 1;
    for (pc = 0; pc < n; pc += 4) {
        uint32_t op = w[pc], a = w[pc + 1], b = w[pc + 2], d = w[pc + 3];
        if (op == OP_ARG_CONVERT) {
            rb_site site;
            if (d != 1 || b != blk_slot || a < c->local_count || pc + 12 > n ||
                w[pc + 4] != OP_ARG_CHECK || w[pc + 5] != a || w[pc + 6] != blk_slot || w[pc + 7] != 1 ||
                w[pc + 8] != OP_SEND || w[pc + 10] == a)
                return 0;
            memcpy(&site, c->metadata + w[pc + 11], sizeof(site));
            if (!(site.flags & 2u) || (site.flags & (RB_ARGS_PACKED | RB_ARGS_KEYWORDS)) ||
                !site.argc || site.args + site.argc - 1 != a || fwd_count == 8)
                return 0;
            fwd_pcs[fwd_count++] = pc;
            pc += 4; /* Skip verified OP_ARG_CHECK. */
            continue;
        }
        switch (op) {
        case OP_CONST: case OP_SELF: case OP_HASH: case OP_CONSTANT: case OP_FINISH:
        case OP_RETURN: case OP_BREAK: case OP_NEXT: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE:
        case OP_IVAR_GET: case OP_IVAR_SET:
            if (a == blk_slot) return 0;
            break;
        case OP_MOVE: case OP_CONSTANT_AT: case OP_STRINGIFY: case OP_INTERN_TEXT:
            if (a == blk_slot || b == blk_slot) return 0;
            break;
        case OP_GET:
            if (a == blk_slot || (!b && d == blk_slot)) return 0;
            break;
        case OP_SET:
            if (a == blk_slot || (!b && d == blk_slot)) return 0;
            break;
        case OP_JUMP:
            break;
        case OP_SEND: {
            rb_site site;
            memcpy(&site, c->metadata + d, sizeof(site));
            if (a == blk_slot || b == blk_slot ||
                (blk_slot >= site.args && blk_slot < site.args + site.argc))
                return 0;
            break;
        }
        case OP_YIELD: {
            rb_site site;
            memcpy(&site, c->metadata + b, sizeof(site));
            if (a == blk_slot || (blk_slot >= site.args && blk_slot < site.args + site.argc))
                return 0;
            break;
        }
        case OP_ARRAY: case OP_TEXT_JOIN:
            if (a == blk_slot || (blk_slot >= b && blk_slot < b + d)) return 0;
            break;
        case OP_RANGE: case OP_RANGE_COMPARE:
            if (a == blk_slot || b == blk_slot || b + 1 == blk_slot) return 0;
            break;
        default:
            return 0;
        }
    }
    /* Ensure no branch jumps into the middle of a matched forward sequence. */
    if (fwd_count) {
        for (pc = 0; pc < n; pc += 4) {
            uint32_t op = w[pc];
            if (op == OP_JUMP || op == OP_BRANCH_FALSE || op == OP_BRANCH_TRUE) {
                uint32_t target = w[pc + 2];
                for (fi = 0; fi < fwd_count; ++fi)
                    if (target == fwd_pcs[fi] + 4 || target == fwd_pcs[fi] + 8) return 0;
            }
        }
    }
    return 1;
}

/* The image reader separately verifies its smaller instruction/constant
 * language and lexical ancestors. Runtime handler activation and invocation
 * ownership are checked against the actual frame when a transfer is taken. */
rb_status rb_code_seal(rb_state *s, rb_code *c, enum rb_code_origin origin) {
    uint32_t pc,i,line=0,redo=RB_NO_INDEX,n=c->word_count; const uint32_t *w=c->words;
    rb_parameters params = {0}; rb_status status;
    int simple_parameters=0, simple_kw=0, initial_ivar=0, has_super=0, block_borrow=0, has_autosplit=0;
    rb_value fields[RB_INLINE_FIELDS];
    uint32_t field_count=0;
    if (!w || !n || (n&3u) || (c->flags&C_WORD_MASK) || !c->register_count || c->local_count>c->register_count ||
        (c->constant_count && !c->constants) || (c->local_count && !c->local_names) ||
        c->unwind_reserve!=c->handler_count || (c->handler_count && !c->handlers) ||
        (c->metadata_bytes && !c->metadata) || c->metadata_bytes%sizeof(rb_site) || c->argmap_offset%sizeof(rb_site) ||
        w[n-4]!=OP_FINISH || w[n-3]>=c->register_count || w[n-2] || w[n-1]) goto invalid;
    if (origin==RB_SEAL_ENUM_DRIVER || origin==RB_SEAL_ENUM_SINK) {
        int sink=origin==RB_SEAL_ENUM_SINK;
        if (n!=8 || c->flags!=(C_PROC|(sink ? C_RAW_ARGS : 0u)) || c->register_count!=1 ||
            c->local_count || c->constant_count || c->metadata_bytes || c->handler_count ||
            w[0]!=(unsigned)(sink ? OP_ENUM_YIELD : OP_ENUM_DRIVE) || (w[1]|w[2]|w[3])) goto invalid;
    } else if (origin==RB_SEAL_UNITS) {
        if (c->flags || c->register_count!=1 || c->local_count || c->handler_count || c->metadata_bytes ||
            n==4 || n/4-1!=c->constant_count) goto invalid;
        for (i=0;i<c->constant_count;++i) if (w[4*i]!=OP_UNIT || w[4*i+1] || w[4*i+2]!=i || w[4*i+3] ||
            !rb_type(c->constants[i],RB_T_CODE) || rb_code_flags((rb_code *)rb_header_of(c->constants[i]))) goto invalid;
    } else {
        if (origin!=RB_SEAL_SOURCE || (c->flags&C_RAW_ARGS)) goto invalid;
        c->h.flags &= (uint8_t)(UINT8_MAX ^ (RB_CODE_SEALED|RB_CODE_SIMPLE_PARAMETERS|RB_CODE_INITIAL_IVAR|RB_CODE_BLOCK_BORROW));
        c->simple_arity=0;
        status=rb_parameters_read(s,c,&params); if (status!=RB_OK) return status;
        /* Only a positional prefix and an optional final &block can bind
         * without running argument conversion or reserving unwind state.
         * Pure multi-arg blocks start with OP_DECOMPOSE or OP_AUTOSPLIT,
         * both no-ops when argc != 1; simple_proc and rb_fast_push_sblock
         * always decline argc == 1 when positional > 1. */
        has_autosplit = (c->flags & C_BLOCK) && ((c->flags & 0xffffu) > 1) &&
            ((w[0]==OP_AUTOSPLIT && !(c->flags & C_DECOMPOSE) &&
              w[1]>=c->local_count && w[1]<c->register_count && c->register_count-w[1]>=2 && !w[2] && !w[3]) ||
             (w[0]==OP_DECOMPOSE && (c->flags & C_DECOMPOSE) && !(c->flags & C_ARGMAP) &&
              w[1]==c->local_count && !w[2] && !w[3]));
        if (!c->unwind_reserve && !(c->flags & C_FOR) &&
            ((!(c->flags & C_DECOMPOSE) && w[0]!=OP_AUTOSPLIT) || has_autosplit)) {
            unsigned kind=c->flags & (C_METHOD|C_PROC|C_CLASS);
            if (kind==C_METHOD || kind==C_PROC) {
                if (!(c->flags&C_ARGMAP)) simple_parameters=1;
                else if (params.pre+1==(c->flags&0xffffu) && params.block==params.pre) {
                    for (i=0;i<params.pre;++i) if (rb_parameter_at(c,i).local!=i) break;
                    simple_parameters=i==params.pre;
                } else if (kind==C_METHOD && params.optional && params.rest==RB_NO_INDEX &&
                           !params.post && !rb_accepts_keywords(&params) &&
                           params.block==RB_NO_INDEX &&
                           params.pre+params.optional==(c->flags&0xffffu) && w[0]==OP_DEFAULT) {
                    uint32_t total=params.pre+params.optional, dpc=0;
                    for (i=0;i<total;++i) if (rb_parameter_at(c,i).local!=i) break;
                    if (i==total) {
                        while (dpc<n && w[dpc]==OP_DEFAULT && w[dpc+2]>dpc && w[dpc+2]<n && !(w[dpc+2]&3u))
                            dpc=w[dpc+2];
                        if (dpc && dpc<n && w[dpc]!=OP_DEFAULT)
                            simple_parameters=1;
                    }
                } else if (!(c->flags&C_FORWARD) && rb_accepts_keywords(&params) && !params.nokey &&
                           !params.optional && params.rest==RB_NO_INDEX && !params.post &&
                           params.block==RB_NO_INDEX && params.pre<=4 && params.keyreq+params.key<=4 &&
                           params.pre+params.keyreq+params.key+(params.keyrest!=RB_NO_INDEX)==(c->flags&0xffffu)) {
                    for (i=0;i<params.pre;++i) if (rb_parameter_at(c,i).local!=i) break;
                    simple_kw=i==params.pre;
                }
            }
        }
        for (i=0;i<c->handler_count;++i) if (!region_valid(c,i)) goto invalid;
        for (i=0;i<c->metadata_bytes;i+=sizeof(rb_site)) {
            rb_site m; memcpy(&m,c->metadata+i,sizeof(m));
            if ((m.flags & ~RB_LINE_FILE)==RB_META_LINE) {
                uint32_t file=m.flags & RB_LINE_FILE;
                if (!entry(c,m.selector) || (file && (file>c->constant_count || !rb_type(c->constants[file-1],RB_T_STRING)))) goto invalid;
                if (!line) line=i+1;
            }
        }
        for (pc=0;pc<n;pc+=4) {
            uint32_t op=w[pc],a=w[pc+1],b=w[pc+2],d=w[pc+3];
            if (op>=OP_COUNT || op==OP_ENUM_DRIVE || op==OP_ENUM_YIELD || op==OP_UNIT) goto invalid;
            switch (op) {
            case OP_CONST:
                if (a>=c->register_count || b>=c->constant_count || d) goto invalid;
                break;
            case OP_MOVE:
                if (a>=c->register_count || b>=c->register_count || d) goto invalid;
                break;
            case OP_GET: case OP_SET:
                if (a>=c->register_count || (!b && d>=c->local_count)) goto invalid;
                break;
            case OP_SELF: case OP_FINISH:
                if (a>=c->register_count || b || d) goto invalid;
                break;
            case OP_YIELD: {
                rb_site site;
                if (d || a>=c->register_count || b%sizeof(site) || b>=c->metadata_bytes) goto invalid;
                memcpy(&site,c->metadata+b,sizeof(site));
                if (!rb_yield_window(site,c->register_count,c->local_count,a)) goto invalid;
                break;
            }
            case OP_SEND: {
                rb_site site; uint32_t extra;
                if (a>=c->register_count || b>=c->register_count || d%sizeof(site) ||
                    d>=c->metadata_bytes) goto invalid;
                memcpy(&site,c->metadata+d,sizeof(site));
                extra=((site.flags & 2u)!=0)+((site.flags & RB_ARGS_KEYWORDS)!=0);
                if (site.selector>=c->constant_count || site.args>c->register_count ||
                    site.argc>c->register_count-site.args || site.argc<extra ||
                    ((site.flags & RB_ARGS_PACKED) && site.argc!=extra+1)) goto invalid;
                if (site.flags&RB_TEXT_CHAIN) {
                    if (site.argc!=1 || (site.flags&~(RB_ARGS_TEXT|RB_TEXT_CHAIN)) ||
                        !(site.flags&(RB_ARGS_TEXT|RB_TEXT_CONSUME)) ||
                        ((site.flags&RB_TEXT_PRODUCE) && a<c->local_count) ||
                        ((site.flags&RB_TEXT_CONSUME) && (b<c->local_count || b==site.args))) goto invalid;
                    site.flags&=~RB_TEXT_CHAIN;
                }
                if ((site.flags&RB_ARGS_TEXT) && (site.flags!=RB_ARGS_TEXT || !site.argc || site.argc>2 ||
                    site.args<c->local_count)) goto invalid;
                /* A local argument borrows the result slot or, for a
                 * local destination, the reserved leading nil temporary. */
                if (site.argc && site.args<c->local_count) {
                    if (site.argc!=1 || (site.flags&~1u)) goto invalid;
                    if (a<c->local_count && (b==c->local_count || c->local_count>=c->register_count ||
                        w[0]!=OP_CONST || w[1]!=c->local_count || w[2]>=c->constant_count ||
                        c->constants[w[2]]!=RB_NIL)) goto invalid;
                }
                break;
            }
            case OP_PATTERN: case OP_KEY_DEFAULT: case OP_DEFAULT:
                if (b<=pc || (op==OP_PATTERN ? a!=0 : a>=c->local_count) ||
                    (op==OP_DEFAULT ? d>=params.optional : d!=0) || !entry(c,b)) goto invalid;
                break;
            case OP_JUMP: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE:
                if (!entry(c,b) || d || (op==OP_JUMP ? a!=0 : a>=c->register_count)) goto invalid;
                break;
            case OP_LOOP_ENTER: case OP_LOOP_LEAVE:
                if (a>=c->handler_count || c->handlers[a].kind!=RB_H_LOOP || d || b>(uint32_t)(op==OP_LOOP_ENTER) ||
                    (op==OP_LOOP_ENTER ? pc+4!=c->handlers[a].start_pc : pc!=c->handlers[a].entry_pc)) goto invalid;
                break;
            case OP_LOOP_CONTROL:
                if (d==RB_X_REDO) {
                    if (redo==RB_NO_INDEX) redo=rb_code_redo_body(c);
                    if (b>pc || b!=redo || a) goto invalid;
                } else if (b>=c->handler_count || c->handlers[b].kind!=RB_H_LOOP ||
                    d<RB_X_LOOP_BREAK || d>RB_X_LOOP_REDO || (d==RB_X_LOOP_REDO ? a!=0 : a>=c->register_count) ||
                    pc<c->handlers[b].start_pc || pc>=c->handlers[b].entry_pc) goto invalid;
                break;
            case OP_OUTER_REDO: if (a|b|d) goto invalid; break;
            case OP_IVAR_GET: case OP_IVAR_SET:
                if (a>=c->register_count || b>=c->constant_count || !rb_ivar_name(s,c->constants[b]) ||
                    d>(uint32_t)(op==OP_IVAR_GET)) goto invalid;
                if ((simple_parameters || simple_kw) && (c->flags&C_METHOD) && op==OP_IVAR_SET && field_count<RB_INLINE_FIELDS) {
                    for (i=0;i<field_count && fields[i]!=c->constants[b];++i) {}
                    if (i==field_count) fields[field_count++]=c->constants[b];
                }
                break;
            case OP_CAUGHT:
                if (b>=c->handler_count || !(c->handlers[b].kind&RB_H_RESCUE) || a>=c->register_count || d) goto invalid;
                break;
            case OP_ENTER: case OP_LEAVE: case OP_END_ENSURE: case OP_RESCUE_ELSE: case OP_RESCUE_BODY: case OP_RERAISE: case OP_RETRY:
                if (a>=c->handler_count || c->handlers[a].kind==RB_H_LOOP ||
                    (op==OP_LEAVE ? b>=c->register_count || d>=c->register_count : (b|d)!=0)) goto invalid;
                if (op==OP_ENTER && pc!=c->handlers[a].start_pc) goto invalid;
                if (op==OP_END_ENSURE && !(c->handlers[a].kind&RB_H_ENSURE)) goto invalid;
                if ((op==OP_RESCUE_ELSE || op==OP_RESCUE_BODY || op==OP_RERAISE || op==OP_RETRY) && !(c->handlers[a].kind&RB_H_RESCUE)) goto invalid;
                break;
            default:
                if (op==OP_SUPER) has_super=1;
                if (a>=c->register_count) goto invalid;
                break;
            }
        }
        initial_ivar = (simple_parameters || simple_kw) && (c->flags&C_METHOD) && (field_count>0 || has_super);
        if (simple_parameters && (c->flags&C_METHOD))
            block_borrow=code_can_borrow_block(c,&params);
    }
    status=rb_code_pack(s,c);
    if (status==RB_OK) {
        c->linemap_offset=line;
        /* Adjacent metadata records get adjacent primary slots across code
         * objects. Unsigned wrap can only create a placement conflict. */
        c->site_base=s->next_site;
        s->next_site+=c->metadata_bytes/sizeof(rb_site);
        if (origin==RB_SEAL_SOURCE) c->h.flags |= RB_CODE_SEALED;
        if (simple_parameters || simple_kw) {
            /* Only ABC loads of untraced immediates into temporaries may
             * run during frame initialization. Derive this after packing,
             * including for images with a mixture of compact and WIDE slots. */
            uint32_t base_i = has_autosplit ? 1u : 0u;
            for (i=base_i;i<n/4 && i<32;++i) {
                uint32_t head=c->words[i],slot=(head>>8)&255u,k=head>>16;
                if ((head&255u)!=OP_CONST || slot<c->local_count || slot>=c->register_count ||
                    k>=c->constant_count || rb_is_heap(c->constants[k]) || rb_is_symbol(c->constants[k])) break;
            }
            /* A fresh frame already contains nil in every temporary. A
             * trailing SELF is filled only after choosing the receiver. */
            c->seed_start=(uint8_t)(base_i + (i>base_i && c->constants[c->words[base_i]>>16]==RB_NIL));
            c->seed_count=(uint8_t)i;
            c->seed_self=0;
            if (i && i<n/4 && (c->words[i]&~0xff00u)==OP_SELF) {
                uint32_t slot=c->words[i]>>8;
                if (slot>=c->local_count && slot<c->register_count) c->seed_self=(uint16_t)(slot+1);
            }
            c->seed_pc=(uint8_t)(((uint32_t)c->seed_count+(c->seed_self!=0))<<2);
            c->leaf_insns=0;
            if (simple_parameters) {
                c->simple_arity=(uint16_t)((c->flags&C_ARGMAP) ? (params.pre+params.optional) : (c->flags&0xffffu));
                c->h.flags |= RB_CODE_SIMPLE_PARAMETERS;
            } else {
                c->simple_arity=(uint16_t)(RB_SIMPLE_KW_FLAG | params.pre |
                    ((params.keyreq+params.key)<<4) | (params.keyreq<<8) |
                    ((params.keyrest!=RB_NO_INDEX)<<12));
            }
        }
        if (initial_ivar) {
            /* Reserve inline ivar storage for constructors, including methods
             * that evaluate sends or call super before setting subclass fields. */
            uint32_t total_fields = field_count;
            if (has_super) {
                total_fields = field_count + 4u;
                if (total_fields > RB_INLINE_FIELDS) total_fields = RB_INLINE_FIELDS;
            }
            c->instance_bytes=sizeof(rb_table);
            if (total_fields>RB_SHAPE_FIELDS)
                c->instance_bytes=(uint16_t)(sizeof(rb_inline_object)+
                    (total_fields-RB_SHAPE_FIELDS)*sizeof(rb_value));
            c->h.flags |= RB_CODE_INITIAL_IVAR;
        }
        if (block_borrow) c->h.flags |= RB_CODE_BLOCK_BORROW;
        if (origin==RB_SEAL_SOURCE && !(s->flags & RB_BOOT) && !c->orig_words && (c->flags & C_WORD_MASK)) {
            uint32_t nw=c->word_count>>2;
            uint32_t *copy=rb_mem(s,NULL,0,(size_t)nw*sizeof(*copy));
            if (!copy) return RB_OOM;
            memcpy(copy,c->words,(size_t)nw*sizeof(*copy));
            c->orig_words=copy;
        }
        if (origin==RB_SEAL_SOURCE && !(s->flags & RB_BOOT) && (simple_parameters || simple_kw) &&
            !c->init_regs && c->register_count && c->register_count<=256 && (c->flags & C_WORD_MASK)) {
            uint32_t padded=c->register_count+3u;
            rb_value *tpl=rb_mem(s,NULL,0,(size_t)padded*sizeof(*tpl));
            if (!tpl) return RB_OOM;
            for (i=0;i<padded;++i) tpl[i]=RB_NIL;
            for (i=c->seed_start;i<c->seed_count;++i) {
                uint32_t sw=c->words[i];
                tpl[(sw>>8)&255u]=c->constants[sw>>16];
            }
            c->init_regs=tpl;
        }
    }
    return status;
invalid:
    return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid bytecode control flow");
}

uint32_t rb_code_word(const rb_code *c,uint32_t i) {
    uint32_t w[4]; return rb_code_fetch(c,i&~3u,w) ? w[i&3u] : RB_NO_INDEX;
}
/* Count and emit with the same decision. The optional extent word keeps the
 * allocation self-describing without growing every code header. */
static uint32_t encode(const uint32_t w[4],uint32_t at,uint32_t *head,uint32_t *tail) {
    uint32_t op=w[0],a=w[1],b=w[2],d=w[3],h,n; unsigned k=rb_b_shift(op,d);
    if (!RB_CODE_FORCE_WIDE && !(b&((1u<<k)-1)) && !(op==OP_SEND && (d&15u))) {
        b>>=k; if (op==OP_SEND) d>>=4;
        if ((a|b|d)<=255) {h=op|a<<8|b<<16|d<<24; n=0;}
        else if (a<=255 && b<=UINT16_MAX && !d) {h=(op+RB_I_AD)|a<<8|b<<16; n=0;}
        else if ((a|b|d)<=UINT16_MAX) {
            unsigned third=rb_pair_third(op);
            if (!(third ? b : d)) {
                h=(op+RB_I_PAIR)|at<<8; n=1; if (tail) tail[at]=a|(third ? d : b)<<16;
            } else {
                h=RB_I_WIDE16|at<<8; n=2; if (tail) {tail[at]=op|a<<16; tail[at+1]=b|d<<16;}
            }
        } else goto full;
    } else {
full:   h=RB_I_WIDE32|at<<8; n=4; if (tail) memcpy(tail+at,w,4*sizeof(*w));
    }
    if (head) *head=h;
    return n;
}
/* Allocate and fill before exchanging owners. No state is published on denial. */
rb_status rb_code_pack(rb_state *s, rb_code *code) {
    uint32_t i,extra=0,at=0,slots=code->word_count/4,*packed,*tail=NULL,*old; size_t old_bytes;
    if (code->flags & C_WORD_MASK) return RB_OK;
    if (!slots || (code->word_count&3u) || !code->words) goto invalid;
    for (i=0;i<slots;++i) {
        if (code->words[4*i]>=OP_COUNT) goto invalid;
        extra+=encode(code->words+4*i,extra,NULL,NULL); if (extra>(1u<<24)) return RB_LIMIT;
    }
    packed=rb_mem(s,NULL,0,((size_t)slots+(extra!=0)+extra)*sizeof(*packed));
    if (!packed) return RB_OOM;
    if (extra) {packed[slots]=extra; tail=packed+slots+1;}
    for (i=0;i<slots;++i) at+=encode(code->words+4*i,at,packed+i,tail);
    old=code->words; old_bytes=rb_code_bytes(code); code->words=packed;
    code->flags=(code->flags&~C_SPARE_WORDS)|(extra ? C_WIDE : C_COMPACT);
    rb_mem(s,old,old_bytes,0);
    return RB_OK;
invalid:
    return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid instruction buffer");
}
