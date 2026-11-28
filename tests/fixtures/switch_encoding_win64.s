# A table-relative switch table in .text, with no bounds check in sight, whose offsets also read
# as RVAs inside .text: the cases sit 0x1100 bytes past the table, so the first offset is 0x1100
# and RVA 0x1100 is code. The dispatch adds the table's own address, which says how to decode
# the entries; reading them as image-relative RVAs jumps into the padding and traps.
	.text
	.globl	entry
entry:
	subq	$40, %rsp
	movl	g_idx(%rip), %ecx
	leaq	table(%rip), %rdx
	movslq	(%rdx,%rcx,4), %rax
	addq	%rdx, %rax
	jmpq	*%rax
	int3
	.p2align 4
table:
	.long	case0 - table
	.long	case1 - table
	.long	case2 - table
	.skip	0x1100 - 12, 0xcc
case0:
	leaq	msg0(%rip), %rdx
	jmp	print
case1:
	leaq	msg1(%rip), %rdx
	jmp	print
case2:
	leaq	msg2(%rip), %rdx
print:
	movq	%rdx, %rsi
	movl	$-11, %ecx
	callq	*__imp_GetStdHandle(%rip)
	movq	%rax, %rcx
	movq	%rsi, %rdx
	movl	$12, %r8d
	leaq	32(%rsp), %r9
	subq	$48, %rsp
	movq	$0, 32(%rsp)
	callq	*__imp_WriteFile(%rip)
	addq	$48, %rsp
	xorl	%ecx, %ecx
	callq	*__imp_ExitProcess(%rip)

	.section .rdata,"dr"
msg0:
	.ascii	"encoding=c0\n\0"
msg1:
	.ascii	"encoding=c1\n\0"
msg2:
	.ascii	"encoding=c2\n\0"

	.data
	.p2align 2
g_idx:
	.long	1
