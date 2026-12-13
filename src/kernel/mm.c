#include "mm.h"

/* ---------------------------------------------------------------
 * baos kernel —— 物理空闲链表 + 边界标签(boundary-tag)堆分配器
 *
 * 内存来源:
 *   只接管最终内存图中 4GB 恒等映射内的 EfiConventionalMemory(7)。
 *   EfiLoaderCode/Data(1/2) 存放 params/mmap/GDT/Setup 镜像,
 *   EfiBootServicesData(4) 存放当前页表/TSS/内核栈,均不接管。
 * --------------------------------------------------------------- */

#define EFI_LOADER_CODE           1
#define EFI_LOADER_DATA           2
#define EFI_CONVENTIONAL_MEMORY   7

#define IDENTITY_MAP_LIMIT        0x100000000ULL   /* 4 GB */
#define MIN_SPLIT                 64               /* 小于该余量不切割 */
#define HEAP_ALIGN                16

#define BLOCK_MAGIC_ALLOC         0xBA051001U
#define BLOCK_MAGIC_FREE          0xBA05F001U

typedef struct {
    UINT32  type;
    UINT32  pad;
    UINT64  phys_start;
    UINT64  virt_start;
    UINT64  num_pages;
    UINT64  attr;
} efi_mem_desc_t;

typedef struct heap_block {
    size_t           size;          /* 可用载荷字节数(不含头部) */
    UINT32           magic;         /* BLOCK_MAGIC_ALLOC / BLOCK_MAGIC_FREE */
    UINT32           pad;
    struct heap_block *prev_free;   /* 按地址升序的空闲链表 */
    struct heap_block *next_free;
} heap_block_t;

static const kernel_params_t *g_mm_params;
static heap_block_t          *g_free_list;
static UINT64                 g_total_free;
static UINT64                 g_total_used;
static UINT64                 g_mmap_cursor;

static size_t align_up(size_t v, size_t a)
{
    return (v + a - 1) & ~(a - 1);
}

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

/* 从剩余内存图中接管下一个可用的连续空闲段 */
static int take_next_region(size_t min_size, UINT64 *out_start, UINT64 *out_end)
{
    const kernel_params_t *kp = g_mm_params;

    for (UINT64 i = g_mmap_cursor; i < kp->mmap_entries; i++) {
        const efi_mem_desc_t *md = (const efi_mem_desc_t *)
            (kp->mmap_phys + i * kp->mmap_desc_size);
        g_mmap_cursor = i + 1;

        if (md->type != EFI_CONVENTIONAL_MEMORY)
            continue;

        UINT64 ms = align_up(md->phys_start, HEAP_ALIGN);
        UINT64 me = md->phys_start + md->num_pages * 4096ULL;
        if (ms >= IDENTITY_MAP_LIMIT) continue;
        if (me > IDENTITY_MAP_LIMIT) me = IDENTITY_MAP_LIMIT;
        if (me - ms < sizeof(heap_block_t) + min_size) continue;

        /* 段内若包含 Loader 区域或内核栈,跳过该段 */
        if (range_overlaps_loader(kp, ms, me)) continue;

        *out_start = ms;
        *out_end   = me;
        return 1;
    }
    return 0;
}

static void free_list_insert(heap_block_t *blk)
{
    heap_block_t **link = &g_free_list;
    while (*link && *link < blk) {
        link = &(*link)->next_free;
    }
    blk->prev_free = (*link) ? (*link)->prev_free : NULL;
    blk->next_free = *link;
    if (blk->prev_free) blk->prev_free->next_free = blk;
    if (*link) (*link)->prev_free = blk;
    *link = blk;
}

static void free_list_remove(heap_block_t *blk)
{
    if (blk->prev_free) blk->prev_free->next_free = blk->next_free;
    else                g_free_list = blk->next_free;
    if (blk->next_free) blk->next_free->prev_free = blk->prev_free;
    blk->prev_free = blk->next_free = NULL;
}

void mm_init(const kernel_params_t *params)
{
    g_mm_params   = params;
    g_free_list   = NULL;
    g_total_free  = 0;
    g_total_used  = 0;
    g_mmap_cursor = 0;
}

void *kmalloc(size_t size)
{
    if (size == 0) return NULL;
    size = align_up(size, HEAP_ALIGN);

    for (;;) {
        heap_block_t *blk;
        for (blk = g_free_list; blk; blk = blk->next_free) {
            if (blk->magic == BLOCK_MAGIC_FREE && blk->size >= size)
                break;
        }

        if (!blk) {
            /* 空闲链表没有足够大的块:从最终内存图接管一段新区域 */
            UINT64 start, end;
            if (!take_next_region(size, &start, &end))
                return NULL;

            blk = (heap_block_t *)(uintptr_t)start;
            blk->size  = (size_t)(end - start - sizeof(heap_block_t));
            blk->magic = BLOCK_MAGIC_FREE;
            blk->prev_free = blk->next_free = NULL;
            free_list_insert(blk);
            g_total_free += blk->size;
            continue;
        }

        free_list_remove(blk);
        g_total_free -= blk->size;

        /* 尾部切割出新的空闲块 */
        if (blk->size >= size + sizeof(heap_block_t) + MIN_SPLIT) {
            heap_block_t *rest = (heap_block_t *)((UINT8 *)(blk + 1) + size);
            rest->size  = blk->size - size - sizeof(heap_block_t);
            rest->magic = BLOCK_MAGIC_FREE;
            rest->prev_free = rest->next_free = NULL;
            free_list_insert(rest);
            g_total_free += rest->size;
            blk->size = size;
        }

        blk->magic = BLOCK_MAGIC_ALLOC;
        g_total_used += blk->size;
        return (void *)(blk + 1);
    }
}

void kfree(void *ptr)
{
    if (!ptr) return;

    heap_block_t *blk = ((heap_block_t *)ptr) - 1;
    if (blk->magic != BLOCK_MAGIC_ALLOC) {
        /* 重复释放或非法指针:忽略,避免破坏堆链表 */
        return;
    }

    blk->magic = BLOCK_MAGIC_FREE;
    g_total_used -= blk->size;
    g_total_free += blk->size;
    free_list_insert(blk);

    /* 向后合并(地址相邻的下一个空闲块) */
    if (blk->next_free &&
        (UINT8 *)(blk + 1) + blk->size == (UINT8 *)blk->next_free) {
        heap_block_t *next = blk->next_free;
        free_list_remove(next);
        g_total_free -= next->size;
        blk->size += sizeof(heap_block_t) + next->size;
        g_total_free += blk->size;
        next->magic = 0;
    }

    /* 向前合并(地址相邻的上一个空闲块) */
    if (blk->prev_free &&
        (UINT8 *)(blk->prev_free + 1) + blk->prev_free->size == (UINT8 *)blk) {
        heap_block_t *prev = blk->prev_free;
        free_list_remove(blk);
        g_total_free -= prev->size;
        prev->size += sizeof(heap_block_t) + blk->size;
        g_total_free += prev->size;
        blk->magic = 0;
    }
}
