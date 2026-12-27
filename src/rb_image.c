#include "rb_internal.h"

typedef struct image_reader {
    rb_state *s;
    rb_handle_scope roots;
    const unsigned char *bytes;
    size_t position, length;
    rb_status status;
    const char *path; /* Non-NULL for an external .rbc unit. */
} image_reader;
static uint32_t image_u32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static uint32_t image_number(image_reader *r) {
    uint32_t value=0,shift;
    for (shift=0;shift<35;shift+=7) {
        unsigned byte;
        if (r->position==r->length) break;
        byte=r->bytes[r->position++];
        if (shift==28 && byte>15) break;
        value|=(uint32_t)(byte & 127u)<<shift;
        if (!(byte & 128u)) {
            if (shift && !byte) break;
            return value;
        }
    }
    r->status=RB_EXCEPTION; return 0;
}
static rb_value image_value(image_reader *r, unsigned depth);
static rb_code *image_code(image_reader *r, unsigned depth) {
    rb_code *c; rb_handle keep; uint32_t words,constants,locals,meta,i,handlers;
    if (depth==32 || r->status!=RB_OK) { r->status=RB_EXCEPTION; return NULL; }
    c=(rb_code *)rb_object_new(r->s,RB_T_CODE,sizeof(*c),RB_CORE_COUNT);
    if (!c) { r->status=RB_OOM; return NULL; }
    r->status=rb_handle_push(&r->roots,rb_heap_value(c),&keep);
    if (r->status!=RB_OK) return NULL;
    c->flags=image_number(r); locals=image_number(r); c->register_count=image_number(r);
    words=image_number(r); constants=image_number(r); meta=image_number(r); c->argmap_offset=image_number(r); handlers=image_number(r);
    if (r->status!=RB_OK || (c->flags & (C_WORD_MASK|C_SPARE_MASK)) || !c->register_count || locals>c->register_count ||
        !words || words%4 || meta%16 ||
        (r->path ? (locals>4096 || c->register_count>65536 || words>1048576 || constants>65536 ||
                    meta>4194304 || handlers>4096 || (c->flags&0xffffu)>RB_PARAMETER_LIMIT ||
                    words+locals+constants+meta/4+handlers*8>r->length-r->position)
                 : (locals>128 || c->register_count>4096 || words>4096 || constants>512 || meta>4096 || handlers>256))) { r->status=RB_EXCEPTION; return NULL; }
    /* Counts become visible to tracing/freeing only after their buffers exist. */
    c->words=rb_mem(r->s,NULL,0,(size_t)words*4);
    if (!c->words) { r->status=RB_OOM; return NULL; }
    c->word_count=words;
    for (i=0;i<words;++i) c->words[i]=image_number(r);
    if (handlers) {
        c->handlers=rb_mem(r->s,NULL,0,(size_t)handlers*sizeof(rb_handler));
        if (!c->handlers) {r->status=RB_OOM;return NULL;}
        c->handler_count=c->unwind_reserve=handlers;
        for (i=0;i<handlers;++i) {rb_handler *h=c->handlers+i;
            h->start_pc=image_number(r);h->end_pc=image_number(r);h->entry_pc=image_number(r);h->next=image_number(r);
            h->kind=image_number(r);h->transfer_mask=image_number(r);h->value_slot=image_number(r);h->resume_pc=image_number(r);}
    }
    if (meta) {
        c->metadata=rb_mem(r->s,NULL,0,meta);
        if (!c->metadata) { r->status=RB_OOM; return NULL; }
        c->metadata_bytes=meta;
        for (i=0;i<meta;i+=16) {
            rb_site site;
            site.selector=image_number(r); site.args=image_number(r);
            site.argc=image_number(r); site.flags=image_number(r);
            memcpy(c->metadata+i,&site,sizeof(site));
        }
    }
    if (locals) {
        c->local_names=rb_mem(r->s,NULL,0,(size_t)locals*sizeof(rb_value));
        if (!c->local_names) { r->status=RB_OOM; return NULL; }
        for (i=0;i<locals;++i) c->local_names[i]=RB_NIL;
        c->local_count=locals;
        for (i=0;i<locals && r->status==RB_OK;++i) {
            rb_value value=image_value(r,depth+1);
            if (!rb_is_symbol(value) && value!=RB_NIL) { if (r->status==RB_OK) r->status=RB_EXCEPTION; break; }
            rb_gc_store(r->s,&c->h,&c->local_names[i],value);
        }
    }
    if (constants) {
        c->constants=rb_mem(r->s,NULL,0,(size_t)constants*sizeof(rb_value));
        if (!c->constants) { r->status=RB_OOM; return NULL; }
        for (i=0;i<constants;++i) c->constants[i]=RB_NIL;
        c->constant_count=constants;
        for (i=0;i<constants && r->status==RB_OK;++i) {
            rb_value value=image_value(r,depth+1);
            rb_gc_store(r->s,&c->h,&c->constants[i],value);
            rb_gc_step(r->s,8);
        }
    }
    /* Preserve the original source basename, resolving relative imports
     * beside the deployed image even after moving an entire directory. */
    if (r->path && r->status==RB_OK) for (i=0;i<meta;i+=sizeof(rb_site)) {
        rb_site site; uint32_t file; rb_string *origin,*rebased; size_t dir=0,k;
        memcpy(&site,c->metadata+i,sizeof(site));
        if ((site.flags&~RB_LINE_FILE)!=RB_META_LINE) continue;
        file=site.flags&RB_LINE_FILE;
        if (!file || file>constants || !rb_type(c->constants[file-1],RB_T_STRING)) {
            r->status=RB_EXCEPTION; return NULL;
        }
        origin=(rb_string *)rb_header_of(c->constants[file-1]);
        if (!origin->length || memchr(origin->bytes,0,origin->length) ||
            memchr(origin->bytes,'/',origin->length) || memchr(origin->bytes,'\\',origin->length)) {
            r->status=RB_EXCEPTION; return NULL;
        }
        for (k=0;r->path[k];++k) if (r->path[k]=='/' || r->path[k]=='\\') dir=k+1;
        if (dir>UINT32_MAX-origin->length) { r->status=RB_LIMIT; return NULL; }
        rebased=rb_string_alloc(r->s,(uint32_t)dir+origin->length);
        if (!rebased) { r->status=RB_OOM; return NULL; }
        memcpy(rebased->bytes,r->path,dir);
        memcpy(rebased->bytes+dir,origin->bytes,origin->length);
        rebased->length=(uint32_t)dir+origin->length;
        rb_gc_store(r->s,&c->h,&c->constants[file-1],rb_heap_value(rebased));
        break;
    }
    if (r->status==RB_OK) r->status=rb_code_seal(r->s,c,RB_SEAL_SOURCE);
    return r->status==RB_OK ? c : NULL;
}
static rb_value image_value(image_reader *r, unsigned depth) {
    uint32_t tag=image_number(r),length; rb_value value; rb_code *code;
    if (r->status!=RB_OK) return RB_NIL;
    switch (tag) {
    case I_NIL: return RB_NIL;
    case I_FALSE: return RB_FALSE;
    case I_TRUE: return RB_TRUE;
    case I_STANDARD_ERROR: return r->s->core[RB_CORE_STANDARD_ERROR];
    case I_FLOAT: case I_INTEGER: {
        uint32_t sign=tag==I_INTEGER ? image_number(r) : 0,low=image_number(r),high=image_number(r);
        uint64_t bits=(uint64_t)high<<32|low;
        if (r->status!=RB_OK || sign>1 || (sign && !bits)) break;
        value=tag==I_FLOAT ? rb_float_new(r->s,bits) : rb_integer_literal(r->s,bits,(int)sign);
        if (value==RB_UNDEF) {r->status=RB_OOM;return RB_NIL;} return value;
    }
    case I_STRING: case I_FROZEN_STRING: case I_SYMBOL:
        length=image_number(r);
        if (r->status!=RB_OK || length>r->length-r->position) break;
        value=tag==I_SYMBOL ? rb_intern(r->s,(const char *)r->bytes+r->position,length) : rb_string_new(r->s,(const char *)r->bytes+r->position,length); r->position+=length;
        if (value==RB_UNDEF) { r->status=RB_OOM; return RB_NIL; }
        if (tag==I_FROZEN_STRING) rb_header_of(value)->flags|=RB_OBJ_FROZEN;
        return value;
    case I_CODE:
        code=image_code(r,depth); return code ? rb_heap_value(code) : RB_NIL;
    default: break;
    }
    r->status=RB_EXCEPTION; return RB_NIL;
}
static int image_constant(rb_code *c, uint32_t i, unsigned type) {
    return i<c->constant_count && (type==RB_T_NAME ? rb_is_symbol(c->constants[i]) : rb_type(c->constants[i],type));
}
/* Validate every executable operand before publishing any code. The admitted
 * tree excludes runtime Bindings, arbitrary transport and raw shims.
 * Lexical ancestors are derived from tree structure, never image pointers.
 * Private adapters implement native library behavior: their hidden blocks
 * are not language catch sites for a caller's cross-code redo. */
