#include "syscall.h"
#include "../io/io.h"
#include "../mm/mm.h"
#include "../timer/timer.h"
#include "../../boot/boot_info.h"
#include "../../boot/acpi.h"

static uint64_t g_pm1a_cnt_blk;
static uint64_t g_pm1b_cnt_blk;
static uint8_t  g_pm1_cnt_bytes;
static uint16_t g_slp_typ_s5;
static uint32_t g_smi_cmd;
static uint8_t  g_acpi_enable;

/* 从 DSDT 的 AML 字节码中查找 Name(\_S5_, Package { SLP_TYPa, ... })
 * 兼容单/多字节 PkgLength,以及整数常量前的 BytePrefix(0x0A)/WordPrefix(0x0B) */
static uint16_t acpi_find_s5_type(uint64_t dsdt_addr)
{
    if (!dsdt_addr) return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)dsdt_addr;
    if (p[0] != 'D' || p[1] != 'S' || p[2] != 'D' || p[3] != 'T') return 0;

    uint32_t len = *(const uint32_t *)(p + 4);
    if (len < sizeof(acpi_sdt_header_t) || len > 0x100000 ||
        !acpi_checksum_ok(p, len)) return 0;
    for (uint32_t i = 0; i + 4 < len; i++) {
        if (p[i] == '_' && p[i+1] == 'S' && p[i+2] == '5' && p[i+3] == '_') {
            uint32_t j = i + 4;
            if (j >= len) continue;
            if (p[j] == 0x08) j++;          /* NameOp */
            if (j >= len || p[j] != 0x12) continue; /* PackageOp */
            j++;
            /* 跳过 PkgLength(1~4 字节,首字节高 2 位表示后续字节数) */
            if (j >= len) continue;
            uint8_t pkg_len = p[j];
            uint32_t pkg_bytes = 1 + (pkg_len >> 6);
            if (pkg_bytes > len - j) continue;
            j += pkg_bytes;
            if (j >= len || p[j] != 0x02) continue; /* NumElements = 2 */
            j++;
            if (j >= len) continue;
            if (p[j] == 0x0A) j++;          /* BytePrefix */
            else if (p[j] == 0x0B) j += 2;  /* WordPrefix */
            if (j < len && p[j] <= 7) return (uint16_t)p[j];
        }
    }
    return 0;
}

static void acpi_init_poweroff(uint64_t rsdp_addr, uint64_t acpi1_rsdp)
{
    g_pm1a_cnt_blk  = 0;
    g_pm1b_cnt_blk  = 0;
    g_pm1_cnt_bytes = 0;
    g_slp_typ_s5    = 0;
    g_smi_cmd       = 0;
    g_acpi_enable   = 0;

    const acpi_fadt_t *f = (const acpi_fadt_t *)acpi_find_table(rsdp_addr, "FACP");
    if (!f && acpi1_rsdp != rsdp_addr)
        f = (const acpi_fadt_t *)acpi_find_table(acpi1_rsdp, "FACP");
    if (!f || f->header.length < __builtin_offsetof(acpi_fadt_t, pm1a_cnt_blk) +
              sizeof(f->pm1a_cnt_blk)) return;

    uint64_t dsdt = f->dsdt;
    if (f->header.length >= sizeof(acpi_fadt_t) && f->x_dsdt)
        dsdt = f->x_dsdt;
    if (dsdt > 0xFFFFFFFFULL) dsdt = 0;
    g_slp_typ_s5 = acpi_find_s5_type(dsdt);

    /* 若芯片组仍处于 Legacy 模式(SCI_EN=0),记录 SMI_CMD/ACPI_ENABLE 供关机前切换 */
    if (f->smi_cmd && f->acpi_enable) {
        g_smi_cmd     = f->smi_cmd;
        g_acpi_enable = f->acpi_enable;
    }

    if (f->header.length >= sizeof(acpi_fadt_t) &&
        f->x_pm1a_cnt_blk[0] == 1 /* System I/O */) {
        uint64_t addr;
        __builtin_memcpy(&addr, &f->x_pm1a_cnt_blk[4], sizeof(addr));
        if (addr && addr <= 0xFFFFULL) {
            g_pm1a_cnt_blk  = addr;
            g_pm1_cnt_bytes = (uint8_t)(f->x_pm1a_cnt_blk[1] / 8);
            if (f->x_pm1b_cnt_blk[0] == 1)
                __builtin_memcpy(&g_pm1b_cnt_blk, &f->x_pm1b_cnt_blk[4], sizeof(uint64_t));
            return;
        }
    }
    if (f->pm1a_cnt_blk) {
        g_pm1a_cnt_blk  = f->pm1a_cnt_blk;
        g_pm1b_cnt_blk  = f->pm1b_cnt_blk;
        g_pm1_cnt_bytes = 2;
    }
}

