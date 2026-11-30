#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include "../../src/rb_internal.h"
#include "cookies.h"

#if !defined(_M_X64) && !defined(__x86_64__)
#error The native ABI probe requires a Windows x64 C compiler
#endif
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"win64-abi:%d: %s\n",__LINE__,#x); exit(1); } } while (0)
extern rb_value rb_win64_checked_call(rb_state *,uint32_t,uintptr_t *);
extern const unsigned char rb_win64_after_visit[],rb_win64_after_bridge[];
extern const unsigned char rb_win64_slice[];

typedef struct probe {
    rb_handle_scope *active;
    uintptr_t caller_sp;
    size_t live;
    unsigned moves,deny_resize,partial,use_asm,visits;
} probe;

static void *moving(void *ctx,void *old,size_t before,size_t after) {
    probe *p=ctx; void *next;
    if (!after) {p->live-=before; free(old); return NULL;}
    if (old && p->deny_resize && !--p->deny_resize) return NULL;
    next=malloc(after); CHECK(next);
    if (old) {memcpy(next,old,before<after ? before : after); memset(old,0xa5,before); free(old); ++p->moves;}
    p->live=p->live-before+after; return next;
}

static void unwind_one(CONTEXT *c) {
    DWORD64 image,frame; void *data;
    PRUNTIME_FUNCTION fn=RtlLookupFunctionEntry(c->Rip,&image,NULL);
    CHECK(fn);
    RtlVirtualUnwind(UNW_FLAG_NHANDLER,image,c->Rip,fn,c,&data,&frame,NULL);
}

/* The actual slice never calls out. Build its stack from the linked push-only
 * prologue, independently of the PE unwind codes, then let Windows restore
 * the caller. Entry RSP is 8 mod 16; body RSP must be 0 mod 16. */
static void slice_unwind(void) {
    DWORD64 image,stack[24],cookie=UINT64_C(0x51ce000000000000),ret=UINT64_C(0x12345678);
    DWORD64 *caller=(DWORD64 *)((uintptr_t)(stack+20)&~(uintptr_t)15),*sp=caller;
    const unsigned char *ip=rb_win64_slice,*end,*unwind; unsigned saved=0;
    CONTEXT c={0}; PRUNTIME_FUNCTION fn=RtlLookupFunctionEntry((DWORD64)(uintptr_t)ip,&image,NULL);
    CHECK(fn && image+fn->BeginAddress==(uintptr_t)ip);
    unwind=(const unsigned char *)(uintptr_t)(image+fn->UnwindData); end=ip+unwind[1]; /* SizeOfProlog */
    CHECK(end>ip && (uintptr_t)end<image+fn->EndAddress); *--sp=ret;
    while (ip<end) {
        unsigned reg=0;
        if (*ip==0x41) {reg=8; ++ip;} /* REX.B followed by PUSH r64 */
        CHECK(ip<end && *ip>=0x50 && *ip<=0x57); reg+=*ip++-0x50;
        CHECK(((UINT32_C(0xf0e8)>>reg)&1u) && !(saved&(1u<<reg)));
        saved|=1u<<reg; *--sp=cookie+reg;
    }
    CHECK(!((uintptr_t)sp&15u)); c.Rip=(DWORD64)(uintptr_t)end; c.Rsp=(DWORD64)(uintptr_t)sp;
    unwind_one(&c); CHECK(c.Rsp==(uintptr_t)caller && c.Rip==ret);
#define SAVED(field,n) CHECK(c.field==((saved&(1u<<(n))) ? cookie+(n) : 0))
    SAVED(Rbx,3); SAVED(Rbp,5); SAVED(Rsi,6); SAVED(Rdi,7);
    SAVED(R12,12); SAVED(R13,13); SAVED(R14,14); SAVED(R15,15);
#undef SAVED
}

/* Invoked both by the Assembly bridge and by the C reference in a separate
 * state. Growth can fail after moving just the values, before moving frames. */