static int image_verify(rb_code *c, rb_code **ancestors, unsigned depth, int external) {
    uint32_t i,kind=c->flags & (C_PROC|C_METHOD|C_CLASS),allowed=0xffffu|C_PROC|C_METHOD|C_CLASS|C_BLOCK|C_ARGMAP|C_DECOMPOSE|C_WORD_MASK;
    if (external) {
        allowed|=C_FORWARD|C_FOR;
        if ((c->flags&C_FOR) && rb_code_flags(c)!=(C_PROC|C_BLOCK|C_FOR|1u)) return 0;
        if ((c->flags&C_FORWARD) && (kind!=C_METHOD || !(c->flags&C_ARGMAP))) return 0;
        /* Only user code participates in the outward search for a redo
         * target. Include block headers and loops enclosing nested units. */
        if (kind==C_PROC || kind==C_CLASS || c->handler_count) c->h.flags|=RB_CODE_REDO_CATCH;
    }
    if ((c->flags & ~allowed) || (c->flags & C_WORD_MASK)==C_WORD_MASK || (kind && kind!=C_PROC && kind!=C_METHOD && kind!=C_CLASS) ||
        ((c->flags & C_BLOCK) && kind!=C_PROC) || c->argmap_offset%16) return 0;
    if (kind!=C_PROC) depth=0;
    if (depth==32) return 0;
    ancestors[depth]=c;
    for (i=0;i<(c->flags & 0xffffu);++i) {
        rb_parameter p=rb_parameter_at(c,i);
        if ((p.kind==RB_PARAM_KEY || p.kind==RB_PARAM_KEYREQ) && !rb_is_symbol(c->local_names[p.local])) return 0;
    }
    for (i=0;i<c->word_count;i+=4) {
        uint32_t op=rb_code_word(c,i),a=rb_code_word(c,i+1),b=rb_code_word(c,i+2),d=rb_code_word(c,i+3); rb_site site;
        switch (op) {
        case OP_NAMED:
            if (!external || d>RB_CONSTANT_WRITE || !image_constant(c,b,RB_T_NAME)) return 0;
            break;
        case OP_BREAK: case OP_NEXT: case OP_OUTER_REDO:
            if (!external || b || d) return 0;
            break;
        case OP_CONSTANT_AT:
            if (!external || b>=c->register_count || !image_constant(c,d,RB_T_NAME)) return 0;
            break;
        case OP_ALIAS: case OP_UNDEF:
            if (!external || !image_constant(c,b,RB_T_NAME) || (op==OP_ALIAS && !image_constant(c,d,RB_T_NAME))) return 0;
            break;
        case OP_FORWARD: case OP_KEY_FORWARD:
            if (!external || b || d || c->register_count-a<(op==OP_FORWARD ? 4u : 6u)) return 0;
            break;
        case OP_DEF_EXT:
            if (!external || d || b%16 || b>=c->metadata_bytes) return 0;
            memcpy(&site,c->metadata+b,sizeof(site));
            if (site.flags!=RB_META_SINGLE_DEF || site.args>=c->register_count || !image_constant(c,site.selector,RB_T_NAME) ||
                !image_constant(c,site.argc,RB_T_CODE) ||
                (((rb_code *)rb_header_of(c->constants[site.argc]))->flags & (C_PROC|C_METHOD|C_CLASS))!=C_METHOD) return 0;
            break;
        case OP_SUPER: {
            uint32_t extra;
            if (!external || d || b%16 || b>=c->metadata_bytes) return 0;
            memcpy(&site,c->metadata+b,sizeof(site));
            extra=((site.flags&2u)!=0)+((site.flags&RB_ARGS_KEYWORDS)!=0);
            if ((site.flags&~(2u|RB_ARGS_PACKED|RB_ARGS_KEYWORDS|RB_CALL_LITERAL))!=RB_META_SUPER ||
                site.args>c->register_count || site.argc>c->register_count-site.args || site.argc<extra ||
                ((site.flags&RB_ARGS_PACKED) && site.argc!=1+extra)) return 0;
            break;
        }
        case OP_CONST: if (b>=c->constant_count || d || rb_type(c->constants[b],RB_T_CODE)) return 0; break;
        case OP_MOVE: if (b>=c->register_count || d) return 0; break;
        case OP_SELF: case OP_FINISH: case OP_RETURN: case OP_EXCEPTION: case OP_HASH: if (b || d) return 0; break;
        case OP_CONSTANT: if (d || !image_constant(c,b,RB_T_NAME)) return 0; break;
        case OP_IVAR_GET: case OP_IVAR_SET:
            if (d>(uint32_t)(op==OP_IVAR_GET) || !image_constant(c,b,RB_T_NAME)) return 0;
            break;
        case OP_ARRAY: case OP_TEXT_JOIN: if (b>c->register_count || d>c->register_count-b) return 0; break;
        case OP_RANGE: case OP_RANGE_COMPARE: if (b>=c->register_count || c->register_count-b<2 || d>(unsigned)(op==OP_RANGE)) return 0; break;
        case OP_CASE_NEXT: if (c->register_count-a<3 || b>=c->register_count || d) return 0; break;
        case OP_PROBE: if (c->register_count-a<2 || b>=c->register_count || d>RB_PROBE_SUPER) return 0; break;
        case OP_DECOMPOSE: if (i || !(c->flags & C_DECOMPOSE) || rb_decompose_header(c)!=4) return 0; break;
        case OP_AUTOSPLIT: if (i || kind!=C_PROC || !(c->flags & C_BLOCK) || a<c->local_count || c->register_count-a<2 || b || d) return 0; break;
        case OP_PART: if (b>=c->register_count || (d&3u)>2 || (d>>18)>RB_PARAMETER_LIMIT) return 0; break;
        case OP_STRINGIFY: case OP_INTERN_TEXT: if (b>=c->register_count || d>(unsigned)(op==OP_STRINGIFY)) return 0; break;
        /* Already checked by rb_code_seal; image admission is an allowlist. */
        case OP_ENTER: case OP_END_ENSURE: case OP_RESCUE_BODY: case OP_RESCUE_ELSE: case OP_RERAISE: case OP_RETRY:
        case OP_LEAVE: case OP_CAUGHT: case OP_LOOP_ENTER: case OP_LOOP_LEAVE: case OP_PATTERN:
        case OP_JUMP: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE: case OP_DEFAULT: case OP_KEY_DEFAULT: break;
        case OP_RESCUE_MATCH: if (b>=c->register_count || d>=c->register_count) return 0; break;
        case OP_LOOP_CONTROL: if (!external && d==RB_X_REDO) return 0; break; /* no block redo in v2 */
        case OP_KEY_INIT: if (!b || b>c->register_count-a || d) return 0; break;
        case OP_KEY_MERGE: case OP_ARG_APPEND: case OP_ARG_CONVERT: case OP_ARG_CHECK:
            if (b>=c->register_count || d>(op==OP_KEY_MERGE ? 0u : op==OP_ARG_APPEND ? 2u : 3u)) return 0;
            break;
        case OP_SEND: case OP_YIELD: {
            uint32_t offset=op==OP_SEND ? d : b,flags,extra;
            if ((op==OP_SEND ? b>=c->register_count : d!=0) || offset%16 || offset>c->metadata_bytes || sizeof(site)>c->metadata_bytes-offset) return 0;
            memcpy(&site,c->metadata+offset,sizeof(site)); flags=site.flags;
            if (op==OP_YIELD) {if (!(flags & RB_META_YIELD) || site.selector) return 0; flags^=RB_META_YIELD;}
            /* v2 has no proof that the leading nil temporary is dead. */
            else if (!image_constant(c,site.selector,RB_T_NAME) ||
                     (site.argc && site.args<c->local_count && a<c->local_count)) return 0;
            extra=(unsigned)((flags & 2u)!=0)+(unsigned)((flags & RB_ARGS_KEYWORDS)!=0);
            if ((external && (flags&RB_CALL_LITERAL) && !(flags&2u)) ||
                (flags & ~(3u|RB_CALL_LITERAL|RB_ARGS_PACKED|RB_ARGS_KEYWORDS|RB_CALL_HASH_STORE)) || site.args>c->register_count ||
                site.argc>c->register_count-site.args || site.argc<extra || ((flags & RB_ARGS_PACKED) && site.argc!=1+extra) ||
                ((flags & RB_CALL_HASH_STORE) && (flags!=RB_CALL_HASH_STORE || site.argc!=2))) return 0;
            break;
        }
        case OP_GET: case OP_SET:
            if (b>depth || d>=ancestors[depth-b]->local_count) return 0;
            break;
        case OP_PROC:
            if ((d & ~RB_PROC_LAMBDA) || !image_constant(c,b,RB_T_CODE) ||
                (((rb_code *)rb_header_of(c->constants[b]))->flags & (C_PROC|C_METHOD|C_CLASS))!=C_PROC) return 0;
            break;
        case OP_DEF:
            if (!image_constant(c,b,RB_T_NAME) || !image_constant(c,d,RB_T_CODE) ||
                (((rb_code *)rb_header_of(c->constants[d]))->flags & (C_PROC|C_METHOD|C_CLASS))!=C_METHOD) return 0;
            break;
        case OP_CLASS_EXT: case OP_PRIMITIVE:
            if (d || b%16 || b>c->metadata_bytes || sizeof(site)>c->metadata_bytes-b) return 0;
            memcpy(&site,c->metadata+b,sizeof(site));
            if (op==OP_CLASS_EXT) {
                unsigned mode=site.flags & ~RB_META_CLASS;
                if (!(site.flags&RB_META_CLASS) ||
                    (mode && mode!=RB_CLASS_MODULE && !(external && (mode==RB_CLASS_SUPER || mode==RB_CLASS_SINGLETON))) ||
                    ((mode==RB_CLASS_SUPER || mode==RB_CLASS_SINGLETON) ? site.argc>=c->register_count : site.argc!=0) ||
                    (mode!=RB_CLASS_SINGLETON && !image_constant(c,site.selector,RB_T_NAME)) || !image_constant(c,site.args,RB_T_CODE) ||
                    rb_code_flags((rb_code *)rb_header_of(c->constants[site.args]))!=C_CLASS) return 0;
            } else {
                if (external) return 0;
                static const unsigned counts[]={0,0,1,2,2,2,2,2,0,2,1,0,2,1,1,1,1,1,1,3,1};
                _Static_assert(sizeof(counts)/sizeof(*counts)==P_COUNT,"prelude primitive arities");
                uint32_t extra=(site.flags & 2u)!=0;
                if (site.selector>=P_COUNT || (site.flags & ~(2u|RB_CALL_LITERAL))!=UINT32_C(0x04000000) ||
                    site.args>c->register_count || site.argc>c->register_count-site.args || site.argc<extra ||
                    (!extra && (site.flags & RB_CALL_LITERAL)) ||
                    ((site.selector==P_REGISTER_COMPARE || site.selector==P_REGISTER_RANGE_SIZE ||
                      site.selector==P_REGISTER_RANGE_EACH) && kind!=C_CLASS) ||
                    (site.selector==P_SEND ? site.argc-extra<2 : site.argc-extra!=counts[site.selector]) ||
                    (site.selector!=P_SEND && extra!=(unsigned)(site.selector==P_HASH_PAIRS))) return 0;
            }
            break;
        default: return 0;
        }
    }
    for (i=0;i<c->constant_count;++i) if (rb_type(c->constants[i],RB_T_CODE)) {
        rb_code *branch[32]; memcpy(branch,ancestors,(depth+1)*sizeof(*branch));
        if (!image_verify((rb_code *)rb_header_of(c->constants[i]),branch,depth+1,external)) return 0;
    }
    return 1;
}
/* The loader alone constructs OP_UNIT. Each top-level file gets a fresh local
 * frame; no definition runs until every unit has passed verification. */
