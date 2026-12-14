// Program entry: the kernel starts here with the stack holding argc, argv,
// envp and the aux vector, as on other x86-64 systems
.section .text
.global _start
_start:
	xor %rbp, %rbp
	lea main(%rip), %rdi
	mov %rsp, %rsi
	and $-16, %rsp
	call __mlibc_entry
	ud2
.section .note.GNU-stack,"",%progbits
