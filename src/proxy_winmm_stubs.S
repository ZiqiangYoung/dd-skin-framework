.intel_syntax noprefix
.text

.macro winmm_stub symbol, slot
    .p2align 4
    .globl \symbol
\symbol:
    // An aligned load on x86-64 acquires the fully populated table.
    mov rax, qword ptr [rip + winmm_table]
    test rax, rax
    jz 1f
    mov rax, qword ptr [rax + 8 * \slot]
    jmp rax
1:
    mov eax, \slot
    jmp winmm_lazy_call
.endm

#define WINMM_EXPORT(symbol, slot, ordinal) winmm_stub symbol, slot
#include "winmm_exports.inc"
#undef WINMM_EXPORT

// Leave the caller's return address, home space and stack arguments intact.
// 32 bytes of home space + 48 GPR + 64 XMM + 8 padding align RSP for call.
.seh_proc winmm_lazy_call
winmm_lazy_call:
    sub rsp, 152
    .seh_stackalloc 152
    .seh_endprologue
    mov [rsp + 32], rcx
    mov [rsp + 40], rdx
    mov [rsp + 48], r8
    mov [rsp + 56], r9
    mov [rsp + 64], r10
    mov [rsp + 72], r11
    movaps [rsp + 80], xmm0
    movaps [rsp + 96], xmm1
    movaps [rsp + 112], xmm2
    movaps [rsp + 128], xmm3

    mov ecx, eax
    call winmm_resolve

    movaps xmm3, [rsp + 128]
    movaps xmm2, [rsp + 112]
    movaps xmm1, [rsp + 96]
    movaps xmm0, [rsp + 80]
    mov r11, [rsp + 72]
    mov r10, [rsp + 64]
    mov r9, [rsp + 56]
    mov r8, [rsp + 48]
    mov rdx, [rsp + 40]
    mov rcx, [rsp + 32]
    add rsp, 152
    jmp rax
.seh_endproc
