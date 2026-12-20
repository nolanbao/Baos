#include "syscall.h"
#include "../io/io.h"
#include "../mm/mm.h"
#include "../timer/timer.h"
#include "../../boot/boot_info.h"

/* ---------------------------------------------------------------
 * ACPI 表结构(仅取断电所需字段)
 * --------------------------------------------------------------- */
typedef struct {
    char     sig[8];                /* "RSD PTR " */
    uint8_t  checksum;
    char     oemid[6];
    uint8_t  revision;
    uint32_t rsdt_addr;
    uint32_t length;                /* ACPI 2.0+ 有效 */
    uint64_t xsdt_addr;
    uint8_t  ext_checksum;
    uint8_t  reserved[3];
} __attribute__((packed)) acpi_rsdp_t;

typedef struct {
    char     sig[4];
    uint32_t length;
    uint8_t  revision;
    uint8_t  checksum;
    char     oemid[6];
    char     oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed)) acpi_sdt_hdr_t;

typedef struct {
    acpi_sdt_hdr_t hdr;
    uint32_t       entries[];
} __attribute__((packed)) acpi_rsdt_t;

typedef struct {
    acpi_sdt_hdr_t hdr;
    uint64_t       entries[];
} __attribute__((packed)) acpi_xsdt_t;

typedef struct {
    acpi_sdt_hdr_t hdr;
    uint32_t       firmware_ctrl;
    uint32_t       dsdt;
    uint8_t        reserved0;
    uint8_t        preferred_pm_profile;
    uint16_t       sci_int;
    uint32_t       smi_cmd;
    uint8_t        acpi_enable;
    uint8_t        acpi_disable;
    uint8_t        s4bios_req;
    uint8_t        pstate_cnt;
    uint32_t       pm1a_evt_blk;
    uint32_t       pm1b_evt_blk;
    uint32_t       pm1a_cnt_blk;
    uint32_t       pm1b_cnt_blk;
    uint32_t       pm2_cnt_blk;
    uint32_t       pm_tmr_blk;
    uint8_t        reserved1[15];
    /* ACPI 2.0+ 扩展字段(需 hdr.length >= 244) */
    uint16_t       fadt_minor_rev;
    uint16_t       flags;
    uint16_t       arm_boot_arch;
    uint8_t        fadt_major_rev;
    uint8_t        reserved2;
    uint32_t       x_firmware_ctrl;
    uint32_t       x_dsdt;
    uint8_t        x_pm1a_evt_blk[12];
    uint8_t        x_pm1b_evt_blk[12];
    uint8_t        x_pm1a_cnt_blk[12];  /* GAS: 地址空间/位宽/偏移/地址 */
    uint8_t        x_pm1b_cnt_blk[12];
} __attribute__((packed)) acpi_fadt_t;

static uint8_t acpi_checksum(const void *ptr, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)ptr;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; i++) sum += p[i];
    return sum;
}

static uint64_t g_pm1a_cnt_blk;
static uint8_t  g_pm1_cnt_len;
static uint16_t g_slp_typ_s5;

/* 从 DSDT 的 AML 字节码中查找 Name(\_S5_, Package { SLP_TYPa, ... }) */
static uint16_t acpi_find_s5_type(uint32_t dsdt_addr)
{
    if (!dsdt_addr) return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)dsdt_addr;
    if (p[0] != 'D' || p[1] != 'S' || p[2] != 'D' || p[3] != 'T') return 0;

    uint32_t len = *(const uint32_t *)(p + 4);
    for (uint32_t i = 0; i + 10 < len; i++) {
        /* 匹配 "_S5_" + PackageOp(0x12) + PkgLength + NumElements(0x02) + SLP_TYPa */
        if (p[i] == '_' && p[i+1] == 'S' && p[i+2] == '5' && p[i+3] == '_' &&
            p[i+4] == 0x12 && p[i+6] == 0x02 && p[i+7] <= 7) {
            return (uint16_t)(p[i+7] & 7);
        }
    }
    return 0;
}