static rb_code *image_units(image_reader *r) {
    uint32_t n=image_number(r),i; rb_code *root; rb_handle keep;
    if (!n || n>32 || r->status!=RB_OK) {r->status=RB_EXCEPTION;return NULL;}
    root=(rb_code *)rb_object_new(r->s,RB_T_CODE,sizeof(*root),RB_CORE_COUNT);
    if (!root) {r->status=RB_OOM;return NULL;}
    r->status=rb_handle_push(&r->roots,rb_heap_value(root),&keep); if (r->status!=RB_OK) return NULL;
    root->constants=rb_mem(r->s,NULL,0,(size_t)n*sizeof(rb_value)); if (!root->constants) {r->status=RB_OOM;return NULL;}
    for(i=0;i<n;++i) root->constants[i]=RB_NIL;
    root->constant_count=n; root->register_count=1;
    root->words=rb_mem(r->s,NULL,0,((size_t)n+1)*4*sizeof(uint32_t)); if (!root->words) {r->status=RB_OOM;return NULL;}
    root->word_count=(n+1)*4; memset(root->words,0,(size_t)root->word_count*sizeof(uint32_t));
    for(i=0;i<n;++i) {
        rb_code *ancestors[32],*unit=image_code(r,0); if (r->status!=RB_OK) return NULL;
        if (rb_code_flags(unit) || !image_verify(unit,ancestors,0,0)) {r->status=RB_EXCEPTION;return NULL;}
        rb_gc_store(r->s,&root->h,&root->constants[i],rb_heap_value(unit)); root->words[4*i]=OP_UNIT;root->words[4*i+2]=i;
    }
    root->words[n*4]=OP_FINISH; r->status=rb_code_seal(r->s,root,RB_SEAL_UNITS); return root;
}
rb_status rb_image_load(rb_state *s, const unsigned char *bytes, size_t length, rb_code **out) {
    image_reader reader; rb_code *code=NULL; uint32_t hash=UINT32_C(2166136261); size_t i;
    *out=NULL;
    if (!bytes || length<16 || length>RB_IMAGE_LIMIT || memcmp(bytes,"RBCP",4) ||
        image_u32(bytes+4)!=RB_IMAGE_VERSION || image_u32(bytes+8)!=length) goto invalid;
    for (i=16;i<length;++i) hash=(hash ^ bytes[i])*UINT32_C(16777619);
    if (hash!=image_u32(bytes+12)) goto invalid;
    memset(&reader,0,sizeof(reader)); reader.s=s; reader.bytes=bytes; reader.length=length; reader.position=16;
    reader.status=rb_scope_open(s,&reader.roots);
    if (reader.status!=RB_OK) return reader.status;
    code=image_units(&reader);
    if (reader.status==RB_OK && reader.position!=length) reader.status=RB_EXCEPTION;
    rb_scope_close(&reader.roots);
    if (reader.status==RB_OK) { *out=code; return RB_OK; }
    if (reader.status!=RB_EXCEPTION) return reader.status;
invalid:
    return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid prelude image");
}
/* External images contain exactly one compilation unit. Never fall through
 * to the private RBCP decoder, even for an otherwise valid prelude image. */
