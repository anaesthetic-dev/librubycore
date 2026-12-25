#include "rb_internal.h"

static int decompose_shape(uint32_t count, uint32_t mapped, uint32_t post) {
    return count<=RB_PARAMETER_LIMIT && (mapped ? count>=2 && post<count : count && !post);
}
uint32_t rb_decompose_header(const rb_code *c) {
    uint32_t count=c->flags & 0xffffu, mapped=(c->flags & C_ARGMAP)!=0,i,post,body=4,op,split;
    if ((rb_code_flags(c) & ~(0xffffu|C_ARGMAP|C_SPARE_MASK))!=(C_DECOMPOSE|C_PROC|C_BLOCK) || !count ||
        count>c->local_count || c->local_count>=c->register_count || !c->words ||
        c->word_count<8 || (c->word_count&3u) || (c->flags & C_WORD_MASK)==C_WORD_MASK) return 0;
    op=rb_code_word(c,0); post=rb_code_word(c,3);
    if (!decompose_shape(count,mapped,post)) return 0;
    split=count-1-post;
    if (op==OP_DEFAULT) {
        split=rb_code_word(c,1); body=0;
        if (!mapped || post || split>=count) return 0;
    } else if (op!=OP_DECOMPOSE || rb_code_word(c,1)!=c->local_count || rb_code_word(c,2)!=mapped) return 0;
    if (mapped) {
        uint32_t previous=0;
        if (!c->metadata || c->argmap_offset>c->metadata_bytes ||
            count>(c->metadata_bytes-c->argmap_offset)/sizeof(rb_parameter)) return 0;
        for (i=0;i<count;++i) {
            rb_parameter p; memcpy(&p,c->metadata+c->argmap_offset+i*sizeof(p),sizeof(p));
            if (p.flags!=RB_META_PARAMETER) return 0;
            if (op==OP_DEFAULT && i>=split) {
                uint32_t pc=body; body=rb_code_word(c,pc+2);
                /* Locals declared in an earlier default can separate the formals. */
                if (p.kind!=RB_PARAM_OPTIONAL || p.default_pc!=pc || (i && p.local<=previous) || p.local>=c->local_count ||
                    rb_code_word(c,pc)!=OP_DEFAULT || rb_code_word(c,pc+1)!=p.local || rb_code_word(c,pc+3)!=i-split ||
                    (body&3u) || body<=pc || body-pc<12 || body>=c->word_count || rb_code_word(c,body-4)!=OP_SET ||
                    rb_code_word(c,body-3)>=c->register_count || rb_code_word(c,body-2) || rb_code_word(c,body-1)>=c->local_count) return 0;
            } else if (p.default_pc || p.local!=i || p.kind!=(unsigned)(i<split ? RB_PARAM_PRE : i==split ? RB_PARAM_REST : RB_PARAM_POST)) return 0;
            previous=p.local;
        }
    }
    if (op==OP_DEFAULT && rb_code_word(c,body)!=OP_CONST && rb_code_word(c,body)!=OP_ENTER) return 0;
    return body;
}
rb_parameter rb_parameter_at(rb_code *code, uint32_t index) {
    rb_parameter p={index,RB_PARAM_PRE,0,RB_META_PARAMETER};
    if (code->flags & C_ARGMAP) memcpy(&p,code->metadata+code->argmap_offset+index*sizeof(p),sizeof(p));
    return p;
}
rb_status rb_parameters_read(rb_state *s, rb_code *code, rb_parameters *out) {
    uint32_t count=code->flags & 0xffffu,i,previous=0;
    /* Packed words alone do not prove a signature was sealed. Keep full
     * duplicate checks, including sparse slots beyond the common range. */
    uint64_t seen[2]={0,0};
    RB_PROFILE(RB_PROF_PARAMETERS,(code->flags & C_ARGMAP)!=0);
    memset(out,0,sizeof(*out)); out->rest=out->block=out->keyrest=RB_NO_INDEX;
    if (code->flags & C_DECOMPOSE) {
        uint32_t body=rb_decompose_header(code); if (!body) goto invalid;
        if (body!=4) {out->optional=count-rb_code_word(code,1); count-=out->optional;}
        else if (code->flags & C_ARGMAP) {
            out->post=rb_code_word(code,3); count-=1+out->post; out->rest=count;
        }
        out->pre=count; return RB_OK;
    }
    if (!(code->flags & C_ARGMAP)) {
        if (count>code->local_count) goto invalid;
        out->pre=count; return RB_OK;
    }
    if ((code->flags & C_ARGMAP) && (code->argmap_offset>code->metadata_bytes ||
        count>(code->metadata_bytes-code->argmap_offset)/sizeof(rb_parameter))) goto invalid;
    for (i=0;i<count;++i) {
        rb_parameter p=rb_parameter_at(code,i);
        uint32_t j;
        if (p.flags!=RB_META_PARAMETER || p.default_pc || p.kind<previous ||
            (p.kind==RB_PARAM_NOKEY ? p.local!=RB_NO_INDEX : p.local>=code->local_count)) goto invalid;
        if (p.local==RB_NO_INDEX) {
            if (out->nokey) goto invalid;
        } else if (p.local<128) {
            uint64_t mask=UINT64_C(1)<<(p.local&63u);
            if (seen[p.local>>6]&mask) goto invalid;
            seen[p.local>>6]|=mask;
        } else {
            RB_PROFILE(RB_PROF_PARAMETER_PAIRS,i);
            for (j=0;j<i;++j) if (rb_parameter_at(code,j).local==p.local) goto invalid;
        }
        previous=p.kind;
        switch (p.kind) {
        case RB_PARAM_PRE: ++out->pre; break;
        case RB_PARAM_OPTIONAL: ++out->optional; break;
        case RB_PARAM_POST: ++out->post; break;
        case RB_PARAM_REST: if (out->rest!=RB_NO_INDEX) goto invalid; out->rest=p.local; break;
        case RB_PARAM_BLOCK: if (out->block!=RB_NO_INDEX) goto invalid; out->block=p.local; break;
        case RB_PARAM_KEYREQ: ++out->keyreq; break;
        case RB_PARAM_KEY: ++out->key; break;
        case RB_PARAM_KEYREST: if (out->keyrest!=RB_NO_INDEX) goto invalid; out->keyrest=p.local; break;
        case RB_PARAM_NOKEY: if (rb_accepts_keywords(out)) goto invalid; out->nokey=1; break;
        default: goto invalid;
        }
    }
    return RB_OK;
invalid: return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid parameter metadata");
}
uint32_t rb_keyword_count(rb_value keywords) {
    return rb_type(keywords,RB_T_HASH) ? rb_hash_live((const rb_hash *)rb_header_of(keywords)) : 0;
}
rb_status rb_keyword_bind(rb_state *s, uint32_t frame, const rb_parameters *params) {
    rb_frame *r=&s->current->frames[frame]; rb_code *code=r->code;
    const rb_hash *kw=rb_type(r->keywords,RB_T_HASH) ? (const rb_hash *)rb_header_of(r->keywords) : NULL;
    uint32_t i,found=0,live=kw ? rb_hash_live(kw) : 0; rb_value rest;
    if (!rb_accepts_keywords(params)) return RB_OK;
    if (params->nokey && live) return rb_fail(s,RB_CORE_ARGUMENT_ERROR,"no keywords accepted");
    for (i=0;i<(code->flags & 0xffffu);++i) {
        rb_parameter p=rb_parameter_at(code,i); rb_value v;
        if (p.kind!=RB_PARAM_KEYREQ && p.kind!=RB_PARAM_KEY) continue;
        v=rb_hash_symbol_get(kw,code->local_names[p.local]);
        if (v==RB_UNDEF && p.kind==RB_PARAM_KEYREQ) return rb_fail(s,RB_CORE_ARGUMENT_ERROR,"missing keyword");
        if (v!=RB_UNDEF) { rb_local_set(s,frame,p.local,v); ++found; }
    }
    if (params->keyrest==RB_NO_INDEX) {
        if (live!=found) return rb_fail(s,RB_CORE_ARGUMENT_ERROR,"unknown keyword");
        return RB_OK;
    }
    /* Ellipsis retains absence as private transport metadata. Ordinary **rest
     * always receives an independent Hash, including when none was supplied. */
    rest=(code->flags & C_FORWARD) && r->keywords==RB_UNDEF ? RB_UNDEF : rb_hash_copy(s,r->keywords);
    if (rest==RB_UNDEF && !((code->flags & C_FORWARD) && r->keywords==RB_UNDEF)) return RB_OOM;
    rb_local_set(s,frame,params->keyrest,rest);
    if (rb_type(rest,RB_T_HASH)) for (i=0;i<(code->flags & 0xffffu);++i) {
        rb_parameter p=rb_parameter_at(code,i);
        if (p.kind==RB_PARAM_KEYREQ || p.kind==RB_PARAM_KEY)
            rb_hash_symbol_delete((rb_hash *)rb_header_of(rest),code->local_names[p.local]);
    }
    return RB_OK;
}
static rb_value array_new(rb_state *s) {
    rb_array *a=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*a),RB_CORE_ARRAY);
    return a ? rb_heap_value(a) : RB_UNDEF;
}
static rb_status append(rb_state *s, rb_array *a, rb_value value, int splat) {
    rb_array *source=splat && rb_type(value,RB_T_ARRAY) ? (rb_array *)rb_header_of(value) : NULL;
    uint32_t count=source ? source->length : 1,need,i,cap=a->capacity;
    rb_value *items;
    if (count>UINT32_MAX-a->length) return RB_LIMIT;
    need=a->length+count;
    if (need>cap) {
        if (!cap) cap=4;
        while (cap<need) { if (cap>UINT32_MAX/2) return RB_LIMIT; cap*=2; }
        if (sizeof(*items)>SIZE_MAX/cap) return RB_LIMIT;
        items=rb_mem(s,a->items,(size_t)a->capacity*sizeof(*items),(size_t)cap*sizeof(*items));
        if (!items) return RB_OOM;
        a->items=items; a->capacity=cap;
    }
    for (i=0;i<count;++i) rb_gc_store(s,&a->h,&a->items[a->length++],source ? source->items[i] : value);
    return RB_OK;
}
/* No poll or user callback while building the fresh rest Array. Publish only
 * after the last successful append: a conversion hook can have closed or
 * replaced the provisional rest cell (and retained its former Array). */
