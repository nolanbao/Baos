#ifndef BAOS_KERNEL_SYSCALL_H
#define BAOS_KERNEL_SYSCALL_H

#include <stdint.h>
#include "../boot/boot_info.h"

#define SYS_WRITE       1U          /* rax = 1: 内存写入(类似 memcpy) */
#define SYSCALL_VECTOR  0x80        /* int 0x80 系统调用入口向量       */

void     syscall_init(const kernel_params_t *params);
uint64_t syscall_dispatch(uint64_t num, uint64_t arg1, uint64_t arg2, uint64_t arg3);

#endif /* BAOS_KERNEL_SYSCALL_H */
