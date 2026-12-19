#ifndef BAOS_KERNEL_TIMER_H
#define BAOS_KERNEL_TIMER_H

#include <stdint.h>
#include "../../boot/boot_info.h"

#define PIT_HZ          100U        /* PIT 时钟中断频率(100 Hz = 10 ms/次) */

/* 安装中断门、重映射 8259A PIC 并启动 8254 PIT(IRQ0, 100 Hz) */
void     timer_init(const kernel_params_t *params);
uint64_t timer_ticks(void);         /* 自启动以来的 PIT 中断次数 */
uint64_t timer_uptime_ms(void);     /* 自启动以来的毫秒数 */
void     timer_sleep_ms(uint64_t ms);

#endif /* BAOS_KERNEL_TIMER_H */
