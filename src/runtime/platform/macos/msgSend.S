// bob_msgSend(self, selector, args...) -> jumps to the implementation.
// x0 = self, x1 = selector; every other argument register, x8 (where a large result goes) and the stack are
// left untouched, so the implementation sees the caller's arguments unchanged. x9 to x17 are scratch.
// Fast path: probe the receiver class's cache; slow path: bobMsgSendLookup.
// The same algorithm as win64/msgSend.asm. BobClass.cache is at offset 48;
// BobMethodCache = { mask, entries[{selector, imp}] }.
    .text
    .globl  _bob_msgSend
    .p2align 4
_bob_msgSend:
    .cfi_startproc
    ldr     x16, [x0]                   // isa
    ldr     x16, [x16, #48]             // cache
    cbz     x16, Llookup
    ldr     x9, [x16], #8               // mask; x16 = entries
    lsr     x10, x1, #3
Lprobe:
    and     x10, x10, x9                // index &= mask
    add     x11, x16, x10, lsl #4       // the entry
    // Another thread may be filling it, imp first: a load-acquire, or arm64 could read an older imp.
    ldar    x12, [x11]
    cmp     x12, x1
    b.eq    Lhit
    cbz     x12, Llookup
    add     x10, x10, #1
    b       Lprobe
Lhit:
    ldr     x16, [x11, #8]
    br      x16
Llookup:
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    .cfi_def_cfa x29, 16
    .cfi_offset x30, -8
    .cfi_offset x29, -16
    // 80 bytes for x0 to x8, and 128 for v0 to v7.
    sub     sp, sp, #208
    stp     x0, x1, [sp]
    stp     x2, x3, [sp, #16]
    stp     x4, x5, [sp, #32]
    stp     x6, x7, [sp, #48]
    str     x8, [sp, #64]
    stp     q0, q1, [sp, #80]
    stp     q2, q3, [sp, #112]
    stp     q4, q5, [sp, #144]
    stp     q6, q7, [sp, #176]
    ldr     x0, [x0]                    // isa
    bl      _bobMsgSendLookup           // (isa, selector) -> imp
    mov     x16, x0
    ldp     x0, x1, [sp]
    ldp     x2, x3, [sp, #16]
    ldp     x4, x5, [sp, #32]
    ldp     x6, x7, [sp, #48]
    ldr     x8, [sp, #64]
    ldp     q0, q1, [sp, #80]
    ldp     q2, q3, [sp, #112]
    ldp     q4, q5, [sp, #144]
    ldp     q6, q7, [sp, #176]
    mov     sp, x29
    ldp     x29, x30, [sp], #16
    .cfi_def_cfa sp, 0
    .cfi_restore x30
    .cfi_restore x29
    br      x16
    .cfi_endproc

.subsections_via_symbols
