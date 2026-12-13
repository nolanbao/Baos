.section .text
.globl kernel_entry
.type kernel_entry, @function
kernel_entry:
    /* Setup 已加载好新 GDT(含数据段选择子)与页表,
     * 这里只需确保 FS/GS 基址为 0,随后进入 C 入口 */
    xor %ax, %ax
    mov %ax, %fs
    mov %ax, %gs
    jmp kmain
.size kernel_entry, . - kernel_entry

.section .note.GNU-stack,"",@progbits