static rb_status assign_rest(rb_state *s, uint32_t frame, uint32_t local, const rb_value *items,
                             uint32_t first, uint32_t end, uint32_t keyword_at) {
    rb_value rest=array_new(s); uint32_t i;
    if (rest==RB_UNDEF) return RB_OOM;
    for (i=first;i<end;++i) {
        rb_value item=i==keyword_at ? s->current->frames[frame].keywords : items[i];
        rb_status status=append(s,(rb_array *)rb_header_of(rest),item,0);
        if (status!=RB_OK) return status;
    }
    rb_local_set(s,frame,local,rest); return RB_OK;
}
/* Leading slots claim short inputs first. Fill the available post slots in declaration order. */
static uint32_t post_width(uint32_t argc, uint32_t pre, uint32_t declared) {
    uint32_t left=argc>pre ? argc-pre : 0;
    return left<declared ? left : declared;
}
static rb_status assign_positionals(rb_state *s,uint32_t frame,uint32_t args,uint32_t argc,
                                    const rb_parameters *params,rb_array *source,uint32_t original) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_code *code=r->code;
    rb_parameters p=*params; uint32_t pre,post,optional,tail,i,lead=0,opt=0,last=0;
    rb_status status;
    if ((code->flags & C_PROC) && !(r->flags & RB_F_LAMBDA) && p.rest==RB_NO_INDEX && argc>p.pre+p.optional+p.post)
        argc=p.pre+p.optional+p.post;
    r->argc=argc;
    pre=argc<p.pre ? argc : p.pre; post=post_width(argc,pre,p.post);
    optional=argc-pre-post<p.optional ? argc-pre-post : p.optional; tail=argc-post;
    for (i=0;i<(code->flags & 0xffffu);++i) {
        rb_parameter param=rb_parameter_at(code,i); rb_value v=RB_NIL; uint32_t at=argc;
        if (param.kind>=RB_PARAM_KEYREQ) continue;
        switch (param.kind) {
        case RB_PARAM_PRE: if (lead<pre) at=lead; ++lead; break;
        case RB_PARAM_OPTIONAL: if (opt<optional) at=pre+opt; ++opt; break;
        case RB_PARAM_POST: if (last<post) at=tail+last; ++last; break;
        case RB_PARAM_REST:
            status=assign_rest(s,frame,param.local,source ? source->items : f->values+args,
                pre+optional,tail,source ? RB_NO_INDEX : original);
            if (status!=RB_OK) return status;
            continue;
        default: break;
        }
        if (at<argc) v=source ? source->items[at] : at==original ? r->keywords : f->values[args+at];
        rb_local_set(s,frame,param.local,v);
    }
    return RB_OK;
}
rb_status rb_assign_arguments(rb_state *s,uint32_t frame,uint32_t args,uint32_t argc,const rb_parameters *p) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_code *code=r->code;
    uint32_t original=argc; rb_array *source=NULL; rb_status status;
    int autosplit=(code->flags & C_PROC) && code->word_count>=4 && rb_code_word(code,0)==OP_AUTOSPLIT;
    if (!rb_accepts_keywords(p) && rb_keyword_count(r->keywords)) ++argc;
    if ((code->flags & C_PROC) && !(r->flags & RB_F_LAMBDA) && argc==1 &&
        !(r->keywords!=RB_UNDEF && (autosplit || rb_accepts_keywords(p) || ((code->flags & C_DECOMPOSE) && (code->flags & C_ARGMAP)))) &&
        ((code->flags & C_DECOMPOSE) || p->pre+p->optional+p->post>1 || (p->rest!=RB_NO_INDEX && p->pre+p->post>0))) {
        rb_value one=original ? f->values[args] : r->keywords;
        if (rb_type(one,RB_T_ARRAY)) {source=(rb_array *)rb_header_of(one);argc=source->length;}
        else if (autosplit) {
            uint32_t a=rb_code_word(code,1);
            if (a<code->local_count || a>=r->nslot || r->nslot-a<2) return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid argument scratch");
            rb_root_store(s,&f->values[r->base+a],one); f->values[r->base+a+1]=RB_UNDEF;
        } else if (code->flags & C_DECOMPOSE) f->values[r->base+code->local_count]=RB_UNDEF;
    }
    status=assign_positionals(s,frame,args,argc,p,source,original);
    return status==RB_OK ? rb_keyword_bind(s,frame,p) : status;
}
void rb_block_parameter(rb_state *s, uint32_t frame, rb_value block) {
    rb_code *code=s->current->frames[frame].code; uint32_t count;
    if (!code || !(code->flags & C_ARGMAP)) return;
    count=code->flags & 0xffffu;
    if (count) {
        rb_parameter p=rb_parameter_at(code,count-1);
        if (p.kind==RB_PARAM_BLOCK) rb_local_set(s,frame,p.local,block);
    }
}
rb_status rb_argument_window(rb_state *s, uint32_t frame, rb_value value, uint32_t *base, uint32_t *argc) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_array *a;
    uint32_t start,i,need; rb_status status;
    if (!rb_type(value,RB_T_ARRAY)) return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid packed arguments");
    a=(rb_array *)rb_header_of(value); start=r->base+r->code->register_count;
    if (a->length>UINT32_MAX-start) return RB_LIMIT;
    need=start+a->length;
    status=rb_stack_reserve(s,need,f->frame_count,f->cont_count); if (status!=RB_OK) return status;
    r=&f->frames[frame];
    for (i=0;i<a->length;++i) rb_root_store(s,&f->values[start+i],a->items[i]);
    r->nslot=need-r->base; f->value_count=need; *base=start; *argc=a->length; return RB_OK;
}
static rb_step arg_fail(rb_state *s, rb_status status) {
    if (status==RB_LIMIT) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"argument resource limit exceeded");
    return rb_builtin_fail(s,status);
}
static rb_step convert(rb_state *s, rb_value value, uint32_t destination, int kind) {
    rb_fiber *f=s->current; rb_value name;
    if (((kind==1 || kind==2) && value==RB_NIL) || (kind==2 && value==RB_UNDEF) ||
        (kind==1 && rb_is_sblock(value)) || rb_type(value,kind==2 ? RB_T_HASH : kind==1 ? RB_T_PROC : RB_T_ARRAY)) {
        rb_root_store(s,&f->values[destination],value); return RB_STEP_DISPATCH;
    }
    if (kind!=1) {
        rb_step step=rb_private_request(s,value,RB_NIL,destination,0,destination);
        f->request.call_flags=kind==3 ? RB_CALL_TO_ARY : kind ? RB_CALL_TO_HASH : RB_CALL_TO_A; return step;
    }
    name=rb_intern(s,"to_proc",7);
    if (name==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
    if (!rb_lookup(rb_lookup_class(s,value),name))
        return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"block argument requires a Proc");
    return rb_private_request(s,value,name,destination,0,destination);
}
static rb_value parameter_value(rb_state *s, rb_env *e, uint32_t local) {
    rb_fiber *f=s->current; rb_upvalue *u=e->cells ? e->cells[local] : NULL; uint32_t owner;
    if (u) return u->state==RB_UV_CLOSED ? u->closed : u->owner->values[u->slot];
    for (owner=0;owner<f->frame_count;++owner)
        if (!(f->frames[owner].flags & RB_F_LAZY_ENV) && f->frames[owner].env==e) break;
    return owner==f->frame_count ? RB_UNDEF : f->values[f->frames[owner].base+local];
}
static rb_step keyword_merge(rb_state *s, uint32_t frame, uint32_t a, uint32_t b) {
    rb_fiber *f=s->current; uint32_t base=f->frames[frame].base;
    rb_value left=f->values[base+a],right=f->values[base+b],copy;
    if (right==RB_NIL || right==RB_UNDEF) {
        if (left==RB_UNDEF) rb_root_store(s,&f->values[base+a],right);
        return RB_STEP_DISPATCH;
    }
    if (!rb_type(right,RB_T_HASH)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"keyword argument requires a Hash");
    if (!rb_type(left,RB_T_HASH)) {
        copy=rb_hash_copy(s,right); if (copy==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        rb_root_store(s,&f->values[base+a],copy); return RB_STEP_DISPATCH;
    }
    rb_root_store(s,&f->request.receiver,right); f->request.selector = RB_NIL;
    f->request.block = RB_NIL; f->request.keywords = RB_UNDEF;
    f->request.args_base=base+a; f->request.argc=1; f->request.destination=base+a;
    f->request.call_flags=RB_CALL_HASH_MERGE; return RB_STEP_CALL;
}
static rb_step keyword_forward(rb_state *s, uint32_t frame, uint32_t a) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_env *e;
    uint32_t base=r->base+a,index,i; rb_parameters params; rb_status status; rb_value value;
    status=rb_method_environment(s,frame,&e); if (status!=RB_OK) return arg_fail(s,status);
    r=&f->frames[frame];
    if (!e) return rb_builtin_error(s,RB_CORE_NO_METHOD_ERROR,"super called outside of method");
    status=rb_parameters_read(s,e->code,&params); if (status!=RB_OK) return arg_fail(s,status);
    if (!rb_accepts_keywords(&params) || params.nokey) {
        f->values[base] = RB_UNDEF; return RB_STEP_DISPATCH;
    }
    if (f->values[base+1]==RB_NIL) {
        if (params.keyrest!=RB_NO_INDEX) {
            value=parameter_value(s,e,params.keyrest); rb_root_store(s,&f->values[base+2],value);
            f->values[base+1] = rb_fixnum(1); r->pc-=4;
            return convert(s,value,base+3,2);
        }
        f->values[base+1] = rb_fixnum(2);
    }
    index=(uint32_t)rb_fixnum_get(f->values[base+1]);
    if (index==1) {
        value=f->values[base+3];
        if (!rb_type(value,RB_T_HASH) && !(value==f->values[base+2] && (value==RB_NIL || value==RB_UNDEF)))
            return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"invalid argument conversion result");
        value=value==RB_UNDEF ? RB_UNDEF : rb_hash_copy(s,value);
        if (value==RB_UNDEF && f->values[base+3]!=RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
        rb_root_store(s,&f->values[base],value); index=2;
    }
    for (i=index-2;i<(e->code->flags & 0xffffu);++i) {
        rb_parameter p=rb_parameter_at(e->code,i);
        if (p.kind!=RB_PARAM_KEYREQ && p.kind!=RB_PARAM_KEY) continue;
        if (!rb_type(f->values[base],RB_T_HASH)) {
            value=rb_hash_new(s); if (value==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[base],value);
        }
        /* Named keywords in bare super are read by name; positional and rest
         * forwarding still read each individual argument slot. */
        value=parameter_value(s,e,rb_local_index(e->code,e->code->local_names[p.local],0));
        status=rb_hash_symbol_set(s,(rb_hash *)rb_header_of(f->values[base]),e->code->local_names[p.local],value);
        if (status!=RB_OK) return arg_fail(s,status);
        f->values[base+1] = rb_fixnum(i+3); r->pc-=4; return RB_STEP_DISPATCH;
    }
    for (i=1;i<6;++i) f->values[base+i] = RB_NIL;
    return RB_STEP_DISPATCH;
}
/* Scratch is the first temporary. For an optional header it is free until the
 * default expression starts. Only the first instruction can request conversion. */
