# Hand-written x64 code for eh_regress_msvc.c (clang --target=x86_64-pc-windows-msvc -c).

# An epilog that ends in a tail jump through the IAT; tailjmp is the jump itself.
	.text
	.globl	tailfun
	.seh_proc tailfun
tailfun:
	pushq	%rbx
	.seh_pushreg %rbx
	subq	$32, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rcx, %rax
	addq	$32, %rsp
	popq	%rbx
	.globl	tailjmp
tailjmp:
	jmpq	*__imp_ExitProcess(%rip)
	.seh_endproc

# __int2c followed by code nothing else branches to. Never called: it only has to translate.
	.globl	assertion
	.seh_proc assertion
assertion:
	subq	$40, %rsp
	.seh_stackalloc 40
	.seh_endprologue
	int	$0x2c
	xorl	%eax, %eax
	addq	$40, %rsp
	retq
	.seh_endproc
