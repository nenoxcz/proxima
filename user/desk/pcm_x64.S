// SysV x86-64, SSE2. In-place gain on interleaved signed 16-bit L/R frames.
// void pcm_gain_s16(int16_t *stereo, unsigned frames, unsigned gain_q15)
// Use unsigned magnitudes so -32768 is representable. Multiply by 2*gain
// in Q16, round from bit 15 of the low product, then restore the sign.
// Halfway cases round away from zero in both the vector loop and the tail.

    .text
    .p2align 4
    .globl pcm_gain_s16
    .type pcm_gain_s16, @function
pcm_gain_s16:
    cmpl $32768, %edx
    jae .Ldone                       // unity is exact, cap gains above it
    cmpl $4, %esi
    jb .Ltail
    leal (%rdx,%rdx), %eax
    movd %eax, %xmm3
    pshuflw $0, %xmm3, %xmm3
    pshufd $0, %xmm3, %xmm3
    .p2align 4
.Lblock:
    movdqu (%rdi), %xmm0
    movdqa %xmm0, %xmm1
    psraw $15, %xmm1                 // sign mask
    pxor %xmm1, %xmm0
    psubw %xmm1, %xmm0               // absolute values, including 0x8000
    movdqa %xmm0, %xmm2
    pmulhuw %xmm3, %xmm0
    pmullw %xmm3, %xmm2
    psrlw $15, %xmm2
    paddw %xmm2, %xmm0
    pxor %xmm1, %xmm0
    psubw %xmm1, %xmm0
    movdqu %xmm0, (%rdi)
    addq $16, %rdi
    subl $4, %esi
    cmpl $4, %esi
    jae .Lblock
.Ltail:
    addl %esi, %esi                  // 0 to 6 remaining samples
    jz .Ldone
.Lsample:
    movswl (%rdi), %eax
    imull %edx, %eax
    movl %eax, %ecx
    sarl $31, %ecx
    leal 16384(%rax,%rcx), %eax      // +16384 for nonnegative, +16383 for negative
    sarl $15, %eax
    movw %ax, (%rdi)
    addq $2, %rdi
    decl %esi
    jnz .Lsample
.Ldone:
    ret
    .size pcm_gain_s16, .-pcm_gain_s16
    .section .note.GNU-stack,"",@progbits
