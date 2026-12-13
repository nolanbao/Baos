#ifndef BAOS_KERNEL_MM_H
#define BAOS_KERNEL_MM_H

#include <stdint.h>
#include <stddef.h>
#include "../boot/boot_info.h"

/* 根据最终内存图初始化物理页分配器与内核堆 */
void mm_init(const kernel_params_t *params);

/* 内核内存分配 / 释放(kmalloc 经 int 0x80 调用 SYS_MALLOC 分配 RW 页) */
void *kmalloc(size_t size);
void  kfree(void *ptr);

/* 供系统调用 malloc 使用:从空闲 RAM 分配 4KB 对齐的物理页 */
uint64_t mm_alloc_pages(size_t pages);

#endif /* BAOS_KERNEL_MM_H */