static rb_step decompose(rb_state *s,uint32_t frame,uint32_t n,uint32_t rest,uint32_t posts) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; uint32_t slot=r->base+r->code->local_count,i;
    rb_value value=f->values[slot]; rb_array *ary;
    if (value==RB_UNDEF) {
        /* Fiber entry can already have discarded the original argument window. */
        rb_step step=rb_private_request(s,rb_local_get(s,frame,n ? 0 : 1),RB_NIL,slot,0,slot);
        f->request.call_flags=RB_CALL_TO_ARY; f->values[slot]=RB_NIL; r->pc=0; return step;
    }
    if (value==RB_NIL) return RB_STEP_DISPATCH; /* ordinary binding or declined conversion */
    if (!rb_type(value,RB_T_ARRAY)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"invalid argument conversion result");
    ary=(rb_array *)rb_header_of(value);
    if (rest) {
        uint32_t post=post_width(ary->length,n,posts),end=ary->length-post;
        rb_status status=assign_rest(s,frame,n,ary->items,n,end,RB_NO_INDEX);
        if (status!=RB_OK) return arg_fail(s,status);
        for (i=0;i<posts;++i) rb_local_set(s,frame,n+1+i,i<post ? ary->items[end+i] : RB_NIL);
    }
    r->argc=rest || ary->length<n ? ary->length : n;
    for (i=0;i<n;++i) rb_local_set(s,frame,rb_parameter_at(r->code,i).local,i<r->argc ? ary->items[i] : RB_NIL);
    f->values[slot]=RB_NIL; return RB_STEP_DISPATCH;
}
rb_step rb_argument_step(rb_state *s, uint32_t frame, unsigned op, uint32_t a, uint32_t b, uint32_t c) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; uint32_t base=r->base;
    rb_status status; rb_value value;
    if (a>=r->nslot) goto invalid;
    if (op==OP_AUTOSPLIT) {
        rb_parameters params; rb_array *ary;
        if (r->pc!=4 || a<r->code->local_count || r->nslot-a<2 || b || c) goto invalid;
        value=f->values[base+a+1];
        if (value==RB_UNDEF) {r->pc=0; f->values[base+a+1]=RB_NIL; return convert(s,f->values[base+a],base+a+1,3);}
        if (value==RB_NIL) return RB_STEP_DISPATCH;
        if (!rb_type(value,RB_T_ARRAY)) goto conversion;
        ary=(rb_array *)rb_header_of(value); status=rb_parameters_read(s,r->code,&params);
        if (status==RB_OK) status=assign_positionals(s,frame,0,ary->length,&params,ary,RB_NO_INDEX);
        return status==RB_OK ? RB_STEP_DISPATCH : arg_fail(s,status);
    }
    if (op==OP_PART) {
        rb_array *ary; uint32_t mode=c&3,pre=(c>>2)&255,posts=(c>>10)&255,index=c>>18,post,tail;
        if (mode>2 || b>=r->nslot || !rb_type(f->values[base+b],RB_T_ARRAY)) goto invalid;
        ary=(rb_array *)rb_header_of(f->values[base+b]); post=post_width(ary->length,pre,posts); tail=ary->length-post;
        if (mode==1) {
            value=array_new(s); if (value==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            for (index=pre;index<tail;++index) {status=append(s,(rb_array *)rb_header_of(value),ary->items[index],0);if (status!=RB_OK) return arg_fail(s,status);}
        } else if (mode==2) value=index<post ? ary->items[tail+index] : RB_NIL;
        else value=index<ary->length ? ary->items[index] : RB_NIL;
        rb_root_store(s,&f->values[base+a],value); return RB_STEP_DISPATCH;
    }
    if (op==OP_DECOMPOSE) {
        uint32_t n=r->code->flags & 0xffffu;
        if (!(r->code->flags & C_DECOMPOSE) || r->pc!=4 || a!=r->code->local_count ||
            b!=(unsigned)((r->code->flags & C_ARGMAP)!=0) || !decompose_shape(n,b,c)) goto invalid;
        return decompose(s,frame,b ? n-1-c : n,b,c);
    }
    if (op==OP_KEY_MERGE) {
        if (b>=r->nslot || c) goto invalid;
        return keyword_merge(s,frame,a,b);
    }
    if (op==OP_KEY_FORWARD) {
        if (b || c || r->nslot-a<6) goto invalid;
        return keyword_forward(s,frame,a);
    }
    if (op==OP_KEY_DEFAULT) {
        const rb_hash *kw=rb_type(r->keywords,RB_T_HASH) ? (const rb_hash *)rb_header_of(r->keywords) : NULL;
        if (a>=r->code->local_count || b>r->code->word_count || (b&3u) || c) goto invalid;
        if (rb_hash_symbol_get(kw,r->code->local_names[a])!=RB_UNDEF) r->pc=b;
        return RB_STEP_DISPATCH;
    }
    if (op==OP_DEFAULT) {
        rb_code *code=r->code; uint32_t required;
        if (a>=code->local_count || b>code->word_count || (b&3u)) goto invalid;
        if (code->flags & C_DECOMPOSE) {
            uint32_t n=code->flags & 0xffffu; rb_parameter param;
            /* Frame entry checked the entire immutable chain. Match this
             * ordinal to its own instruction, including after hook reentry. */
            required=rb_code_word(code,1);
            if (rb_code_word(code,0)!=OP_DEFAULT || required>=n || c>=n-required || code->local_count>=r->nslot) goto invalid;
            param=rb_parameter_at(code,required+c);
            if (param.local!=a || param.default_pc+4!=r->pc) goto invalid;
            if (!c) {
                rb_step step=decompose(s,frame,n,0,0); if (step!=RB_STEP_DISPATCH) return step;
            }
        } else {
            rb_parameters p; status=rb_parameters_read(s,code,&p); if (status!=RB_OK) return arg_fail(s,status);
            if (c>=p.optional) goto invalid;
            required=p.pre+p.post;
        }
        if (r->argc>required+c) r->pc=b;
        return RB_STEP_DISPATCH;
    }
    if (op==OP_FORWARD) {
        rb_env *e; uint32_t index,local; rb_parameter p;
        rb_step step;
        if (r->nslot-a<4 || !rb_type(f->values[base+a],RB_T_ARRAY) || !rb_is_fixnum(f->values[base+a+1])) goto invalid;
        status=rb_method_environment(s,frame,&e); if (status!=RB_OK) return arg_fail(s,status);
        r=&f->frames[frame];
        if (!e) return rb_builtin_error(s,RB_CORE_NO_METHOD_ERROR,"super called outside of method");
        index=(uint32_t)rb_fixnum_get(f->values[base+a+1]);
        if (index/2>=(e->code->flags & 0xffffu)) return RB_STEP_DISPATCH;
        p=rb_parameter_at(e->code,index/2); local=p.local;
        if (p.kind>=RB_PARAM_KEYREQ) return RB_STEP_DISPATCH;
        if (!(index&1u)) {
            value=parameter_value(s,e,local); if (value==RB_UNDEF) goto invalid;
            rb_root_store(s,&f->values[base+a+2],value);
            if (p.kind==RB_PARAM_REST) {
                f->values[base+a+1] = rb_fixnum(index+1); r->pc-=4;
                step=convert(s,value,base+a+3,0); return step;
            }
        } else {
            value=f->values[base+a+3];
            if (value!=RB_NIL && !rb_type(value,RB_T_ARRAY)) goto conversion;
            if (value==RB_NIL) value=f->values[base+a+2];
        }
        status=append(s,(rb_array *)rb_header_of(f->values[base+a]),value,p.kind==RB_PARAM_REST);
        if (status!=RB_OK) return arg_fail(s,status);
        rb_root_store(s,&f->values[base+a+1],rb_fixnum((index/2+1)*2)); r->pc-=4; return RB_STEP_DISPATCH;
    }
    if (b>=r->nslot || c>(op==OP_ARG_APPEND ? 2u : 3u)) goto invalid;
    value=(op==OP_ARG_CONVERT || op==OP_ARG_CHECK) && c==1 && b<r->code->local_count ?
        rb_local_get(s,frame,b) : f->values[base+b];
    if (op==OP_ARG_CONVERT) {
        if (c==1) {
            r->flags&=~RB_F_CONVERT_PROC;
            if (value!=RB_NIL && !rb_type(value,RB_T_PROC) && !rb_is_sblock(value)) r->flags|=RB_F_CONVERT_PROC;
        }
        return convert(s,value,base+a,(int)c);
    }
    if (op==OP_ARG_CHECK) {
        rb_value converted=f->values[base+a];
        if (c==2) { if (!rb_type(converted,RB_T_HASH) && !(converted==value && (value==RB_NIL || value==RB_UNDEF))) goto conversion; }
        else if (c==1) {
            unsigned called=r->flags & RB_F_CONVERT_PROC;
            r->flags&=~RB_F_CONVERT_PROC;
            if (!rb_type(converted,RB_T_PROC) && !rb_is_sblock(converted) && !(!called && converted==RB_NIL && value==RB_NIL)) goto conversion;
        }
        else {
            if (converted!=RB_NIL && !rb_type(converted,RB_T_ARRAY)) goto conversion;
            if (converted==RB_NIL) {
                converted=array_new(s); if (converted==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
                rb_root_store(s,&f->values[base+a],converted);
                status=append(s,(rb_array *)rb_header_of(converted),value,0); if (status!=RB_OK) return arg_fail(s,status);
            }
        }
        return RB_STEP_DISPATCH;
    }
    if (op!=OP_ARG_APPEND || !rb_type(f->values[base+a],RB_T_ARRAY)) goto invalid;
    if (c==RB_APPEND_NONEMPTY_HASH) {
        if (!rb_type(value,RB_T_HASH)) goto invalid;
        if (!rb_keyword_count(value)) return RB_STEP_DISPATCH;
    }
    status=append(s,(rb_array *)rb_header_of(f->values[base+a]),value,c==1);
    return status==RB_OK ? RB_STEP_DISPATCH : arg_fail(s,status);
conversion: return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"invalid argument conversion result");
invalid: return rb_builtin_error(s,RB_CORE_RUNTIME_ERROR,"invalid argument instruction");
}

