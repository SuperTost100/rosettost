# A function that jumps on into a block 20 KiB past its entry, and a switch there whose cases
# sit next to it. Nothing calls the far block and no .pdata describes the function, so the
# lifter decodes the block as part of `entry`. curl's setopt has this shape: the switch cases
# lay outside the window measured from the function's start, so none of them was recovered and
# the dispatch trapped with "unresolved indirect tail jump target".
	.text
	.globl	entry
entry:
	subq	$40, %rsp
	movl	g_case(%rip), %ecx
	jmp	far_block

	.skip	0x5000, 0xcc

far_block:
	cmpl	$2, %ecx
	ja	case_default
	leaq	switch_table(%rip), %rdx
	movslq	(%rdx,%rcx,4), %rax
	addq	%rdx, %rax
	jmpq	*%rax
case_0:
	leaq	msg_0(%rip), %rcx
	jmp	print
case_1:
	leaq	msg_1(%rip), %rcx
	jmp	print
case_2:
	leaq	msg_2(%rip), %rcx
	jmp	print
case_default:
	leaq	msg_default(%rip), %rcx
print:
	movq	%rcx, %rsi
	movl	$-11, %ecx
	callq	*__imp_GetStdHandle(%rip)
	movq	%rax, %rcx
	movq	%rsi, %rdx
	movl	$14, %r8d
	leaq	32(%rsp), %r9
	movq	$0, 32(%rsp)
	subq	$48, %rsp
	movq	$0, 32(%rsp)
	callq	*__imp_WriteFile(%rip)
	addq	$48, %rsp
	xorl	%ecx, %ecx
	callq	*__imp_ExitProcess(%rip)

	.section .rdata,"dr"
	.p2align 2
switch_table:
	.long	case_0 - switch_table
	.long	case_1 - switch_table
	.long	case_2 - switch_table
msg_0:
	.ascii	"far_switch=c0\n\0"
msg_1:
	.ascii	"far_switch=c1\n\0"
msg_2:
	.ascii	"far_switch=c2\n\0"
msg_default:
	.ascii	"far_switch=dd\n\0"

	.data
	.p2align 2
g_case:
	.long	2
