#ifndef BAOS_KERNEL_MM_H
#define BAOS_KERNEL_MM_H

#include <stdint.h>
#include <stddef.h>
#include "../boot/boot_info.h"

/* 根据最终内存图初始化内核堆分配器(接管 4GB 恒等映射内的空闲 RAM) */
void mm_init(const kernel_params_t *params);

/* 16 字节对齐的内核内存分配 / 释放;失败返回 NULL */
void *kmalloc(size_t size);
void  kfree(void *ptr);

#endif /* BAOS_KERNEL_MM_H */
