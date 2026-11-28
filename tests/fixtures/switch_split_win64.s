# Switch dispatches whose tables point at code outside the function's window, the way MSVC
# spreads a switch over the function's .pdata fragments and its cold section. Each table has
# one case 20 KiB past the dispatch (never taken) before the case the program takes, so a
# reader that stops at the first entry outside the function misses the taken case and the
# dispatch traps with "unresolved indirect tail jump target".
#
# 1. An MSVC two-level switch: a bounds check on the index, a byte table mapping it to a case
#    number, then a table of image-relative case addresses (Python's ceval has these).
# 2. An index zero-extended from a byte register, with no bounds check (Python's opcode
#    dispatch).
# 3. A table the code names but whose bounds check is out of sight of the dispatch.
#
# The image-relative displacements assume .text starts at RVA 0x1000, as MinGW lays it out.
	.text
text_start:
	.globl	entry
entry:
	subq	$40, %rsp
	leaq	__ImageBase(%rip), %r10

	# --- 1: two-level ---
	movl	g_two(%rip), %eax
	cmpl	$7, %eax
	ja	two_default
	cltq
	movzbl	(two_bytes - text_start + 0x1000)(%r10,%rax,1), %eax
	movl	(two_targets - text_start + 0x1000)(%r10,%rax,4), %ecx
	addq	%r10, %rcx
	jmpq	*%rcx
two_default:
	leaq	msg_bad(%rip), %rcx
	jmp	fail
two_case:
	leaq	msg_two(%rip), %rcx
	call	print

	# --- 2: byte register index ---
	movzbl	g_op(%rip), %ebx
	movzbl	%bl, %ecx
	leaq	op_table(%rip), %rdx
	movslq	(%rdx,%rcx,4), %rax
	addq	%rdx, %rax
	jmpq	*%rax
op_default:
	leaq	msg_bad(%rip), %rcx
	jmp	fail
op_case:
	leaq	msg_op(%rip), %rcx
	call	print

	# --- 3: no bounds check in sight ---
	movl	g_idx(%rip), %ecx
	leaq	idx_table(%rip), %rdx
	movslq	(%rdx,%rcx,4), %rax
	addq	%rdx, %rax
	jmpq	*%rax
idx_case:
	leaq	msg_idx(%rip), %rcx
	call	print
	xorl	%ecx, %ecx
	callq	*__imp_ExitProcess(%rip)

fail:
	call	print
	movl	$1, %ecx
	callq	*__imp_ExitProcess(%rip)

# print(rcx = NUL-terminated message)
print:
	pushq	%rsi
	pushq	%rdi
	subq	$40, %rsp
	movq	%rcx, %rsi
	xorl	%edi, %edi
strlen_loop:
	cmpb	$0, (%rsi,%rdi,1)
	je	strlen_done
	incq	%rdi
	jmp	strlen_loop
strlen_done:
	movl	$-11, %ecx
	callq	*__imp_GetStdHandle(%rip)
	movq	%rax, %rcx
	movq	%rsi, %rdx
	movl	%edi, %r8d
	subq	$48, %rsp
	leaq	40(%rsp), %r9
	movq	$0, 32(%rsp)
	callq	*__imp_WriteFile(%rip)
	addq	$88, %rsp
	popq	%rdi
	popq	%rsi
	ret

	# The tables sit in .text after the code, as MSVC puts them.
	int3
	.p2align 2
two_bytes:
	.byte	0, 0, 0, 0, 0, 2, 0, 1
	.p2align 2
two_targets:
	.rva	two_default
	.rva	far_two
	.rva	two_case
op_table:
	.long	far_op - op_table
	.long	op_default - op_table
	.long	op_default - op_table
	.long	op_case - op_table
	.rept	252
	.long	op_default - op_table
	.endr
idx_table:
	.long	far_idx - idx_table
	.long	idx_case - idx_table
	.long	0xcccccccc

	.skip	0x5000, 0xcc

# Never taken: each table's case beyond the window.
far_two:
	ud2
far_op:
	ud2
far_idx:
	ud2

	.section .rdata,"dr"
msg_two:
	.asciz	"split_two=ok\n"
msg_op:
	.asciz	"split_op=ok\n"
msg_idx:
	.asciz	"split_idx=ok\n"
msg_bad:
	.asciz	"split=default\n"

	.data
	.p2align 2
g_two:
	.long	5
g_op:
	.byte	3
	.p2align 2
g_idx:
	.long	1
