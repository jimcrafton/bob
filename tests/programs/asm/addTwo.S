// addTwo.asm for macOS: int64 bobTestAddTwo(int64 a, int64 b).
    .text
    .globl  _bobTestAddTwo
    .p2align 2
_bobTestAddTwo:
    add     x0, x0, x1
    ret

.subsections_via_symbols
