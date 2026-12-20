#ifndef BAOS_KERNEL_SYSCALL_H
#define BAOS_KERNEL_SYSCALL_H

#include <stdint.h>
#include "../../boot/boot_info.h"

#define SYS_POWER_OFF   0U          /* rax = 0: 立即断电(ACPI S5, 无参数) */
#define SYS_WRITE       1U          /* rax = 1: 内存写入(类似 memcpy),返回写入字节数 */
#define SYS_MALLOC      2U          /* rax = 2: 分配内存(rdi=大小, rsi=RWX权限, 禁止 W+X) */
#define SYS_FREE        3U          /* rax = 3: 释放内存(rdi=malloc 首地址),返回释放页数 */
#define SYS_USLEEP      4U          /* rax = 4: 微秒级睡眠(rdi=us, 兼容 PIC/APIC),返回 0 */
/* 统一约定:除上述成功语义外,任何失败均返回 0 */

/* malloc 的 rsi 权限位 */
#define PROT_READ       1U          /* R = 1 */
#define PROT_WRITE      2U          /* W = 2 */
#define PROT_EXEC       4U          /* X = 4 */
#define SYSCALL_VECTOR  0x80        /* int 0x80 系统调用入口向量       */

void     syscall_init(const kernel_params_t *params);
uint64_t syscall_dispatch(uint64_t num, uint64_t arg1, uint64_t arg2, uint64_t arg3);

#endif /* BAOS_KERNEL_SYSCALL_H */