/* 系统调用 0: poweroff —— 通过 ACPI S5 立即断电(无参数) */
__attribute__((noreturn))
static uint64_t sys_poweroff(void)
{
    if (g_pm1a_cnt_blk) {
        /* 若固件尚未启用 ACPI 模式,写 SMI_CMD 触发 ACPI_ENABLE 切换 */
        if (g_smi_cmd && g_acpi_enable) {
            outb(g_acpi_enable, (uint16_t)g_smi_cmd);
            for (int i = 0; i < 100000; i++) __asm__ volatile ("pause");
        }
        /* ACPI PM1 Control: (SLP_TYPa << 10) | SLP_EN(1 << 13);规范要求同时写 PM1a/PM1b */
        uint16_t val = (uint16_t)((g_slp_typ_s5 << 10) | ACPI_PM1_SLP_EN);
        outw(val, (uint16_t)g_pm1a_cnt_blk);
        if (g_pm1b_cnt_blk)
            outw(val, (uint16_t)g_pm1b_cnt_blk);
    }
    for (;;) __asm__ volatile ("cli; hlt");
}

/* ---------------------------------------------------------------
 * baos kernel —— 系统调用(int 0x80)
 *
 * 调用约定:
 *   rax = 系统调用号
 *   rdi = 参数 1(如 write 的目标地址)
 *   rsi = 参数 2(如 write 的源数据地址)
 *   rdx = 参数 3(如 write 的字节数)
 *   返回值写入 rax
 * --------------------------------------------------------------- */

typedef struct {
    uint16_t offset_lo;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  attr;              /* 0xEE: Present, DPL=3, 64-bit 中断门 */
    uint16_t offset_mid;
    uint32_t offset_hi;
    uint32_t reserved;
} syscall_idt_gate_t;

extern void isr_syscall(void);

static void syscall_set_gate(const kernel_params_t *params,
                             uint8_t vec, void (*handler)(void))
{
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) idtr;
    syscall_idt_gate_t *idt;
    uint64_t addr = (uint64_t)handler;

    __asm__ volatile ("sidt %0" : "=m"(idtr));
    if (vec > (idtr.limit / sizeof(syscall_idt_gate_t))) return;

    idt = (syscall_idt_gate_t *)idtr.base;
    idt[vec].offset_lo  = (uint16_t)(addr & 0xFFFF);
    idt[vec].selector   = (params && params->kernel_cs) ?
                          params->kernel_cs : 0x38;
    idt[vec].ist        = 0;
    idt[vec].attr       = 0xEE;         /* P=1, DPL=3, Type=14(中断门)  */
    idt[vec].offset_mid = (uint16_t)((addr >> 16) & 0xFFFF);
    idt[vec].offset_hi  = (uint32_t)(addr >> 32);
    idt[vec].reserved   = 0;
}

/* 系统调用 1: write —— 写入控制台缓冲区时渲染到屏幕,否则拷贝内存(类似 memcpy) */
static uint64_t sys_write(uint64_t dst, uint64_t src, uint64_t len)
{
    if (dst == (uint64_t)io_console_buf()) {
        return io_console_write((const void *)src, len);
    }
    if (!dst || !src) return 0;
    if (len > ~(uint64_t)0 - dst || len > ~(uint64_t)0 - src)
        return 0;

    uint64_t written = len;
    if (len > 0) {
        __asm__ volatile (
            "rep movsb"
            : "+D"(dst), "+S"(src), "+c"(len)
            :
            : "memory"
        );
    }
    return written;
}

/* ---------------------------------------------------------------
 * 系统调用 2 / 3: malloc / free —— 按权限分配与回收 4KB 页对齐的内存
 *
 * malloc(rdi=字节数, rsi=权限):
 *   权限位 bit0=R(1), bit1=W(2), bit2=X(4);遵循 W^X,禁止同时 W+X。
 *   返回恒等映射基址,失败返回 0。
 * free(rdi=基址):
 *   仅接受 SYS_MALLOC 返回的首地址;成功返回释放的页数,失败返回 0。
 * 所有系统调用统一约定:失败返回 0。
 * --------------------------------------------------------------- */
