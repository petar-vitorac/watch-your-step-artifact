    .text
    .global update_target_loc
    .align 0x1000
update_target_loc:
    mov target_loc(%rip), %rax
    inc %rax
    mov %rax, target_loc(%rip)
    ret
update_target_loc_end:
    .space 0x1000-(update_target_loc_end-update_target_loc)

    .data
    .global target_loc
    .align 0x1000
    .space 0x1000/2
target_loc:
    .space 0x1000/2
