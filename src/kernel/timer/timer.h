#ifndef BAOS_KERNEL_TIMER_H
#define BAOS_KERNEL_TIMER_H

#include <stdint.h>
#include "../../boot/boot_info.h"

#define PIT_HZ          100U        /* PIT 时钟中断频率(100 Hz = 10 ms/次) */

/* 安装中断门、重映射 8259A PIC、使能 APIC(若支持)并启动 8254 PIT(IRQ0, 100 Hz) */
void     timer_init(const kernel_params_t *params);
uint64_t timer_ticks(void);         /* 自启动以来的 PIT 中断次数 */
uint64_t timer_uptime_us(void);     /* 自启动以来的微秒数(TSC 校准,微秒精度) */
uint64_t timer_uptime_ms(void);     /* 自启动以来的毫秒数 */
int      timer_has_apic(void);      /* 当前是否启用 APIC(x2APIC/xAPIC) */

/* 微秒级睡眠:兼容 PIC 与 APIC 模式;若调用时关中断则退化为忙等 */
void     kusleep(uint64_t us);

#endif /* BAOS_KERNEL_TIMER_H */