#define PTE_PRESENT     0x01ULL
#define PTE_RW          0x02ULL
#define PTE_PS          0x80ULL
#define PTE_NX          (1ULL << 63)
#define PTE_ADDR_MASK   0x000FFFFFFFFFF000ULL

#define MAX_ALLOCATIONS 256

typedef struct {
    uint64_t start;
    uint64_t pages;
} page_alloc_t;

typedef struct {
    uint64_t *pde;
    uint64_t  old_pde;
    uint64_t  pt_phys;
} split_record_t;

static page_alloc_t g_allocs[MAX_ALLOCATIONS];
#define MAX_SPLITS 2048       /* 4GB / 2MB, page tables are split per 2MB span */
static split_record_t g_split_records[MAX_SPLITS];
static uint64_t       g_split_count;

static uint64_t read_cr3(void)
{
    uint64_t v;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(v));
    return v;
}

static uint64_t alloc_table_page(void)
{
    uint64_t p = mm_alloc_pages(1);
    if (p) {
        __builtin_memset((void *)(uintptr_t)p, 0, 4096);
    }
    return p;
}

/* 将虚拟地址 va 所在的 2MB 大页拆分为 4KB 页表,返回对应的 4KB PTE 指针 */
static uint64_t *split_large_page(uint64_t va, split_record_t *record)
{
    uint64_t *pml4 = (uint64_t *)(uintptr_t)(read_cr3() & PTE_ADDR_MASK);
    uint64_t  pml4e = pml4[(va >> 39) & 0x1FF];
    if (!(pml4e & PTE_PRESENT)) return NULL;

    uint64_t *pdpt = (uint64_t *)(uintptr_t)(pml4e & PTE_ADDR_MASK);
    uint64_t  pdpte = pdpt[(va >> 30) & 0x1FF];
    if (!(pdpte & PTE_PRESENT) || (pdpte & PTE_PS)) return NULL;

    uint64_t *pd = (uint64_t *)(uintptr_t)(pdpte & PTE_ADDR_MASK);
    uint64_t  idx = (va >> 21) & 0x1FF;
    uint64_t  pde = pd[idx];
    if (!(pde & PTE_PRESENT)) return NULL;

    if (!(pde & PTE_PS)) {
        uint64_t *pt = (uint64_t *)(uintptr_t)(pde & PTE_ADDR_MASK);
        return &pt[(va >> 12) & 0x1FF];
    }

    /* 2MB 大页 → 分配 512 项 4KB PTE,继承原大页的物理基址与权限位 */
    uint64_t pt_phys = alloc_table_page();
    if (!pt_phys) return NULL;

    uint64_t *pt = (uint64_t *)(uintptr_t)pt_phys;
    uint64_t  base = pde & PTE_ADDR_MASK & ~0x1FFFFFULL;
    uint64_t  attr = (pde & ~PTE_ADDR_MASK) & ~PTE_PS;
    for (uint64_t i = 0; i < 512; i++) {
        pt[i] = (base + i * 4096ULL) | attr;
    }
    pd[idx] = pt_phys | PTE_PRESENT | PTE_RW;
    if (record) {
        record->pde     = &pd[idx];
        record->old_pde = pde;
        record->pt_phys = pt_phys;
    }
    return &pt[(va >> 12) & 0x1FF];
}

