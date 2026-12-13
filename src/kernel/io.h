#ifndef BAOS_KERNEL_IO_H
#define BAOS_KERNEL_IO_H

#include <stdint.h>
#include "../boot/boot_info.h"

/* 根据交接参数初始化 GOP 帧缓冲控制台(清屏并复位光标) */
void io_init(const kernel_params_t *params);

/* 内核格式化输出:支持 %s %c %d %u %x %lx %lu %% */
void kprintf(const char *fmt, ...);

#endif /* BAOS_KERNEL_IO_H */
