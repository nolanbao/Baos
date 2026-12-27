#include "mm.h"
#include "../syscall/syscall.h"

/* ---------------------------------------------------------------
 * baos kernel —— 物理页分配器 + 基于系统调用的内核堆
 *
 * 内存来源:
 *   只接管最终内存图中 4GB 恒等映射内的 EfiConventionalMemory(7)。
 *   EfiLoaderCode/Data(1/2) 存放 params/mmap/GDT/Setup 镜像,
 *   EfiBootServicesData(4) 存放当前页表/TSS/内核栈,均不接管。
 *
 * 空闲页管理:
 *   以按地址升序排列的空闲区间数组管理,分配时从高端向下切分,
 *   释放时插回并合并相邻区间,供 SYS_MALLOC / SYS_FREE 复用。
 *
 * 内核堆(kmalloc/kfree):
 *   通过内联汇编 int 0x80 调用 SYS_MALLOC(RW) / SYS_FREE,
 *   分配 4KB 对齐的物理页(天然满足 16 字节对齐),不维护独立的堆元数据。
 * --------------------------------------------------------------- */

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

/* 4GB 恒等映射内的空闲物理区间,始终按 start 升序且无相邻重叠 */
#define MM_MAX_REGIONS  256
typedef struct {
    UINT64 start;
    UINT64 end;             /* 空闲区间右端(不含) */
} mm_region_t;

static mm_region_t            g_regions[MM_MAX_REGIONS];
static UINT64                 g_region_count;

static void mm_sort_regions(void)
{
    for (UINT64 i = 1; i < g_region_count; i++) {
        mm_region_t key = g_regions[i];
        UINT64 j = i;
        while (j > 0 && g_regions[j - 1].start > key.start) {
            g_regions[j] = g_regions[j - 1];
            j--;
        }
        g_regions[j] = key;
    }
}

/* 从空闲区间表中扣除一段已被启动阶段占用的物理地址。 */
static void mm_reserve_range(UINT64 start, UINT64 end)
{
    if (start >= end || g_region_count == 0) return;
    start &= ~4095ULL;
    if (end > IDENTITY_MAP_LIMIT) end = IDENTITY_MAP_LIMIT;
    if (end > ~(UINT64)0 - 4095ULL)
        end = ~(UINT64)0;
    else
        end = (end + 4095ULL) & ~4095ULL;

    mm_region_t kept[MM_MAX_REGIONS];
    UINT64 kept_count = 0;
    for (UINT64 i = 0; i < g_region_count; i++) {
        mm_region_t r = g_regions[i];
        if (r.end <= start || r.start >= end) {
            if (kept_count < MM_MAX_REGIONS) kept[kept_count++] = r;
            continue;
        }
        if (r.start < start && kept_count < MM_MAX_REGIONS)
            kept[kept_count++] = (mm_region_t){ r.start, start };
        if (r.end > end && kept_count < MM_MAX_REGIONS)
            kept[kept_count++] = (mm_region_t){ end, r.end };
    }
    for (UINT64 i = 0; i < kept_count; i++) g_regions[i] = kept[i];
    g_region_count = kept_count;
}

void mm_init(const kernel_params_t *params)
{
    g_region_count  = 0;

    if (!params || !params->mmap_phys ||
        params->mmap_desc_size < sizeof(efi_mem_desc_t))
        return;

    /* 登记 4GB 恒等映射内的空闲段,供 syscall 2 从高端向下分配物理页 */
    for (UINT64 i = 0; i < params->mmap_entries && g_region_count < MM_MAX_REGIONS; i++) {
        const efi_mem_desc_t *md = (const efi_mem_desc_t *)
            (params->mmap_phys + i * params->mmap_desc_size);
        if (md->type != EFI_CONVENTIONAL_MEMORY || md->num_pages == 0)
            continue;

        UINT64 start = md->phys_start;
        if (md->num_pages > (~(UINT64)0 - md->phys_start) / 4096ULL)
            continue;
        UINT64 end   = md->phys_start + md->num_pages * 4096ULL;
        if (start >= IDENTITY_MAP_LIMIT) continue;
        if (end > IDENTITY_MAP_LIMIT) end = IDENTITY_MAP_LIMIT;
        if (start >= end) continue;

        g_regions[g_region_count].start = start;
        g_regions[g_region_count].end   = end;
        g_region_count++;
    }

    mm_sort_regions();
    if (params->kernel_start < params->kernel_end)
        mm_reserve_range(params->kernel_start, params->kernel_end);
}

/* 释放一段连续物理页:插入升序空闲区间表,并合并前后相邻区间 */
void mm_free_pages(uint64_t start, size_t pages)
{
    if (g_region_count == 0 || pages == 0 || (start & 4095ULL) != 0) return;
    UINT64 end = start + (UINT64)pages * 4096ULL;
    if (end <= start) return;

    UINT64 i = 0;
    while (i < g_region_count && g_regions[i].end < start) i++;
    if (i > 0 && g_regions[i - 1].end == start) {
        i--;
        start = g_regions[i].start;
    }
    while (i < g_region_count && g_regions[i].start <= end) {
        if (g_regions[i].start > end) break;
        if (g_regions[i].end > end) end = g_regions[i].end;
        for (UINT64 j = i + 1; j < g_region_count; j++)
            g_regions[j - 1] = g_regions[j];
        g_region_count--;
    }

    if (g_region_count >= MM_MAX_REGIONS) return;
    for (UINT64 j = g_region_count; j > i; j--)
        g_regions[j] = g_regions[j - 1];
    g_regions[i].start = start;
    g_regions[i].end   = end;
    g_region_count++;
}

uint64_t mm_alloc_pages(size_t pages)
{
    if (g_region_count == 0 || pages == 0) return 0;
    UINT64 bytes = (UINT64)pages * 4096ULL;

    /* 优先从最高的空闲区间向下分配 */
    for (UINT64 i = g_region_count; i > 0; i--) {
        mm_region_t *r = &g_regions[i - 1];
        if (r->end - r->start < bytes) continue;

        UINT64 cand = (r->end - bytes) & ~4095ULL;
        r->end = cand;
        if (r->start == r->end) {
            for (UINT64 j = i; j < g_region_count; j++)
                g_regions[j - 1] = g_regions[j];
            g_region_count--;
        }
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

/* 内核内存释放:内联汇编调用系统调用 3(SYS_FREE) */
void kfree(void *ptr)
{
    uint64_t ret;
    __asm__ volatile (
        "int $0x80"
        : "=a"(ret)
        : "a"((uint64_t)SYS_FREE),
          "D"((uint64_t)ptr)
        : "memory"
    );
    (void)ret;
}
