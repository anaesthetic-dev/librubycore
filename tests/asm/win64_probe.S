#include "rb_asm_offsets.h"
#include "cookies.h"

.text
.intel_syntax noprefix
/* Called on a live Ruby frame: pass its published PC to C, then read local 0
 * after C has moved the stacks. Only state and the frame index span the call. */
.seh_proc rb_win64_bridge
rb_win64_bridge:
    push rbx
    .seh_pushreg rbx
    push rsi
    .seh_pushreg rsi
    sub rsp, 40
    .seh_stackalloc 40
    .seh_endprologue
    mov rbx, rcx
    mov esi, edx
    mov rax, [rbx + RB_ASM_STATE_CURRENT]
    imul r10, rsi, RB_ASM_FRAME_SIZE
    add r10, [rax + RB_ASM_FIBER_FRAMES]
    mov r8d, [r10 + RB_ASM_FRAME_PC]
    call .Lhome
.globl rb_win64_after_visit
rb_win64_after_visit:
    mov rax, [rbx + RB_ASM_STATE_CURRENT]
    imul r10, rsi, RB_ASM_FRAME_SIZE
    add r10, [rax + RB_ASM_FIBER_FRAMES]
    mov r10d, [r10 + RB_ASM_FRAME_BASE]
    mov rax, [rax + RB_ASM_FIBER_VALUES]
    mov rax, [rax + r10*8]
    add rsp, 40
    pop rsi
    pop rbx
    ret
.seh_endproc

/* Use all four home slots at callee entry, then tail-call the C observer on
 * the same return address. It checks alignment and unwinds the live bridge. */
.Lhome:
    lea r9, [rsp+8]
    mov [rsp+8], rcx
    mov [rsp+16], rdx
    mov [rsp+24], r8
    mov [rsp+32], r9
    jmp rb_win64_visit

.globl rb_win64_checked_call
.seh_proc rb_win64_checked_call
rb_win64_checked_call:
    push rbx
    .seh_pushreg rbx
    push rsi
    .seh_pushreg rsi
    sub rsp, 40
    .seh_stackalloc 40
    .seh_endprologue
    mov [r8], rsp
    mov rbx, RB_ABI_RBX
    mov rsi, RB_ABI_RSI
    call rb_win64_bridge
.globl rb_win64_after_bridge
rb_win64_after_bridge:
    mov r10, RB_ABI_RBX
    cmp r10, rbx
    jne .Lbad
    mov r10, RB_ABI_RSI
    cmp r10, rsi
    je .Ldone
.Lbad:
    xor eax, eax
.Ldone:
    add rsp, 40
    pop rsi
    pop rbx
    ret
.seh_endproc
