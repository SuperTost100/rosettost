# Functions whose handler data is a Free Pascal scope table, called from eh_fpc_msvc.c.
# Each scope is { Typ, Start, End, Handler } (see the C file). The except blocks follow a jmp,
# so only the exception tables lead to them, as in code Free Pascal emits.
        .intel_syntax noprefix
        .text

# fpc_catchall(mode): try maybe_throw(mode) except result := object end.
        .globl fpc_catchall
        .def fpc_catchall; .scl 2; .type 32; .endef
        .seh_proc fpc_catchall
        .seh_handler fpc_handler, @unwind, @except
fpc_catchall:
        push rbx
        .seh_pushreg rbx
        sub rsp, 0x20
        .seh_stackalloc 0x20
        .seh_endprologue
        xor ebx, ebx
ca_start:
        call maybe_throw
        nop
        jmp ca_after
ca_end:
        mov ebx, eax
ca_after:
        mov eax, ebx
        add rsp, 0x20
        pop rbx
        ret
        .seh_handlerdata
        .long 1
        .long 1
        .rva ca_start, ca_end, ca_after
        .text
        .seh_endproc

# fpc_typed(mode): try maybe_throw(mode) except on class_a do 10 else 11 end.
        .globl fpc_typed
        .def fpc_typed; .scl 2; .type 32; .endef
        .seh_proc fpc_typed
        .seh_handler fpc_handler, @unwind, @except
fpc_typed:
        push rbx
        .seh_pushreg rbx
        sub rsp, 0x20
        .seh_stackalloc 0x20
        .seh_endprologue
        xor ebx, ebx
ty_start:
        call maybe_throw
        nop
        jmp ty_after
ty_end:
ty_on_a:
        mov ebx, 10
        jmp ty_after
ty_else:
        mov ebx, 11
ty_after:
        mov eax, ebx
        add rsp, 0x20
        pop rbx
        ret
        .seh_handlerdata
        .long 1
        .rva ty_filters, ty_start, ty_end, ty_after
        .text
        .seh_endproc

# fpc_typed_text(mode): fpc_typed with its filter list in .text, as in an executable linked
# with .rdata merged into .text.
        .globl fpc_typed_text
        .def fpc_typed_text; .scl 2; .type 32; .endef
        .seh_proc fpc_typed_text
        .seh_handler fpc_handler, @unwind, @except
fpc_typed_text:
        push rbx
        .seh_pushreg rbx
        sub rsp, 0x20
        .seh_stackalloc 0x20
        .seh_endprologue
        xor ebx, ebx
tt_start:
        call maybe_throw
        nop
        jmp tt_after
tt_end:
tt_on_a:
        mov ebx, 10
        jmp tt_after
tt_else:
        mov ebx, 11
tt_after:
        mov eax, ebx
        add rsp, 0x20
        pop rbx
        ret
        .seh_handlerdata
        .long 1
        .rva tt_filters, tt_start, tt_end, tt_after
        .text
        .seh_endproc

# fpc_finally(mode): try try maybe_throw(mode) finally inc(g_finally) end except result := 5 end.
        .globl fpc_finally
        .def fpc_finally; .scl 2; .type 32; .endef
        .seh_proc fpc_finally
        .seh_handler fpc_handler, @unwind, @except
fpc_finally:
        push rbx
        .seh_pushreg rbx
        sub rsp, 0x20
        .seh_stackalloc 0x20
        .seh_endprologue
        xor ebx, ebx
fi_start:
        call maybe_throw
        nop
fi_end:
        inc dword ptr [rip + g_finally]
        jmp fi_after
fi_outer_end:
        mov ebx, 5
fi_after:
        mov eax, ebx
        add rsp, 0x20
        pop rbx
        ret
        .seh_handlerdata
        .long 2
        .long 0
        .rva fi_start, fi_end, fpc_finally_proc
        .long 1
        .rva fi_start, fi_outer_end, fi_after
        .text
        .seh_endproc

# fpc_implicit(mode): an implicit finally (Typ 2): runs fpc_finally_proc, then resumes at End.
        .globl fpc_implicit
        .def fpc_implicit; .scl 2; .type 32; .endef
        .seh_proc fpc_implicit
        .seh_handler fpc_handler, @unwind, @except
fpc_implicit:
        push rbx
        .seh_pushreg rbx
        sub rsp, 0x20
        .seh_stackalloc 0x20
        .seh_endprologue
        xor ebx, ebx
im_start:
        call maybe_throw
        nop
        jmp im_after
im_end:
        mov ebx, eax
im_after:
        mov eax, ebx
        add rsp, 0x20
        pop rbx
        ret
        .seh_handlerdata
        .long 1
        .long 2
        .rva im_start, im_end, fpc_finally_proc
        .text
        .seh_endproc

# fpc_exit_finally(): try exit(9) finally inc(g_finally) end. Leaving the try block calls
# fpc_local_unwind, which runs the finally procedure and continues at ex_target.
        .globl fpc_exit_finally
        .def fpc_exit_finally; .scl 2; .type 32; .endef
        .seh_proc fpc_exit_finally
        .seh_handler fpc_handler, @unwind, @except
fpc_exit_finally:
        push rbx
        .seh_pushreg rbx
        sub rsp, 0x20
        .seh_stackalloc 0x20
        .seh_endprologue
        mov ebx, 9
ex_start:
        mov rcx, rsp
        lea rdx, [rip + ex_target]
        call fpc_local_unwind
        nop
ex_end:
        xor ebx, ebx
ex_target:
        mov eax, ebx
        add rsp, 0x20
        pop rbx
        ret
        .seh_handlerdata
        .long 1
        .long 0
        .rva ex_start, ex_end, fpc_finally_proc
        .text
        .seh_endproc

# _FPC_local_unwind(frame, target): RtlUnwindEx(frame, target, NULL, 0, &context, NULL) with a
# 0x478-byte CONTEXT buffer, smaller than the 0x4D0-byte CONTEXT, as Free Pascal's RTL has it.
        .def fpc_local_unwind; .scl 3; .type 32; .endef
        .seh_proc fpc_local_unwind
fpc_local_unwind:
        lea rsp, [rsp - 0x4a8]
        .seh_stackalloc 0x4a8
        .seh_endprologue
        mov rax, rcx
        mov qword ptr [rsp + 0x28], 0
        lea rcx, [rsp + 0x30]
        mov [rip + g_unwind_buf], rcx
        mov dword ptr [rcx + 0x30], 0
        mov [rsp + 0x20], rcx
        mov rcx, rax
        xor r9, r9
        xor r8, r8
        call qword ptr [rip + __imp_RtlUnwindEx]
        nop
        lea rsp, [rsp + 0x4a8]
        ret
        .seh_endproc

# The finally procedure: only the handler calls it, with the frame in rcx.
        .def fpc_finally_proc; .scl 3; .type 32; .endef
        .seh_proc fpc_finally_proc
fpc_finally_proc:
        .seh_endprologue
        inc dword ptr [rip + g_finally]
        ret
        .seh_endproc

# fpc_typed_text's filter list, outside any function in .text.
        .text
        .p2align 2
tt_filters:
        .long 2
        .rva class_a, tt_on_a
        .long 0xFFFFFFFF
        .rva tt_else

        .section .rdata,"dr"
        .p2align 2
ty_filters:
        .long 2
        .rva class_a, ty_on_a
        .long 0xFFFFFFFF
        .rva ty_else
