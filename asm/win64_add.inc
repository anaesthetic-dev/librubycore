/* Only reached inside an already productive run; C owns every entry SEND.
 * This is a read-only attempt until the final commit. Neither an overflow
 * nor an obsolete weak entry can disturb the operands or invocation serial. */
.Lsend_abc:
    mov ecx, eax
    shr ecx, 8
    shl ecx, 4                          /* compact C is a metadata ordinal */
    movzx eax, al
    jmp .Lsend
.Lsend_ad:
    xor ecx, ecx                        /* full D is receiver, site zero */
.Lsend:
    /* A folded SEND can read or write a local. A Binding can close it. */
    test dword ptr [rdi + RB_ASM_FRAME_FLAGS], RB_ASM_LAZY_ENV
    jnz .Lsend_direct
    mov r14, [rdi + RB_ASM_FRAME_ENV]
    test r14, r14
    jz .Lsend_direct
    cmp qword ptr [r14 + RB_ASM_ENV_CELLS], 0
    jne .Lexit
.Lsend_direct:
    cmp dword ptr [r12 + RB_ASM_STATE_PHASE], RB_ASM_SWEEP
    je .Lexit
    cmp edx, [rdi + RB_ASM_FRAME_NSLOT]
    jae .Lexit
    cmp eax, [rdi + RB_ASM_FRAME_NSLOT]
    jae .Lexit
    mov rax, [r8 + rax*8]
    test al, 1
    jz .Lexit

    /* Match guarded_send's primary way. C probes the pair on a miss.
     * Reload the directory on commit and keep the PC unchanged on exit. */
    mov ebx, ecx
    shr ebx, 4                          /* rb_site ordinal */
    add ebx, [rsi + RB_ASM_CODE_SITE_BASE]
    and ebx, RB_ASM_CACHE_MASK
    imul rbx, rbx, RB_ASM_CACHE_SIZE
    lea rbx, [r12 + rbx + RB_ASM_STATE_CACHE]
    mov r14, [r12 + RB_ASM_STATE_EPOCH]
    cmp [rbx + RB_ASM_CACHE_EPOCH], r14
    jne .Lexit
    cmp [rbx + RB_ASM_CACHE_CODE], rsi
    jne .Lexit
    cmp [rbx + RB_ASM_CACHE_PC], r10d
    jne .Lexit
    mov r14, [rdi + RB_ASM_FRAME_CREF]
    cmp [rbx + RB_ASM_CACHE_CREF], r14
    jne .Lexit
    mov r14, [r12 + RB_ASM_STATE_INTEGER]
    cmp [rbx + RB_ASM_CACHE_CLASS], r14
    jne .Lexit
    mov r14, [rbx + RB_ASM_CACHE_BODY]
    test r14, r14
    jz .Lexit
    cmp dword ptr [r14 + RB_ASM_METHOD_BUILTIN], RB_ASM_ADD
    jne .Lexit
    cmp qword ptr [r14 + RB_ASM_METHOD_CODE], 0
    jne .Lexit
    mov r14, [rbx + RB_ASM_CACHE_ENTRY]
    cmp dword ptr [r14 + RB_ASM_METHOD_VISIBILITY], 0
    jne .Lexit

    lea r14d, [rcx + RB_ASM_SITE_SIZE]  /* offset is at most 255 * 16 */
    cmp r14d, [rsi + RB_ASM_CODE_META_BYTES]
    ja .Lexit
    add rcx, [rsi + RB_ASM_CODE_META]
    cmp dword ptr [rcx + RB_ASM_SITE_ARGC], 1
    jne .Lexit
    mov r14d, [rcx + RB_ASM_SITE_FLAGS]
    cmp r14d, 1                         /* plain explicit or implicit receiver */
    ja .Lexit
    bts r14d, RB_ASM_CACHE_FLAG_BIT
    cmp [rbx + RB_ASM_CACHE_FLAGS], r14d
    jne .Lexit
    mov r14d, [rcx + RB_ASM_SITE_ARGS]
    cmp r14d, [rdi + RB_ASM_FRAME_NSLOT]
    jae .Lexit
    mov r14, [r8 + r14*8]
    test r14b, 1
    jz .Lexit
    dec rax                             /* 2*x + (2*y+1) fits iff x+y fits */
    add rax, r14
    jo .Lexit
    mov ecx, [rcx + RB_ASM_SITE_SELECTOR]
    cmp ecx, [rsi + RB_ASM_CODE_NCONST]
    jae .Lexit
    mov r14, [rsi + RB_ASM_CODE_CONSTANTS]
    mov rcx, [r14 + rcx*8]
    cmp [rbx + RB_ASM_CACHE_SELECTOR], rcx
    jne .Lexit
    cmp qword ptr [r12 + RB_ASM_STATE_SERIAL], -1
    je .Lexit

    /* Same commit as guarded_send: one serial, rb_request_clear, and only
     * an immediate destination store. No poll can see a partial commit. */
    inc qword ptr [r12 + RB_ASM_STATE_SERIAL]
    mov rcx, [r12 + RB_ASM_STATE_CURRENT]
    mov qword ptr [rcx + RB_ASM_REQ_RECV], RB_ASM_NIL
    mov qword ptr [rcx + RB_ASM_REQ_SEL], RB_ASM_NIL
    mov qword ptr [rcx + RB_ASM_REQ_BLOCK], RB_ASM_NIL
    mov qword ptr [rcx + RB_ASM_REQ_KEYS], RB_ASM_UNDEF
    mov dword ptr [rcx + RB_ASM_REQ_ARGC], 0
    mov qword ptr [rcx + RB_ASM_REQ_ORIGIN], 0
    mov rbx, [rsi + RB_ASM_CODE_WORDS]
    jmp .Lstore
