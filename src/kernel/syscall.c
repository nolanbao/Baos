#include "syscall.h"
#include "io.h"

/* ---------------------------------------------------------------
 * baos kernel —— 系统调用(int 0x80)
 *
 * 调用约定:
 *   rax = 系统调用号
 *   rdi = 参数 1(如 write 的目标地址)
 *   rsi = 参数 2(如 write 的源数据地址)
 *   rdx = 参数 3(如 write 的字节数)
 *   返回值写入 rax
 * --------------------------------------------------------------- */

typedef struct {
    uint16_t offset_lo;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  attr;              /* 0xEE: Present, DPL=3, 64-bit 中断门 */
    uint16_t offset_mid;
    uint32_t offset_hi;
    uint32_t reserved;
} syscall_idt_gate_t;

extern void isr_syscall(void);

static void syscall_set_gate(uint8_t vec, void (*handler)(void))
{
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) idtr;
    syscall_idt_gate_t *idt;
    uint64_t addr = (uint64_t)handler;

    __asm__ volatile ("sidt %0" : "=m"(idtr));
    if (vec > (idtr.limit / sizeof(syscall_idt_gate_t))) return;

    idt = (syscall_idt_gate_t *)idtr.base;
    idt[vec].offset_lo  = (uint16_t)(addr & 0xFFFF);
    idt[vec].selector   = 0x38;         /* Setup 追加的内核 64 位代码段 */
    idt[vec].ist        = 0;
    idt[vec].attr       = 0xEE;         /* P=1, DPL=3, Type=14(中断门)  */
    idt[vec].offset_mid = (uint16_t)((addr >> 16) & 0xFFFF);
    idt[vec].offset_hi  = (uint32_t)(addr >> 32);
    idt[vec].reserved   = 0;
}

/* 系统调用 1: write —— 写入控制台缓冲区时渲染到屏幕,否则拷贝内存(类似 memcpy) */
static uint64_t sys_write(uint64_t dst, uint64_t src, uint64_t len)
{
    if (dst == (uint64_t)io_console_buf()) {
        return io_console_write((const void *)src, len);
    }
    if (!dst || !src) return (uint64_t)-1;

    uint64_t written = len;
    if (len > 0) {
        __asm__ volatile (
            "rep movsb"
            : "+D"(dst), "+S"(src), "+c"(len)
            :
            : "memory"
        );
    }
    return written;
}

uint64_t syscall_dispatch(uint64_t num, uint64_t arg1, uint64_t arg2, uint64_t arg3)
{
    switch (num) {
    case SYS_WRITE:
        return sys_write(arg1, arg2, arg3);
    default:
        return (uint64_t)-1;        /* 未知系统调用 */
    }
}

void syscall_init(const kernel_params_t *params)
{
    (void)params;
    syscall_set_gate(SYSCALL_VECTOR, isr_syscall);
}
