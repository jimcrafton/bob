// bob_msgSend(self, selector, args...) -> jumps to the implementation.
// %rdi = self, %rsi = selector; every other argument register, %al (how many vector registers a variadic
// call uses) and the stack are left untouched, so the implementation sees the caller's arguments unchanged.
// Fast path: probe the receiver class's cache; slow path: bobMsgSendLookup.
// The same algorithm as win64/msgSend.asm. BobClass.cache is at offset 48;
// BobMethodCache = { mask, entries[{selector, imp}] }.
    .text
    .globl  bob_msgSend
    .type   bob_msgSend, @function
bob_msgSend:
    .cfi_startproc
    movq    (%rdi), %r11                // isa
    movq    48(%r11), %r11              // cache
    testq   %r11, %r11
    jz      .Llookup
    movq    %rsi, %r10
    shrq    $3, %r10
.Lprobe:
    andq    (%r11), %r10                // index &= mask
    shlq    $4, %r10                    // entries[index] is at %r11 + %r10 + 8
    cmpq    %rsi, 8(%r11,%r10)
    je      .Lhit
    cmpq    $0, 8(%r11,%r10)
    je      .Llookup
    shrq    $4, %r10
    incq    %r10
    jmp     .Lprobe
.Lhit:
    jmpq    *16(%r11,%r10)
.Llookup:
    // 184 bytes: 128 for %xmm0-7, 56 for seven registers; with the return address, a multiple of 16.
    subq    $184, %rsp
    .cfi_adjust_cfa_offset 184
    movaps  %xmm0, (%rsp)
    movaps  %xmm1, 16(%rsp)
    movaps  %xmm2, 32(%rsp)
    movaps  %xmm3, 48(%rsp)
    movaps  %xmm4, 64(%rsp)
    movaps  %xmm5, 80(%rsp)
    movaps  %xmm6, 96(%rsp)
    movaps  %xmm7, 112(%rsp)
    movq    %rdi, 128(%rsp)
    movq    %rsi, 136(%rsp)
    movq    %rdx, 144(%rsp)
    movq    %rcx, 152(%rsp)
    movq    %r8, 160(%rsp)
    movq    %r9, 168(%rsp)
    movq    %rax, 176(%rsp)
    movq    (%rdi), %rdi                // isa
    call    bobMsgSendLookup@PLT        // (isa, selector) -> imp in %rax
    movq    %rax, %r11
    movaps  (%rsp), %xmm0
    movaps  16(%rsp), %xmm1
    movaps  32(%rsp), %xmm2
    movaps  48(%rsp), %xmm3
    movaps  64(%rsp), %xmm4
    movaps  80(%rsp), %xmm5
    movaps  96(%rsp), %xmm6
    movaps  112(%rsp), %xmm7
    movq    128(%rsp), %rdi
    movq    136(%rsp), %rsi
    movq    144(%rsp), %rdx
    movq    152(%rsp), %rcx
    movq    160(%rsp), %r8
    movq    168(%rsp), %r9
    movq    176(%rsp), %rax
    addq    $184, %rsp
    .cfi_adjust_cfa_offset -184
    jmpq    *%r11
    .cfi_endproc
    .size   bob_msgSend, . - bob_msgSend

    .section .note.GNU-stack, "", @progbits
