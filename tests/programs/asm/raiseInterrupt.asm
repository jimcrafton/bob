; Linked into the interrupt end-to-end test: enters an @[interrupt] stub the way
; the CPU would, in user mode (iretq to the same privilege level is allowed).
;   bobTestRaiseInterrupt(stub, errorCode, withErrorCode) -> 0 when rax, rcx,
;   rdx, r8-r11, xmm0 and xmm5 come back unchanged, else 1.
;   bobTestNote(value) / bobTestNoted() let the handler report what it saw.
.data
stubAddress QWORD 0
noted QWORD 0

.code
bobTestNote PROC
    mov noted, rcx
    ret
bobTestNote ENDP

bobTestNoted PROC
    mov rax, noted
    ret
bobTestNoted ENDP

bobTestRaiseInterrupt PROC
    push rbx
    mov stubAddress, rcx
    mov rbx, rsp
    and rsp, -16
    xor eax, eax
    mov ax, ss
    push rax
    push rbx
    pushfq
    mov ax, cs
    push rax
    lea rax, back
    push rax
    test r8, r8
    jz raise
    push rdx
raise:
    mov rax, 1111h
    mov rcx, 2222h
    mov rdx, 3333h
    mov r8, 4444h
    mov r9, 5555h
    mov r10, 6666h
    mov r11, 7777h
    movq xmm0, rax
    movq xmm5, r11
    std
    jmp qword ptr [stubAddress]
back:
    cmp rax, 1111h
    jne bad
    cmp rcx, 2222h
    jne bad
    cmp rdx, 3333h
    jne bad
    cmp r8, 4444h
    jne bad
    cmp r9, 5555h
    jne bad
    cmp r10, 6666h
    jne bad
    cmp r11, 7777h
    jne bad
    movq rax, xmm0
    cmp rax, 1111h
    jne bad
    movq rax, xmm5
    cmp rax, 7777h
    jne bad
    xor eax, eax
    pop rbx
    ret
bad:
    mov eax, 1
    pop rbx
    ret
bobTestRaiseInterrupt ENDP
END