rb_status rb_rbc_load(rb_state *s,const unsigned char *bytes,size_t length,const char *path,rb_code **out) {
    rb_code *unit,*ancestors[32]; image_reader r={0}; uint32_t hash=UINT32_C(2166136261); size_t i;
    *out=NULL;
    if (!path || !bytes || length<16 || length>RB_RBC_LIMIT || memcmp(bytes,"RBC\0",4) ||
        image_u32(bytes+4)!=RB_RBC_VERSION || image_u32(bytes+8)!=length) goto invalid;
    for (i=16;i<length;++i) hash=(hash^bytes[i])*UINT32_C(16777619);
    if (hash!=image_u32(bytes+12)) goto invalid;
    r.s=s; r.bytes=bytes; r.length=length; r.position=16; r.path=path;
    r.status=rb_scope_open(s,&r.roots);
    if (r.status!=RB_OK) return r.status;
    unit=image_code(&r,0);
    if (r.status==RB_OK && (r.position!=length || rb_code_flags(unit) || !image_verify(unit,ancestors,0,1)))
        r.status=RB_EXCEPTION;
    rb_scope_close(&r.roots);
    if (r.status==RB_OK) { *out=unit; return RB_OK; }
    if (r.status!=RB_EXCEPTION) return r.status;
invalid:
    return rb_fail(s,RB_CORE_LOAD_ERROR,"invalid or incompatible .rbc file");
}
#ifndef RB_NO_PRELUDE
rb_status rb_prelude_init(rb_state *s) {
    rb_handle_scope roots; rb_handle keep; rb_code *code; rb_value result;
    rb_target home={0,0}; rb_fiber *f=s->current; rb_status status=rb_scope_open(s,&roots);
    if (status!=RB_OK) return status;
    status=rb_image_load(s,rb_prelude_image,rb_prelude_image_size,&code);
    if (status==RB_OK) status=rb_handle_push(&roots,rb_heap_value(code),&keep);
    if (status==RB_OK) status=rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,RB_NO_INDEX);
    if (status==RB_OK) { f->frames[0].flags|=RB_F_API_BOUNDARY; status=rb_run(s,0,&result); }
    rb_scope_close(&roots);
    if (status!=RB_OK) return status;
    assert(!f->frame_count && !f->cont_count && !f->open_upvalues);
    rb_request_clear(s); f->value_count=0;
    /* These vectors served installation only; no published state has used them. */
    rb_mem(s,f->values,(size_t)f->value_capacity*sizeof(*f->values),0); f->values=NULL; f->value_capacity=0;
    rb_mem(s,f->frames,(size_t)f->frame_capacity*sizeof(*f->frames),0); f->frames=NULL; f->frame_capacity=0;
    rb_mem(s,f->continuations,(size_t)f->cont_capacity*sizeof(*f->continuations),0); f->continuations=NULL; f->cont_capacity=0;
    rb_collect(s); rb_collect(s);
    return RB_OK;
}
#endif
