.section .text
.globl kernel_entry
.type kernel_entry, @function
kernel_entry:
    /* Setup 已加载好新 GDT(含数据段选择子)与页表。
     * 入口栈由 Setup 对齐到 16 字节边界，call 会把 kmain 的入口栈调整为
     * SysV ABI 要求的 RSP % 16 == 8。 */
    xor %ax, %ax
    mov %ax, %fs
    mov %ax, %gs
    call kmain
    ud2                         /* kmain 应该不会返回 */
.size kernel_entry, . - kernel_entry

/* ---------------------------------------------------------------
 * 中断入口桩
 *
 * CPU 在进入中断时可能已经压入错误码，而且中断发生位置的栈对齐不固定。
 * 每个桩都会保存 caller-saved 寄存器，动态对齐后再调用 C 代码，并在返回
 * 前恢复原栈。带错误码的异常在 iretq 前额外丢弃 CPU 压入的 8 字节错误码。
 * --------------------------------------------------------------- */
.macro ISR_PROLOGUE
    push %rax
    push %rdi
    push %rsi
    push %rdx
    push %rcx
    push %r8
    push %r9
    push %r10
    push %r11
    mov %rsp, %r11
    and $-16, %rsp
    sub $16, %rsp
    mov %r11, 8(%rsp)
.endm

.macro ISR_EPILOGUE
    mov 8(%rsp), %rsp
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
.endm

.macro ISR_EPILOGUE_ERROR
    mov 8(%rsp), %rsp
    pop %r11
    pop %r10
    pop %r9
    pop %r8
    pop %rcx
    pop %rdx
    pop %rsi
    pop %rdi
    pop %rax
    add $8, %rsp
    iretq
.endm

.macro ISR_STUB_NOERR name, vec
.globl \name
.type \name, @function
\name:
    ISR_PROLOGUE
    mov $\vec, %rdi
    call isr_dispatch
    ISR_EPILOGUE
.size \name, . - \name
.endm

.macro ISR_STUB_ERR name, vec
.globl \name
.type \name, @function
\name:
    ISR_PROLOGUE
    mov $\vec, %rdi
    call isr_dispatch
    ISR_EPILOGUE_ERROR
.size \name, . - \name
.endm

ISR_STUB_NOERR isr_irq0, 0x20
ISR_STUB_NOERR isr_irq1, 0x21
ISR_STUB_NOERR isr_lapic_timer, 0x30
ISR_STUB_NOERR isr_default, 0xFF

/* CPU 异常 8,10,11,12,13,14,17,21,29,30 会压入错误码。 */
ISR_STUB_NOERR isr_exception0,  0
ISR_STUB_NOERR isr_exception1,  1
ISR_STUB_NOERR isr_exception2,  2
ISR_STUB_NOERR isr_exception3,  3
ISR_STUB_NOERR isr_exception4,  4
ISR_STUB_NOERR isr_exception5,  5
ISR_STUB_NOERR isr_exception6,  6
ISR_STUB_NOERR isr_exception7,  7
ISR_STUB_ERR   isr_exception8,  8
ISR_STUB_NOERR isr_exception9,  9
ISR_STUB_ERR   isr_exception10, 10
ISR_STUB_ERR   isr_exception11, 11
ISR_STUB_ERR   isr_exception12, 12
ISR_STUB_ERR   isr_exception13, 13
ISR_STUB_ERR   isr_exception14, 14
ISR_STUB_NOERR isr_exception15, 15
ISR_STUB_NOERR isr_exception16, 16
ISR_STUB_ERR   isr_exception17, 17
ISR_STUB_NOERR isr_exception18, 18
ISR_STUB_NOERR isr_exception19, 19
ISR_STUB_NOERR isr_exception20, 20
ISR_STUB_ERR   isr_exception21, 21
ISR_STUB_NOERR isr_exception22, 22
ISR_STUB_NOERR isr_exception23, 23
ISR_STUB_NOERR isr_exception24, 24
ISR_STUB_NOERR isr_exception25, 25
ISR_STUB_NOERR isr_exception26, 26
ISR_STUB_NOERR isr_exception27, 27
ISR_STUB_NOERR isr_exception28, 28
ISR_STUB_ERR   isr_exception29, 29
ISR_STUB_ERR   isr_exception30, 30
ISR_STUB_NOERR isr_exception31, 31

.section .rodata
.align 8
.globl isr_exception_table
isr_exception_table:
    .quad isr_exception0,  isr_exception1,  isr_exception2,  isr_exception3
    .quad isr_exception4,  isr_exception5,  isr_exception6,  isr_exception7
    .quad isr_exception8,  isr_exception9,  isr_exception10, isr_exception11
    .quad isr_exception12, isr_exception13, isr_exception14, isr_exception15
    .quad isr_exception16, isr_exception17, isr_exception18, isr_exception19
    .quad isr_exception20, isr_exception21, isr_exception22, isr_exception23
    .quad isr_exception24, isr_exception25, isr_exception26, isr_exception27
    .quad isr_exception28, isr_exception29, isr_exception30, isr_exception31

.section .text
/* ---------------------------------------------------------------
 * 系统调用入口(int 0x80)
 *   rax=调用号, rdi/rsi/rdx=参数; 保留 rax 作为返回值,恢复其余寄存器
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
    mov %rsp, %r11
    and $-16, %rsp
    sub $16, %rsp
    mov %r11, 8(%rsp)

    /* rax 已是系统调用号(第 1 个参数),rdi/rsi/rdx 后移为第 2/3/4 个参数 */
    mov %rdx, %rcx
    mov %rsi, %rdx
    mov %rdi, %rsi
    mov %rax, %rdi
    call syscall_dispatch

    mov 8(%rsp), %rsp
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
