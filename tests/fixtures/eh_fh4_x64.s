# Two functions whose C++ exception tables are FuncInfo4 (__CxxFrameHandler4, vcruntime140_1.dll),
# written by hand because clang only emits FuncInfo. eh_fh4_msvc.cpp calls them.
#
# fh4_try(mode): a Noisy object (tag 'D', state 0), then a try block (state 1) around
# fh4_thrower(mode), with catch (int e), whose funclet returns continuation index 0, and
# catch (...), whose funclet returns the continuation address itself. Returns e, 2 or 0.
#
# fh4_dtor_only(mode): Noisy 'E' (state 0, destroyed through DtorWithObj) and a pointer to
# Noisy 'F' (state 1, DtorWithPtrToObj) around fh4_thrower(mode), with no try block.
#
# FuncInfo4 compresses unsigned values: a value below 128 is one byte holding value << 1.
        .intel_syntax noprefix
        .text

        .globl fh4_try
        .def fh4_try; .scl 2; .type 32; .endef
        .seh_proc fh4_try
        .seh_handler __CxxFrameHandler4, @unwind, @except
fh4_try:
        sub rsp, 0x48
        .seh_stackalloc 0x48
        .seh_endprologue
        mov dword ptr [rsp + 0x20], 0
        mov [rsp + 0x30], ecx
        mov byte ptr [rsp + 0x28], 0x44
try_state0:
        mov ecx, [rsp + 0x30]
try_state1:
        call fh4_thrower
        nop                             # x64: the return address stays in the try block
try_cont:
        lea rcx, [rsp + 0x28]
        call noisy_dtor
try_done:
        mov eax, [rsp + 0x20]
        add rsp, 0x48
        ret
try_end:
        .seh_handlerdata
        .rva fi4_try
        .text
        .seh_endproc

# catch (int e): result = e, continue at continuation 0 of the handler map entry.
        .def fh4_catch_int; .scl 3; .type 32; .endef
        .seh_proc fh4_catch_int
fh4_catch_int:
        mov [rsp + 0x10], rdx
        push rbp
        .seh_pushreg rbp
        sub rsp, 0x20
        .seh_stackalloc 0x20
        .seh_endprologue
        mov rbp, rdx
        mov eax, [rbp + 0x24]
        mov [rbp + 0x20], eax
        xor eax, eax
        add rsp, 0x20
        pop rbp
        ret
        .seh_endproc

# catch (...): result = 2, continue at the address the funclet returns.
        .def fh4_catch_all; .scl 3; .type 32; .endef
        .seh_proc fh4_catch_all
fh4_catch_all:
        mov [rsp + 0x10], rdx
        push rbp
        .seh_pushreg rbp
        sub rsp, 0x20
        .seh_stackalloc 0x20
        .seh_endprologue
        mov rbp, rdx
        mov dword ptr [rbp + 0x20], 2
        lea rax, [rip + try_cont]
        add rsp, 0x20
        pop rbp
        ret
        .seh_endproc

        .globl fh4_dtor_only
        .def fh4_dtor_only; .scl 2; .type 32; .endef
        .seh_proc fh4_dtor_only
        .seh_handler __CxxFrameHandler4, @unwind, @except
fh4_dtor_only:
        sub rsp, 0x38
        .seh_stackalloc 0x38
        .seh_endprologue
        mov byte ptr [rsp + 0x28], 0x45
dtor_state0:
        mov byte ptr [rsp + 0x29], 0x46
        lea rax, [rsp + 0x29]
        mov [rsp + 0x30], rax
dtor_state1:
        call fh4_thrower
        nop
dtor_after:
        mov rcx, [rsp + 0x30]
        call noisy_dtor
dtor_state0b:
        lea rcx, [rsp + 0x28]
        call noisy_dtor
dtor_done:
        add rsp, 0x38
        ret
        .seh_handlerdata
        .rva fi4_dtor_only
        .text
        .seh_endproc

        .section .rdata,"dr"
# ---- fh4_try ----
fi4_try:
        .byte 0x18                      # header: unwind map, try block map
        .rva uw_try
        .rva tb_try
        .rva ip_try
uw_try:
        .byte 3 << 1                    # 3 states
uw_try_0:                               # state 0: Noisy 'D', to -1
        .byte ((1 << 2) | 1) << 1       # next offset 1 (before the map: -1), DtorWithObj
        .rva noisy_dtor
        .byte 0x28 << 1                 # the object at establisher + 0x28
uw_try_1:                               # state 1: the try block, to state 0
        .byte (((uw_try_1 - uw_try_0) << 2) | 0) << 1
uw_try_2:                               # state 2: the catch blocks, to state 0
        .byte (((uw_try_2 - uw_try_0) << 2) | 0) << 1
tb_try:
        .byte 1 << 1                    # one try block
        .byte 1 << 1, 1 << 1, 2 << 1    # tryLow 1, tryHigh 1, catchHigh 2
        .rva hm_try
hm_try:
        .byte 2 << 1                    # two handlers
        .byte 0x1e                      # type, catch object, continuation RVA, 1 continuation
        .rva "??_R0H@8"
        .byte 0x24 << 1
        .rva fh4_catch_int
        .rva try_cont
        .byte 0x00                      # catch (...): no type, no object, no continuations
        .rva fh4_catch_all
ip_try:
        .byte 5 << 1                    # entries of (IP delta, state + 1)
        .byte 0, 0
        .byte (try_state0 - fh4_try) << 1, 1 << 1
        .byte (try_state1 - try_state0) << 1, 2 << 1
        .byte (try_cont - try_state1) << 1, 1 << 1
        .byte (try_done - try_cont) << 1, 0

# ---- fh4_dtor_only ----
fi4_dtor_only:
        .byte 0x08                      # header: unwind map
        .rva uw_dtor
        .rva ip_dtor
uw_dtor:
        .byte 2 << 1
uw_dtor_0:                              # state 0: Noisy 'E', to -1
        .byte ((1 << 2) | 1) << 1
        .rva noisy_dtor
        .byte 0x28 << 1
uw_dtor_1:                              # state 1: the pointer to Noisy 'F', to state 0
        .byte ((((uw_dtor_1 - uw_dtor_0) << 2) | 2) << 1)
        .rva noisy_dtor
        .byte 0x30 << 1
ip_dtor:
        .byte 5 << 1
        .byte 0, 0
        .byte (dtor_state0 - fh4_dtor_only) << 1, 1 << 1
        .byte (dtor_state1 - dtor_state0) << 1, 2 << 1
        .byte (dtor_after - dtor_state1) << 1, 1 << 1
        .byte (dtor_done - dtor_after) << 1, 0
