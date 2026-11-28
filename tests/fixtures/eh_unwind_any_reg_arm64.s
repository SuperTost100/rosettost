// A function whose prolog saves q8/q9 with a pre-indexed stp, described by the save_any_reg
// unwind code (e7 68 81: a pair of Q registers, offset (1 + 1) * 16). eh_unwind_arm64.c walks
// out of it with RtlVirtualUnwind.
        .text
        .globl any_reg_fn
        .p2align 2
        .def any_reg_fn
        .scl 2
        .type 32
        .endef
        .seh_proc any_reg_fn
any_reg_fn:
        stp q8, q9, [sp, #-32]!
        .seh_save_any_reg_px q8, 32
        stp x29, x30, [sp, #-16]!
        .seh_save_fplr_x 16
        .seh_endprologue
        bl walk
        .seh_startepilogue
        ldp x29, x30, [sp], #16
        .seh_save_fplr_x 16
        ldp q8, q9, [sp], #32
        .seh_save_any_reg_px q8, 32
        .seh_endepilogue
        ret
        .seh_endproc
