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

/* ---------------------------------------------------------------
 * 中断入口桩:保存 SysV caller-saved 寄存器,传向量号给 isr_dispatch
 * --------------------------------------------------------------- */
.macro ISR_STUB name, vec
.globl \name
.type \name, @function
\name:
    push %rax
    push %rdi
    push %rsi
    push %rdx
    push %rcx
    push %r8
    push %r9
    push %r10
    push %r11
    mov $\vec, %rdi
    call isr_dispatch
    pop %r11
    pop %r10
    pop %r9
    pop %r8
    pop %rcx
    pop %rdx
    pop %rsi
    pop %rdi
    pop %rax
    iretq
.size \name, . - \name
.endm

ISR_STUB isr_irq0, 0x20
ISR_STUB isr_irq1, 0x21
ISR_STUB isr_lapic_timer, 0x30
ISR_STUB isr_default, 0xFF

/* ---------------------------------------------------------------
 * 系统调用入口(int 0x80):
 *   rax=调用号, rdi/rsi/rdx=参数; 保留 rax 作为返回值, 恢复其余寄存器
 * --------------------------------------------------------------- */
.globl isr_syscall
.type isr_syscall, @function
isr_syscall:
    push %rdi
    push %rsi
    push %rdx
    push %rcx
    push %r8
    push %r9
    push %r10
    push %r11
    /* rax 已是系统调用号(第 1 个参数),rdi/rsi/rdx 后移为第 2/3/4 个参数 */
    mov %rdx, %rcx
    mov %rsi, %rdx
    mov %rdi, %rsi
    mov %rax, %rdi
    call syscall_dispatch
    pop %r11
    pop %r10
    pop %r9
    pop %r8
    pop %rcx
    pop %rdx
    pop %rsi
    pop %rdi
    iretq
.size isr_syscall, . - isr_syscall

.section .note.GNU-stack,"",@progbits
