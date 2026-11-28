// The ARM64 version of eh_fh4_x64.s: fh4_try and fh4_dtor_only with hand-written FuncInfo4
// tables. The establisher frame is sp at entry (x29 + 48 here), so the frame offsets of the
// catch object and of the destroyed objects are negative: FuncInfo4 stores them as 32-bit
// values (the 5-byte compressed form, 0x0f then the value). Catch funclets run with the
// parent's x29.
        .text

        .globl fh4_try
        .def fh4_try; .scl 2; .type 32; .endef
        .p2align 2
        .seh_proc fh4_try
        .seh_handler __CxxFrameHandler4, @unwind, @except
fh4_try:
        stp x29, x30, [sp, #-48]!
        .seh_save_fplr_x 48
        mov x29, sp
        .seh_set_fp
        .seh_endprologue
        str wzr, [x29, #16]             // result at E-32
        mov w8, #0x44
        strb w8, [x29, #24]             // Noisy 'D' at E-24
try_state0:
        nop
try_state1:
        bl fh4_thrower
try_cont:
        add x0, x29, #24
        bl noisy_dtor
try_done:
        ldr w0, [x29, #16]
        .seh_startepilogue
        ldp x29, x30, [sp], #48
        .seh_save_fplr_x 48
        .seh_endepilogue
        ret
        .seh_endfunclet
        .seh_handlerdata
        .word fi4_try@IMGREL
        .text
        .seh_endproc

// catch (int e): result = e, continuation index 0.
        .def fh4_catch_int; .scl 3; .type 32; .endef
        .p2align 2
        .seh_proc fh4_catch_int
fh4_catch_int:
        stp x29, x30, [sp, #-16]!
        .seh_save_fplr_x 16
        .seh_endprologue
        ldr w8, [x29, #20]              // the catch object at E-28
        str w8, [x29, #16]
        mov x0, #0
        .seh_startepilogue
        ldp x29, x30, [sp], #16
        .seh_save_fplr_x 16
        .seh_endepilogue
        ret
        .seh_endfunclet
        .seh_endproc

// catch (...): result = 2, continue at the address the funclet returns.
        .def fh4_catch_all; .scl 3; .type 32; .endef
        .p2align 2
        .seh_proc fh4_catch_all
fh4_catch_all:
        stp x29, x30, [sp, #-16]!
        .seh_save_fplr_x 16
        .seh_endprologue
        mov w8, #2
        str w8, [x29, #16]
        adrp x0, try_cont
        add x0, x0, :lo12:try_cont
        .seh_startepilogue
        ldp x29, x30, [sp], #16
        .seh_save_fplr_x 16
        .seh_endepilogue
        ret
        .seh_endfunclet
        .seh_endproc

        .globl fh4_dtor_only
        .def fh4_dtor_only; .scl 2; .type 32; .endef
        .p2align 2
        .seh_proc fh4_dtor_only
        .seh_handler __CxxFrameHandler4, @unwind, @except
fh4_dtor_only:
        stp x29, x30, [sp, #-48]!
        .seh_save_fplr_x 48
        mov x29, sp
        .seh_set_fp
        .seh_endprologue
        mov w8, #0x45
        strb w8, [x29, #24]             // Noisy 'E' at E-24
dtor_state0:
        mov w8, #0x46
        strb w8, [x29, #25]             // Noisy 'F' at E-23 ...
        add x8, x29, #25
        str x8, [x29, #32]              // ... and the pointer to it at E-16
dtor_state1:
        bl fh4_thrower
dtor_after:
        ldr x0, [x29, #32]
        bl noisy_dtor
        add x0, x29, #24
        bl noisy_dtor
dtor_done:
        .seh_startepilogue
        ldp x29, x30, [sp], #48
        .seh_save_fplr_x 48
        .seh_endepilogue
        ret
        .seh_endfunclet
        .seh_handlerdata
        .word fi4_dtor_only@IMGREL
        .text
        .seh_endproc

        .section .rdata,"dr"
// ---- fh4_try ----
fi4_try:
        .byte 0x18                      // header: unwind map, try block map
        .word uw_try@IMGREL
        .word tb_try@IMGREL
        .word ip_try@IMGREL
uw_try:
        .byte 3 << 1
uw_try_0:                               // state 0: Noisy 'D', to -1, DtorWithObj
        .byte ((1 << 2) | 1) << 1
        .word noisy_dtor@IMGREL
        .byte 0x0f
        .word -24
uw_try_1:                               // state 1: the try block, to state 0
        .byte ((uw_try_1 - uw_try_0) << 2) << 1
uw_try_2:                               // state 2: the catch blocks, to state 0
        .byte ((uw_try_2 - uw_try_0) << 2) << 1
tb_try:
        .byte 1 << 1
        .byte 1 << 1, 1 << 1, 2 << 1
        .word hm_try@IMGREL
hm_try:
        .byte 2 << 1
        .byte 0x1e                      // type, catch object, continuation RVA, 1 continuation
        .word "??_R0H@8"@IMGREL
        .byte 0x0f
        .word -28
        .word fh4_catch_int@IMGREL
        .word try_cont@IMGREL
        .byte 0x00                      // catch (...)
        .word fh4_catch_all@IMGREL
ip_try:
        .byte 5 << 1
        .byte 0, 0
        .byte (try_state0 - fh4_try) << 1, 1 << 1
        .byte (try_state1 - try_state0) << 1, 2 << 1
        .byte (try_cont - try_state1) << 1, 1 << 1
        .byte (try_done - try_cont) << 1, 0

// ---- fh4_dtor_only ----
fi4_dtor_only:
        .byte 0x08
        .word uw_dtor@IMGREL
        .word ip_dtor@IMGREL
uw_dtor:
        .byte 2 << 1
uw_dtor_0:                              // state 0: Noisy 'E', to -1, DtorWithObj
        .byte ((1 << 2) | 1) << 1
        .word noisy_dtor@IMGREL
        .byte 0x0f
        .word -24
uw_dtor_1:                              // state 1: the pointer to 'F', to state 0, DtorWithPtrToObj
        .byte (((uw_dtor_1 - uw_dtor_0) << 2) | 2) << 1
        .word noisy_dtor@IMGREL
        .byte 0x0f
        .word -16
ip_dtor:
        .byte 5 << 1
        .byte 0, 0
        .byte (dtor_state0 - fh4_dtor_only) << 1, 1 << 1
        .byte (dtor_state1 - dtor_state0) << 1, 2 << 1
        .byte (dtor_after - dtor_state1) << 1, 1 << 1
        .byte (dtor_done - dtor_after) << 1, 0