rb_status rb_proc_arity(rb_state *s, rb_proc *proc, int64_t *out) {
    rb_parameters p; rb_status status=rb_parameters_read(s,proc->code,&p);
    if (status!=RB_OK) return status;
    *out=p.pre+p.post+(p.keyreq!=0);
    if (p.rest!=RB_NO_INDEX || ((proc->flags & RB_PROC_LAMBDA) &&
        (p.optional || (!p.keyreq && (p.key || p.keyrest!=RB_NO_INDEX))))) *out=-*out-1;
    return RB_OK;
}
rb_step rb_proc_step(rb_state *s, uint32_t frame, unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=&f->frames[frame]; rb_proc *p;
    rb_value value=r->self; rb_status status; int64_t arity;
    if (r->argc) return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"wrong number of arguments");
    if (id==B_LAMBDA || id==B_PROC_FROM_BLOCK) {
        value=r->block;
        if (!rb_type(value,RB_T_PROC)) return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"tried to create Proc object without a block");
        p=(rb_proc *)rb_header_of(value);
        if (id==B_LAMBDA && !(p->flags & RB_PROC_LAMBDA) && !(r->call_flags & RB_CALL_LITERAL))
            return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"the lambda method requires a literal block");
        if (id==B_LAMBDA) p->flags|=RB_PROC_LAMBDA;
    } else {
        if (!rb_type(value,RB_T_PROC)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"Proc required");
        p=(rb_proc *)rb_header_of(value);
        if (id==B_PROC_LAMBDA_P) value=p->flags & RB_PROC_LAMBDA ? RB_TRUE : RB_FALSE;
        else if (id==B_PROC_ARITY) {
            status=rb_proc_arity(s,p,&arity); if (status!=RB_OK) return arg_fail(s,status);
            value=rb_fixnum(arity);
        } else if (id==B_PROC_PARAMETERS) {
            rb_parameters params; uint32_t i,slot=r->base; rb_array *list;
            uint32_t keys=rb_keyword_count(r->keywords); int strict=(p->flags & RB_PROC_LAMBDA)!=0;
            if (keys) {
                rb_value key=rb_intern(s,"lambda",6),mode;
                if (key==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
                mode=rb_hash_symbol_get((const rb_hash *)rb_header_of(r->keywords),key);
                if (keys!=1 || mode==RB_UNDEF) return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"unknown keyword");
                if (mode!=RB_NIL) strict=rb_truthy(mode);
            }
            status=rb_parameters_read(s,p->code,&params); if (status!=RB_OK) return arg_fail(s,status);
            value=array_new(s); if (value==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
            rb_root_store(s,&f->values[slot],value); list=(rb_array *)rb_header_of(value);
            for (i=0;i<(p->code->flags & 0xffffu);++i) {
                rb_parameter param=rb_parameter_at(p->code,i); rb_value pair,symbol;
                const char *kind=param.kind==RB_PARAM_REST ? "rest" : param.kind==RB_PARAM_BLOCK ? "block" :
                    param.kind==RB_PARAM_KEYREQ ? "keyreq" : param.kind==RB_PARAM_KEY ? "key" :
                    param.kind==RB_PARAM_KEYREST ? "keyrest" : param.kind==RB_PARAM_NOKEY ? "nokey" :
                    param.kind==RB_PARAM_OPTIONAL || !strict ? "opt" : "req";
                pair=array_new(s); if (pair==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
                rb_root_store(s,&f->values[slot+1],pair);
                symbol=rb_intern(s,kind,strlen(kind)); if (symbol==RB_UNDEF) return rb_builtin_fail(s,RB_OOM);
                status=append(s,(rb_array *)rb_header_of(pair),symbol,0);
                if (status==RB_OK && param.kind!=RB_PARAM_NOKEY) status=append(s,(rb_array *)rb_header_of(pair),p->code->local_names[param.local],0);
                if (status==RB_OK) status=append(s,list,pair,0);
                if (status!=RB_OK) return arg_fail(s,status);
            }
        }
    }
    f->transfer.kind=RB_X_RETURN; f->transfer.target.fiber=f->identity; f->transfer.target.invocation=r->invocation;
    f->transfer.origin_pc=0; rb_root_store(s,&f->transfer.value,value); return RB_STEP_TRANSFER;
}
