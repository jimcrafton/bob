// The entry of a hosted Linux program (abi::linuxEntrySymbol). The kernel, or the dynamic linker, jumps
// here with argc, argv[], 0, envp[] on the stack and a function for libc to run at exit in %rdx. libc's own
// start-up does the rest: it initialises itself and the libraries, then calls bobLinuxMain(argc, argv, envp).
//   __libc_start_main(main, argc, argv, init, fini, atExit, stackEnd)
    .text
    .globl  _start
    .type   _start, @function
_start:
    .cfi_startproc
    .cfi_undefined rip          // the outermost frame, for debuggers
    xorl    %ebp, %ebp
    movq    %rdx, %r9           // atExit
    popq    %rsi                // argc
    movq    %rsp, %rdx          // argv
    andq    $-16, %rsp
    pushq   %rax                // keeps the stack aligned at the call
    pushq   %rsp                // stackEnd
    xorl    %r8d, %r8d          // fini and init: glibc 2.34 finds them itself
    xorl    %ecx, %ecx
    leaq    bobLinuxMain(%rip), %rdi
    call    *__libc_start_main@GOTPCREL(%rip)
    hlt
    .cfi_endproc
    .size   _start, . - _start

// The script that shows bob's values, where gdb looks for one: 4 is Python, then a name and the script. It's in every
// program, as this file is, and --strip-debug takes it out of those built without -g.
    .section .debug_gdb_scripts, "MS", @progbits, 1
    .byte   4
    .ascii  "gdb.inlined-script.bobDebug\n"
    .incbin "bobDebug.py"
    .byte   0

    .section .note.GNU-stack, "", @progbits
