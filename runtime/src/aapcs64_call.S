.text
.align 2
.global rottr_call_aapcs64
.type rottr_call_aapcs64, %function
rottr_call_aapcs64:
    stp x29, x30, [sp, #-64]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp x23, x24, [sp, #48]

    mov x19, x0
    mov x20, x1
    mov x21, x2
    mov x22, x3
    mov x23, x4

    lsl x9, x23, #3
    add x9, x9, #15
    and x9, x9, #-16
    sub sp, sp, x9

    mov x10, #0
.Lcopy_stack_args:
    cmp x10, x23
    b.hs .Lload_call_args
    ldr x11, [x22, x10, lsl #3]
    str x11, [sp, x10, lsl #3]
    add x10, x10, #1
    b .Lcopy_stack_args

.Lload_call_args:
    ldp x0, x1, [x20]
    ldp x2, x3, [x20, #16]
    ldp x4, x5, [x20, #32]
    ldp x6, x7, [x20, #48]

    ldp d0, d1, [x21]
    ldp d2, d3, [x21, #16]
    ldp d4, d5, [x21, #32]
    ldp d6, d7, [x21, #48]

    blr x19

    mov sp, x29
    ldp x23, x24, [sp, #48]
    ldp x21, x22, [sp, #32]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #64
    ret
.size rottr_call_aapcs64, .-rottr_call_aapcs64