static void reenter(rb_state *s,uint32_t frame,uint32_t pc) {
    static const char inner[]="begin; raise('abi'); rescue RuntimeError; 41; end";
    probe *p=s->allocator_context; rb_fiber *f=s->current; unsigned moves=p->moves;
    rb_handle got; rb_value v; rb_status st;
    CHECK(frame && frame<f->frame_count && pc && !(pc&3u) && pc==f->frames[frame].pc);
    CHECK(rb_local_get(s,frame,0)==rb_fixnum(17));
    p->deny_resize=p->partial ? 2 : 0;
    st=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    CHECK(st==(p->partial ? RB_OOM : RB_OK) && p->moves-moves==(p->partial ? 1u : 3u) && !p->deny_resize);
    rb_collect(s);
    CHECK(rb_eval(p->active,inner,sizeof(inner)-1,NULL,&got)==RB_OK);
    CHECK(rb_handle_get(p->active,got,&v)==RB_OK && v==rb_fixnum(41));
    CHECK(s->current==f && pc==f->frames[frame].pc);
    rb_local_set(s,frame,0,v); ++p->visits;
}

void rb_win64_visit(rb_state *s,uint32_t frame,uint32_t pc,uintptr_t home) {
    CONTEXT c; probe *p=s->allocator_context;
    CHECK(!(home&15u));
    RtlCaptureContext(&c);
    unwind_one(&c); /* OS unwinds the native C callback into the Assembly body. */
    CHECK(c.Rip==(uintptr_t)rb_win64_after_visit && c.Rsp==home);
    CHECK(c.Rbx==(uintptr_t)s && c.Rsi==frame);
    unwind_one(&c); /* Now consume the bridge's own PE unwind record. */
    CHECK(c.Rip==(uintptr_t)rb_win64_after_bridge && c.Rsp==p->caller_sp);
    CHECK(c.Rbx==RB_ABI_RBX && c.Rsi==RB_ABI_RSI);
    reenter(s,frame,pc);
}

static rb_status native_probe(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *ctx) {
    probe *p=ctx; rb_state *s=scope->state; rb_fiber *f=s->current; uint32_t frame; rb_value result;
    (void)self; (void)args; CHECK(!argc && f->frame_count>=3);
    frame=f->frames[f->frame_count-1].previous;
    CHECK(frame<f->frame_count && (f->frames[frame].flags&RB_F_BYTECODE));
    p->active=scope;
    if (p->use_asm) result=rb_win64_checked_call(s,frame,&p->caller_sp);
    else {
        reenter(s,frame,f->frames[frame].pc);
        result=f->values[f->frames[frame].base];
    }
    CHECK(result==rb_fixnum(41)); p->active=NULL;
    return rb_handle_push(scope,result,out);
}

int main(void) {
    static const char source[]="def abi_frame(anchor); abi_probe()+anchor-40; end; abi_frame(17)";
    unsigned arm;
    slice_unwind();
    for (arm=0;arm<2;++arm) {
        probe p={0}; rb_config config={moving,&p,16u*1024u*1024u}; rb_state *s;
        rb_handle_scope scope; rb_handle result; int64_t n;
        p.use_asm=arm;
        CHECK(rb_open(&config,&s)==RB_OK && rb_scope_open(s,&scope)==RB_OK);
        s->flags|=RB_STRESS; CHECK(rb_define_native(s,"abi_probe",native_probe,&p)==RB_OK);
        for (p.partial=0;p.partial<2;++p.partial) {
            CHECK(rb_eval(&scope,source,sizeof(source)-1,NULL,&result)==RB_OK);
            CHECK(rb_get_integer(&scope,result,&n)==RB_OK && n==42 && p.visits==1+p.partial);
        }
        CHECK(rb_scope_close(&scope)==RB_OK); rb_close(s); CHECK(!p.live);
    }
    puts("Windows x64 ABI: saved registers, home space, PE unwind, relocation, partial reserve and reentry passed");
    return 0;
}
