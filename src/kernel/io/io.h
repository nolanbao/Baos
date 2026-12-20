#ifndef BAOS_KERNEL_IO_H
#define BAOS_KERNEL_IO_H

#include <stdint.h>
#include <stddef.h>
#include "../../boot/boot_info.h"

/* 根据交接参数初始化 GOP 帧缓冲控制台(清屏并复位光标) */
void io_init(const kernel_params_t *params);

/* 内核格式化输出:支持 %s %c %d %u %x %lx %lu %% */
void kprintf(const char *fmt, ...);

/* 从键盘环形缓冲区读取一行输入到 buf(最多 size-1 个字符 + '\0'),支持退格与回显 */
char *kgets(char *buf, size_t size);

/* 键盘中断入口(由 IRQ1 调用):将用户按键扫描码转换后直接写入环形缓冲区 */
void io_kbd_irq_handler(void);

/* 控制台系统调用接口:io_console_buf() 返回控制台缓冲区地址,
 * 向该地址调用 SYS_WRITE 会将源数据渲染到 GOP 帧缓冲 */
void       *io_console_buf(void);
uint64_t    io_console_write(const void *src, uint64_t len);

/* x86 端口 I/O */
static inline UINT8 inb(UINT16 port)
{
    UINT8 v;
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void outb(UINT8 val, UINT16 port)
{
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline void outw(UINT16 val, UINT16 port)
{
    __asm__ volatile ("outw %0, %1" : : "a"(val), "Nd"(port));
}

static inline UINT32 inl(UINT16 port)
{
    UINT32 v;
    __asm__ volatile ("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

#endif /* BAOS_KERNEL_IO_H */
