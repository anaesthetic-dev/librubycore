#include "rb_asm_offsets.h"
.text
.intel_syntax noprefix
/* unsigned slice(owner, frame, budget). No calls, polls or allocation. Return
 * retired instructions and publish the first unconsumed PC. For a sealed
 * directory the logical word PC is also the byte offset of its physical slot. */
.globl rb_win64_slice
.seh_proc rb_win64_slice
rb_win64_slice:
    push rbx
    .seh_pushreg rbx
    push rsi
    .seh_pushreg rsi
    push rdi
    .seh_pushreg rdi
#ifdef RB_WIN64_ADD
    push r12
    .seh_pushreg r12
    push r14
    .seh_pushreg r14
#endif
    .seh_endprologue
#ifdef RB_WIN64_ADD
    mov r12, rcx                        /* state, needed for guarded SEND */
    mov rcx, [r12 + RB_ASM_STATE_CURRENT]
#endif
    mov rdi, rdx                        /* frame */
    mov rsi, [rdi + RB_ASM_FRAME_CODE]  /* code */
    mov r10d, [rdi + RB_ASM_FRAME_PC]
    xor r11d, r11d                      /* retired */
    mov r9d, r8d                        /* budget */
    test r9d, r9d
    jz .Lexit
    mov eax, [rsi + RB_ASM_CODE_FLAGS]
    and eax, RB_ASM_COMPACT | RB_ASM_WIDE
    cmp eax, RB_ASM_COMPACT
    je .Ldir
    cmp eax, RB_ASM_WIDE
    jne .Lexit
.Ldir:
    mov rbx, [rsi + RB_ASM_CODE_WORDS]
    test rbx, rbx
    jz .Lexit
    mov eax, [rsi + RB_ASM_CODE_COUNT]
    or eax, r10d
    test al, 3
    jnz .Lexit
    mov r8, [rcx + RB_ASM_FIBER_VALUES]
    mov eax, [rdi + RB_ASM_FRAME_BASE]
    lea r8, [r8 + rax*8]                /* register window */
.Lfetch:
    cmp r10d, [rsi + RB_ASM_CODE_COUNT]
    jae .Lexit
    mov eax, [rbx + r10]
    movzx ecx, al                       /* opcode */
    movzx edx, ah                       /* A */
    shr eax, 16                         /* B or D */
    cmp ecx, RB_ASM_AD
    jb .Labc
    sub ecx, RB_ASM_AD                  /* WIDE and reserved tags still miss */
    cmp ecx, RB_ASM_GET
    je .Lget_ad                         /* implicit local zero, D = depth */
#ifdef RB_WIN64_ADD
    cmp ecx, RB_ASM_SEND
    je .Lsend_ad
#endif
    jmp .Ldecode
.Labc:
    cmp ecx, RB_ASM_GET
    je .Lget_abc                        /* B = depth, C = local */
#ifdef RB_WIN64_ADD
    cmp ecx, RB_ASM_SEND
    je .Lsend_abc
#endif
    cmp eax, 255                        /* selected ABC forms have C=0 */
    ja .Lexit
.Ldecode:
    cmp ecx, RB_ASM_CONST
    je .Lconst
    cmp ecx, RB_ASM_MOVE
    je .Lmove
    cmp ecx, RB_ASM_JUMP
    je .Ltarget
    cmp ecx, RB_ASM_BR_FALSE
    je .Ltarget
    cmp ecx, RB_ASM_BR_TRUE
    jne .Lexit
.Ltarget:
    shl eax, 2                          /* at most a 16-bit ordinal */
    cmp eax, [rsi + RB_ASM_CODE_COUNT]
    jae .Lexit
    cmp eax, r10d                       /* C owns backedge polling */
    jbe .Lexit
    cmp ecx, RB_ASM_JUMP
    je .Ltaken
    cmp edx, [rsi + RB_ASM_CODE_NLOCAL]
    jb .Lexit                           /* folded local may have a closed cell */
    cmp edx, [rdi + RB_ASM_FRAME_NSLOT]
    jae .Lexit
    mov rdx, [r8 + rdx*8]
    cmp rdx, RB_ASM_NIL
    je .Lfalse
    cmp rdx, RB_ASM_FALSE
    je .Lfalse
    cmp ecx, RB_ASM_BR_TRUE
    je .Ltaken
    jmp .Lnext
.Lfalse:
    cmp ecx, RB_ASM_BR_FALSE
    jne .Lnext
.Ltaken:
    mov r10d, eax
    jmp .Lretire
.Lconst:
    cmp eax, [rsi + RB_ASM_CODE_NCONST]
    jae .Lexit
    mov rcx, [rsi + RB_ASM_CODE_CONSTANTS]
    mov rax, [rcx + rax*8]
    jmp .Lvalue
.Lget_ad:
    test eax, eax
    jnz .Lexit
    jmp .Llocal
.Lget_abc:
    test al, al
    jnz .Lexit                          /* outer environments belong to C */
    shr eax, 8
.Llocal:
    cmp eax, [rsi + RB_ASM_CODE_NLOCAL]
    jae .Lexit
    test dword ptr [rdi + RB_ASM_FRAME_FLAGS], RB_ASM_LAZY_ENV
    jnz .Lmove                          /* borrowed outer, own slot is direct */
    mov rcx, [rdi + RB_ASM_FRAME_ENV]
    test rcx, rcx
    jz .Lmove
    mov rcx, [rcx + RB_ASM_ENV_CELLS]
    test rcx, rcx
    jz .Lmove
    cmp qword ptr [rcx + rax*8], 0
    jne .Lexit                          /* let C resolve open and closed cells */
.Lmove:
    cmp eax, [rdi + RB_ASM_FRAME_NSLOT]
    jae .Lexit
    mov rax, [r8 + rax*8]
.Lvalue:
    cmp edx, [rdi + RB_ASM_FRAME_NSLOT]
    jae .Lexit
    test al, 1                          /* Fixnum or a known singleton only */
    jnz .Lstore
    cmp rax, RB_ASM_NIL
    je .Lstore
    cmp rax, RB_ASM_FALSE
    je .Lstore
    cmp rax, RB_ASM_TRUE
    jne .Lexit                          /* C owns all potentially traced stores */
.Lstore:
    mov [r8 + rdx*8], rax
.Lnext:
    add r10d, 4
.Lretire:
    inc r11d
    cmp r11d, r9d
    jb .Lfetch
.Lexit:
    mov [rdi + RB_ASM_FRAME_PC], r10d
    mov eax, r11d
#ifdef RB_WIN64_ADD
    pop r14
    pop r12
#endif
    pop rdi
    pop rsi
    pop rbx
    ret
#ifdef RB_WIN64_ADD
#include "win64_add.inc"
#endif
.seh_endproc
