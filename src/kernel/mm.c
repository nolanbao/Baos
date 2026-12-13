#include "mm.h"
#include "syscall.h"

/* ---------------------------------------------------------------
 * baos kernel —— 物理页分配器 + 基于系统调用 2 的内核堆
 *
 * 内存来源:
 *   只接管最终内存图中 4GB 恒等映射内的 EfiConventionalMemory(7)。
 *   EfiLoaderCode/Data(1/2) 存放 params/mmap/GDT/Setup 镜像,
 *   EfiBootServicesData(4) 存放当前页表/TSS/内核栈,均不接管。
 *
 * 内核堆(kmalloc):
 *   直接通过内联汇编 int 0x80 调用 SYS_MALLOC(PROT_READ | PROT_WRITE)
 *   分配 4KB 对齐的物理页(天然满足 16 字节对齐),不再维护独立的堆元数据。
 * --------------------------------------------------------------- */

#define EFI_LOADER_CODE           1
#define EFI_LOADER_DATA           2
#define EFI_CONVENTIONAL_MEMORY   7

#define IDENTITY_MAP_LIMIT        0x100000000ULL   /* 4 GB */

typedef struct {
    UINT32  type;
    UINT32  pad;
    UINT64  phys_start;
    UINT64  virt_start;
    UINT64  num_pages;
    UINT64  attr;
} efi_mem_desc_t;

static const kernel_params_t *g_mm_params;

/* 4GB 恒等映射内的空闲物理段,按地址升序登记 */
#define MM_MAX_REGIONS  32
typedef struct {
    UINT64 start;
    UINT64 top;             /* 当前空闲上界(不含),向下分配 */
} mm_region_t;

static mm_region_t            g_regions[MM_MAX_REGIONS];
static UINT64                 g_region_count;

static int range_overlaps_loader(const kernel_params_t *kp, UINT64 start, UINT64 end)
{
    /* EfiLoaderCode/Data 段(含 params、最终内存图、GDT、Setup 镜像) */
    for (UINT64 i = 0; i < kp->mmap_entries; i++) {
        const efi_mem_desc_t *md = (const efi_mem_desc_t *)
            (kp->mmap_phys + i * kp->mmap_desc_size);
        if (md->type != EFI_LOADER_CODE && md->type != EFI_LOADER_DATA)
            continue;
        UINT64 ms = md->phys_start;
        UINT64 me = ms + md->num_pages * 4096ULL;
        if (ms >= IDENTITY_MAP_LIMIT) continue;
        if (me > IDENTITY_MAP_LIMIT) me = IDENTITY_MAP_LIMIT;
        if (start < me && end > ms) return 1;
    }

    /* 当前正在运行的内核栈(kernel_stack_top 向下 32KB) */
    if (kp->kernel_stack_top >= 32 * 1024) {
        UINT64 s = kp->kernel_stack_top - 32 * 1024;
        UINT64 e = kp->kernel_stack_top + 4096;
        if (start < e && end > s) return 1;
    }
    return 0;
}

void mm_init(const kernel_params_t *params)
{
    g_mm_params     = params;
    g_region_count  = 0;

    /* 登记 4GB 恒等映射内的空闲段,供 syscall 2 从高端向下分配物理页 */
    for (UINT64 i = 0; i < params->mmap_entries && g_region_count < MM_MAX_REGIONS; i++) {
        const efi_mem_desc_t *md = (const efi_mem_desc_t *)
            (params->mmap_phys + i * params->mmap_desc_size);
        if (md->type != EFI_CONVENTIONAL_MEMORY || md->num_pages == 0)
            continue;

        UINT64 start = md->phys_start;
        UINT64 end   = md->phys_start + md->num_pages * 4096ULL;
        if (start >= IDENTITY_MAP_LIMIT) continue;
        if (end > IDENTITY_MAP_LIMIT) end = IDENTITY_MAP_LIMIT;
        if (start >= end) continue;

        g_regions[g_region_count].start = start;
        g_regions[g_region_count].top   = end;
        g_region_count++;
    }
}

uint64_t mm_alloc_pages(size_t pages)
{
    const kernel_params_t *kp = g_mm_params;
    if (!kp || pages == 0) return 0;
    UINT64 bytes = (UINT64)pages * 4096ULL;

    /* 优先从最高的段向下分配 */
    for (UINT64 i = g_region_count; i > 0; i--) {
        mm_region_t *r = &g_regions[i - 1];
        if (r->top - r->start < bytes) continue;

        UINT64 cand = (r->top - bytes) & ~4095ULL;
        if (cand < r->start) continue;
        if (range_overlaps_loader(kp, cand, r->top)) continue;

        r->top = cand;
        return cand;
    }
    return 0;
}

/* 内核内存分配:内联汇编调用系统调用 2(SYS_MALLOC),按 RW 权限分配 */
void *kmalloc(size_t size)
{
    uint64_t ret;
    __asm__ volatile (
        "int $0x80"
        : "=a"(ret)
        : "a"((uint64_t)SYS_MALLOC),
          "D"((uint64_t)size),
          "S"((uint64_t)(PROT_READ | PROT_WRITE))
        : "memory"
    );
    return (void *)(uintptr_t)ret;
}

/* SYS_MALLOC 分配的物理页暂无回收系统调用,重复释放/空指针均安全忽略 */
void kfree(void *ptr)
{
    (void)ptr;
}
