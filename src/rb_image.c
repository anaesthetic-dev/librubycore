#include "rb_internal.h"

typedef struct image_reader {
    rb_state *s;
    rb_handle_scope roots;
    const unsigned char *bytes;
    size_t position, length;
    rb_status status;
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
    rb_code *c; rb_handle keep; uint32_t words,constants,locals,meta,i;
    if (depth==32 || r->status!=RB_OK) { r->status=RB_EXCEPTION; return NULL; }
    c=(rb_code *)rb_object_new(r->s,RB_T_CODE,sizeof(*c),RB_CORE_COUNT);
    if (!c) { r->status=RB_OOM; return NULL; }
    r->status=rb_handle_push(&r->roots,rb_heap_value(c),&keep);
    if (r->status!=RB_OK) return NULL;
    c->flags=image_number(r); locals=image_number(r); c->register_count=image_number(r);
    words=image_number(r); constants=image_number(r); meta=image_number(r); c->argmap_offset=image_number(r);
    if (r->status!=RB_OK || (c->flags & (C_WORD_MASK|C_SPARE_MASK)) || locals>128 || !c->register_count || c->register_count>4096 || locals>c->register_count ||
        !words || words>4096 || words%4 || constants>512 || meta>4096 || meta%16) { r->status=RB_EXCEPTION; return NULL; }
    /* Counts become visible to tracing/freeing only after their buffers exist. */
    c->words=rb_mem(r->s,NULL,0,(size_t)words*4);
    if (!c->words) { r->status=RB_OOM; return NULL; }
    c->word_count=words;
    for (i=0;i<words;++i) c->words[i]=image_number(r);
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
            if (!rb_is_symbol(value)) { if (r->status==RB_OK) r->status=RB_EXCEPTION; break; }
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
    if (r->status==RB_OK) r->status=rb_code_pack(r->s,c);
    return r->status==RB_OK ? c : NULL;
}
static rb_value image_value(image_reader *r, unsigned depth) {
    uint32_t tag=image_number(r),length; rb_value value; rb_code *code;
    if (r->status!=RB_OK) return RB_NIL;
    switch (tag) {
    case I_NIL: return RB_NIL;
    case I_FALSE: return RB_FALSE;
    case I_TRUE: return RB_TRUE;
    case I_SYMBOL:
        length=image_number(r);
        if (r->status!=RB_OK || length>r->length-r->position) break;
        value=rb_intern(r->s,(const char *)r->bytes+r->position,length); r->position+=length;
        if (value==RB_UNDEF) { r->status=RB_OOM; return RB_NIL; }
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
 * tree excludes runtime Bindings, handlers, arbitrary transport and raw shims.
 * Lexical ancestors are derived from tree structure, never image pointers.
 * Private adapters implement native library behavior: their hidden blocks
 * are not language catch sites for a caller's cross-code redo. */
static int image_verify(rb_state *s, rb_code *c, rb_code **ancestors, unsigned depth) {
    uint32_t i,kind=c->flags & (C_PROC|C_METHOD|C_CLASS),allowed=0xffffu|C_PROC|C_METHOD|C_CLASS|C_BLOCK|C_ARGMAP|C_WORD_MASK;
    rb_parameters params;
    if ((c->flags & ~allowed) || (c->flags & C_WORD_MASK)==C_WORD_MASK || (kind && kind!=C_PROC && kind!=C_METHOD && kind!=C_CLASS) ||
        ((c->flags & C_BLOCK) && kind!=C_PROC) || c->argmap_offset%16) return 0;
    if (kind!=C_PROC) depth=0;
    if (depth==32) return 0;
    ancestors[depth]=c;
    if (rb_parameters_read(s,c,&params)!=RB_OK) return 0;
    if (rb_accepts_keywords(&params) || params.block!=RB_NO_INDEX || params.post) return 0;
    for (i=0;i<c->word_count;i+=4) {
        uint32_t op=rb_code_word(c,i),a=rb_code_word(c,i+1),b=rb_code_word(c,i+2),d=rb_code_word(c,i+3); rb_site site;
        if (a>=c->register_count) return 0;
        switch (op) {
        case OP_CONST: if (b>=c->constant_count || d || rb_type(c->constants[b],RB_T_CODE)) return 0; break;
        case OP_MOVE: if (b>=c->register_count || d) return 0; break;
        case OP_SELF: case OP_FINISH: case OP_RETURN: if (b || d) return 0; break;
        case OP_GET: case OP_SET:
            if (b>depth || d>=ancestors[depth-b]->local_count) return 0;
            break;
        case OP_DEFAULT:
            if (a>=c->local_count || d>=params.optional) return 0;
            /* fall through */
        case OP_JUMP: case OP_BRANCH_FALSE: case OP_BRANCH_TRUE:
            if (b>=c->word_count || b%4 || (op!=OP_DEFAULT && d)) return 0;
            break;
        case OP_PROC:
            if (d || !image_constant(c,b,RB_T_CODE) ||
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
                if (site.flags!=(RB_META_CLASS|RB_CLASS_MODULE) || site.argc ||
                    !image_constant(c,site.selector,RB_T_NAME) || !image_constant(c,site.args,RB_T_CODE) ||
                    rb_code_flags((rb_code *)rb_header_of(c->constants[site.args]))!=C_CLASS) return 0;
            } else {
                static const unsigned counts[]={0,0,1,2,2,2,2};
                uint32_t extra=(site.flags & 2u)!=0;
                if (site.selector>=P_COUNT || (site.flags & ~(2u|RB_CALL_LITERAL))!=UINT32_C(0x04000000) ||
                    site.args>c->register_count || site.argc>c->register_count-site.args || site.argc<extra ||
                    (site.selector==P_SEND ? site.argc-extra<2 : site.argc!=counts[site.selector]) ||
                    (extra && site.selector!=P_SEND)) return 0;
            }
            break;
        default: return 0;
        }
    }
    if (rb_code_word(c,c->word_count-4)!=OP_FINISH) return 0;
    for (i=0;i<c->constant_count;++i) if (rb_type(c->constants[i],RB_T_CODE)) {
        rb_code *branch[32]; memcpy(branch,ancestors,(depth+1)*sizeof(*branch));
        if (!image_verify(s,(rb_code *)rb_header_of(c->constants[i]),branch,depth+1)) return 0;
    }
    return 1;
}
rb_status rb_image_load(rb_state *s, const unsigned char *bytes, size_t length, rb_code **out) {
    image_reader reader; rb_code *code=NULL,*ancestors[32]; uint32_t hash=UINT32_C(2166136261); size_t i;
    *out=NULL;
    if (!bytes || length<16 || length>RB_IMAGE_LIMIT || memcmp(bytes,"RBCP",4) ||
        image_u32(bytes+4)!=RB_IMAGE_VERSION || image_u32(bytes+8)!=length) goto invalid;
    for (i=16;i<length;++i) hash=(hash ^ bytes[i])*UINT32_C(16777619);
    if (hash!=image_u32(bytes+12)) goto invalid;
    memset(&reader,0,sizeof(reader)); reader.s=s; reader.bytes=bytes; reader.length=length; reader.position=16;
    reader.status=rb_scope_open(s,&reader.roots);
    if (reader.status!=RB_OK) return reader.status;
    code=image_code(&reader,0);
    if (reader.status==RB_OK && (reader.position!=length || rb_code_flags(code) || !image_verify(s,code,ancestors,0))) reader.status=RB_EXCEPTION;
    rb_scope_close(&reader.roots);
    if (reader.status==RB_OK) { *out=code; return RB_OK; }
    if (reader.status!=RB_EXCEPTION) return reader.status;
invalid:
    return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid prelude image");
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