static uint64_t sys_malloc(uint64_t size, uint64_t prot)
{
    if (size == 0 || prot == 0 || prot > (PROT_READ | PROT_WRITE | PROT_EXEC))
        return 0;
    if ((prot & PROT_WRITE) && (prot & PROT_EXEC))
        return 0;                   /* W^X: 可写页不可同时可执行 */

    /* 开启 EFER.NXE(bit 11),使页表 NX 位生效 */
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080U));
    if (!(lo & (1U << 11))) {
        lo |= (1U << 11);
        __asm__ volatile ("wrmsr" : : "a"(lo), "d"(hi), "c"(0xC0000080U));
    }

    uint64_t pages = (size + 4095ULL) / 4096ULL;
    if (pages == 0 || size > 0x100000000ULL - 4096ULL) return 0;

    uint64_t slot = MAX_ALLOCATIONS;
    for (uint64_t i = 0; i < MAX_ALLOCATIONS; i++) {
        if (g_allocs[i].pages == 0) { slot = i; break; }
    }
    if (slot == MAX_ALLOCATIONS) return 0;

    uint64_t phys = mm_alloc_pages((size_t)pages);
    if (!phys) return 0;

    uint64_t pte_flags = PTE_PRESENT;
    if (prot & PROT_WRITE) pte_flags |= PTE_RW;
    if (!(prot & PROT_EXEC)) pte_flags |= PTE_NX;

    g_split_count = 0;
    uint64_t mapped = 0;
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t va = phys + i * 4096ULL;
        split_record_t split = { 0 };
        uint64_t *pte = split_large_page(va, &split);
        if (!pte) goto rollback;
        if (split.pt_phys) {
            if (g_split_count >= MAX_SPLITS) {
                *split.pde = split.old_pde;
                mm_free_pages(split.pt_phys, 1);
                goto rollback;
            }
            g_split_records[g_split_count++] = split;
        }
        *pte = (va & PTE_ADDR_MASK) | pte_flags;
        __asm__ volatile ("invlpg (%0)" : : "r"(va) : "memory");
        mapped++;
    }

    g_allocs[slot].start = phys;
    g_allocs[slot].pages = pages;
    return phys;

rollback:
    for (uint64_t i = 0; i < mapped; i++) {
        uint64_t va = phys + i * 4096ULL;
        uint64_t *pte = split_large_page(va, NULL);
        if (pte) {
            *pte = 0;
            __asm__ volatile ("invlpg (%0)" : : "r"(va) : "memory");
        }
    }
    for (uint64_t i = g_split_count; i > 0; i--) {
        split_record_t *split = &g_split_records[i - 1];
        *split->pde = split->old_pde;
        mm_free_pages(split->pt_phys, 1);
    }
    uint64_t cr3 = read_cr3();
    __asm__ volatile ("mov %0, %%cr3" : : "r"(cr3) : "memory");
    g_split_count = 0;
    mm_free_pages(phys, (size_t)pages);
    return 0;
}

static uint64_t sys_free(uint64_t addr)
{
    if (addr == 0 || (addr & 4095ULL) != 0) return 0;

    uint64_t slot = MAX_ALLOCATIONS;
    for (uint64_t i = 0; i < MAX_ALLOCATIONS; i++) {
        if (g_allocs[i].pages != 0 && g_allocs[i].start == addr) {
            slot = i;
            break;
        }
    }
    if (slot == MAX_ALLOCATIONS) return 0;              /* 非分配首地址或重复释放 */

    uint64_t pages = g_allocs[slot].pages;
    g_allocs[slot].pages = 0;                           /* 先摘除记录,防止重入 */

    for (uint64_t i = 0; i < pages; i++) {
        uint64_t va = addr + i * 4096ULL;
        uint64_t *pte = split_large_page(va, NULL);
        if (pte) {
            *pte = 0;                                   /* Present=0,触发访问时 #PF */
            __asm__ volatile ("invlpg (%0)" : : "r"(va) : "memory");
        }
    }
    mm_free_pages(addr, (size_t)pages);
    return pages;                                       /* 成功返回释放的页数 */
}

uint64_t syscall_dispatch(uint64_t num, uint64_t arg1, uint64_t arg2, uint64_t arg3)
{
    switch (num) {
    case SYS_POWER_OFF:
        return sys_poweroff();
    case SYS_WRITE:
        return sys_write(arg1, arg2, arg3);
    case SYS_MALLOC:
        return sys_malloc(arg1, arg2);
    case SYS_FREE:
        return sys_free(arg1);
    case SYS_USLEEP:
        kusleep(arg1);
        return 0;
    default:
        return 0;                   /* 未知系统调用,统一失败返回 0 */
    }
}

void syscall_init(const kernel_params_t *params)
{
    for (uint64_t i = 0; i < MAX_ALLOCATIONS; i++) g_allocs[i].pages = 0;
    syscall_set_gate(params, SYSCALL_VECTOR, isr_syscall);
    acpi_init_poweroff(params ? params->rsdp : 0, params ? params->acpi1_rsdp : 0);
}