static void acpi_init_poweroff(uint64_t rsdp_addr)
{
    g_pm1a_cnt_blk = 0;
    g_pm1_cnt_len  = 0;
    g_slp_typ_s5   = 0;
    if (!rsdp_addr) return;

    const acpi_rsdp_t *rsdp = (const acpi_rsdp_t *)(uintptr_t)rsdp_addr;
    if (rsdp->sig[0] != 'R' || rsdp->sig[1] != 'S' || rsdp->sig[2] != 'D' ||
        rsdp->sig[3] != ' ' || rsdp->sig[4] != 'P' || rsdp->sig[5] != 'T' ||
        rsdp->sig[6] != 'R' || rsdp->sig[7] != ' ' ||
        acpi_checksum(rsdp, 20) != 0) return;

    const acpi_sdt_hdr_t *fadt = NULL;
    if (rsdp->revision >= 2 && rsdp->xsdt_addr) {
        const acpi_xsdt_t *xsdt = (const acpi_xsdt_t *)(uintptr_t)rsdp->xsdt_addr;
        if (xsdt->hdr.length < sizeof(acpi_sdt_hdr_t)) return;
        uint64_t n = (xsdt->hdr.length - sizeof(acpi_sdt_hdr_t)) / 8;
        for (uint64_t i = 0; i < n; i++) {
            const acpi_sdt_hdr_t *t = (const acpi_sdt_hdr_t *)(uintptr_t)xsdt->entries[i];
            if (t->sig[0] == 'F' && t->sig[1] == 'A' && t->sig[2] == 'C' && t->sig[3] == 'P') {
                fadt = t;
                break;
            }
        }
    } else if (rsdp->rsdt_addr) {
        const acpi_rsdt_t *rsdt = (const acpi_rsdt_t *)(uintptr_t)rsdp->rsdt_addr;
        if (rsdt->hdr.length < sizeof(acpi_sdt_hdr_t)) return;
        uint32_t n = (rsdt->hdr.length - sizeof(acpi_sdt_hdr_t)) / 4;
        for (uint32_t i = 0; i < n; i++) {
            const acpi_sdt_hdr_t *t = (const acpi_sdt_hdr_t *)(uintptr_t)rsdt->entries[i];
            if (t->sig[0] == 'F' && t->sig[1] == 'A' && t->sig[2] == 'C' && t->sig[3] == 'P') {
                fadt = t;
                break;
            }
        }
    }
    if (!fadt || fadt->length < sizeof(acpi_sdt_hdr_t) + 56) return;

    const acpi_fadt_t *f = (const acpi_fadt_t *)fadt;
    g_slp_typ_s5 = acpi_find_s5_type(f->dsdt);
    if (f->hdr.length >= 244 && f->x_pm1a_cnt_blk[0] == 1 /* System I/O */) {
        uint64_t addr;
        __builtin_memcpy(&addr, &f->x_pm1a_cnt_blk[4], sizeof(addr));
        if (addr) {
            g_pm1a_cnt_blk = addr;
            g_pm1_cnt_len  = f->x_pm1a_cnt_blk[1];  /* Register Bit Width / 8 */
            if (g_pm1_cnt_len == 0) g_pm1_cnt_len = 2;
            return;
        }
    }
    if (f->pm1a_cnt_blk) {
        g_pm1a_cnt_blk = f->pm1a_cnt_blk;
        g_pm1_cnt_len  = 2;
    }
}

/* 系统调用 0: poweroff —— 通过 ACPI S5 立即断电(无参数) */
__attribute__((noreturn))
static uint64_t sys_poweroff(void)
{
    if (g_pm1a_cnt_blk) {
        /* ACPI PM1 Control: (SLP_TYPa << 10) | SLP_EN(1 << 13) */
        outw((uint16_t)((g_slp_typ_s5 << 10) | (1U << 13)), (uint16_t)g_pm1a_cnt_blk);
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

static void syscall_set_gate(uint8_t vec, void (*handler)(void))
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
    idt[vec].selector   = 0x38;         /* Setup 追加的内核 64 位代码段 */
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

static page_alloc_t g_allocs[MAX_ALLOCATIONS];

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
static uint64_t *split_large_page(uint64_t va)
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

    for (uint64_t i = 0; i < pages; i++) {
        uint64_t va = phys + i * 4096ULL;
        uint64_t *pte = split_large_page(va);
        if (!pte) return 0;
        *pte = (va & PTE_ADDR_MASK) | pte_flags;
        __asm__ volatile ("invlpg (%0)" : : "r"(va) : "memory");
    }

    g_allocs[slot].start = phys;
    g_allocs[slot].pages = pages;
    return phys;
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
        uint64_t *pte = split_large_page(va);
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
    syscall_set_gate(SYSCALL_VECTOR, isr_syscall);
    acpi_init_poweroff(params ? params->rsdp : 0);
}
