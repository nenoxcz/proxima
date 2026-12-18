// Program entry: the kernel starts here with the stack holding argc, argv,
// envp and the aux vector, as on other x86-64 systems.
//
// A position-independent program (static-pie, stage 41 ASLR) is loaded at
// a random address, so its own R_X86_64_RELATIVE relocations are applied
// first, before any C code reads a pointer from its data. (mlibc applies
// them again later with the same values.) In a program linked at a fixed
// address _DYNAMIC is not there and this part is skipped.
.weak _DYNAMIC
.weak __ehdr_start
.hidden _DYNAMIC
.hidden __ehdr_start
.section .text
.global _start
_start:
	xor %rbp, %rbp
	lea _DYNAMIC(%rip), %rdx
	test %rdx, %rdx
	jz 3f
	lea __ehdr_start(%rip), %r8      // load address (linked at 0)
	xor %r9d, %r9d                   // DT_RELA
	xor %r10d, %r10d                 // DT_RELASZ
1:	mov (%rdx), %rax
	test %rax, %rax
	jz 2f
	cmp $7, %rax
	jne 4f
	mov 8(%rdx), %r9
4:	cmp $8, %rax
	jne 5f
	mov 8(%rdx), %r10
5:	add $16, %rdx
	jmp 1b
2:	test %r9, %r9
	jz 3f
	add %r8, %r9                     // first entry
	add %r9, %r10                    // end
6:	cmp %r10, %r9
	jae 3f
	cmpl $8, 8(%r9)                  // R_X86_64_RELATIVE
	jne 7f
	mov (%r9), %rax
	add %r8, %rax                    // where
	mov 16(%r9), %rcx
	add %r8, %rcx                    // load address + addend
	mov %rcx, (%rax)
7:	add $24, %r9
	jmp 6b
3:	lea main(%rip), %rdi
	mov %rsp, %rsi
	and $-16, %rsp
	call __mlibc_entry
	ud2
.section .note.GNU-stack,"",%progbits
