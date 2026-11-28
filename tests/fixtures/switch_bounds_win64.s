# Guards the switch-table readers against reading past a table: the shapes are real, and each
# table is followed by data that a reader without the right bound would take for more cases.
# The test bounds the lifted functions and the emitted C, so a rule that reads too far (as one
# did on fd's LLVM tables, giving 85,823 functions instead of 7,358) fails it.
#
# 1. GCC/LLVM: a table-relative table in .rdata with no bounds check in sight, followed by
#    another table of 200 offsets to code 20 KiB away.
# 2. MSVC: a two-level switch (bounds check, byte table, image-relative targets) in .text,
#    followed by 200 image-relative addresses of the same far code.
# 3. The same with the byte table read through the base register, [index + IMAGEBASE*1 + bytes],
#    as MSVC also writes it (Notepad3).
#
# The image-relative displacements assume .text starts at RVA 0x1000, as MinGW lays it out.
	.text
text_start:
	.globl	entry
entry:
	subq	$40, %rsp
	leaq	__ImageBase(%rip), %r10

	# --- 1: GCC table in .rdata, no bounds check ---
	movl	g_gcc(%rip), %ecx
	leaq	gcc_table(%rip), %rdx
	movslq	(%rdx,%rcx,4), %rax
	addq	%rdx, %rax
	jmpq	*%rax
gcc_c0:
	leaq	msg_bad(%rip), %rcx
	jmp	fail
gcc_c1:
	leaq	msg_gcc(%rip), %rcx
	call	print

	# --- 2: MSVC two-level switch in .text ---
	movl	g_msvc(%rip), %eax
	cmpl	$3, %eax
	ja	msvc_default
	cltq
	movzbl	(msvc_bytes - text_start + 0x1000)(%r10,%rax,1), %eax
	movl	(msvc_targets - text_start + 0x1000)(%r10,%rax,4), %ecx
	addq	%r10, %rcx
	jmpq	*%rcx
msvc_default:
	leaq	msg_bad(%rip), %rcx
	jmp	fail
msvc_case:
	leaq	msg_msvc(%rip), %rcx
	call	print

	# --- 3: MSVC two-level switch, index in the base register of the byte load ---
	movl	g_msvc(%rip), %eax
	cmpl	$3, %eax
	ja	msvc2_default
	cltq
	movzbl	(msvc2_bytes - text_start + 0x1000)(%rax,%r10,1), %eax
	movl	(msvc2_targets - text_start + 0x1000)(%r10,%rax,4), %ecx
	addq	%r10, %rcx
	jmpq	*%rcx
msvc2_case:
	leaq	msg_msvc2(%rip), %rcx
	call	print
	xorl	%ecx, %ecx
	callq	*__imp_ExitProcess(%rip)
msvc2_default:
	leaq	msg_bad(%rip), %rcx
	jmp	fail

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

	int3
	.p2align 2
msvc_bytes:
	.byte	0, 1, 0, 0
	.p2align 2
msvc_targets:
	.rva	msvc_default
	.rva	msvc_case
	# Not part of the table: the addresses of far code.
	.set	k, 0
	.rept	200
	.rva	sled + k * 16
	.set	k, k + 1
	.endr

	.p2align 2
msvc2_bytes:
	.byte	0, 1, 0, 0
	.p2align 2
msvc2_targets:
	.rva	msvc2_default
	.rva	msvc2_case
	.set	k, 0
	.rept	200
	.rva	sled + k * 16
	.set	k, k + 1
	.endr

	.skip	0x5000, 0xcc

# Far code the stray entries point at: 200 small functions nothing calls.
sled:
	.rept	200
	xorl	%eax, %eax
	ret
	.skip	13, 0xcc
	.endr

	.section .rdata,"dr"
	.p2align 2
gcc_table:
	.long	gcc_c0 - gcc_table
	.long	gcc_c1 - gcc_table
	# Another table: offsets from itself to the far code.
other_table:
	.set	k, 0
	.rept	200
	.long	sled + k * 16 - other_table
	.set	k, k + 1
	.endr
msg_gcc:
	.asciz	"bounds_gcc=ok\n"
msg_msvc:
	.asciz	"bounds_msvc=ok\n"
msg_msvc2:
	.asciz	"bounds_msvc2=ok\n"
msg_bad:
	.asciz	"bounds=default\n"

	.data
	.p2align 2
g_gcc:
	.long	1
g_msvc:
	.long	1
