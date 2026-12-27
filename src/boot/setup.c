#include <efi.h>
#include <efilib.h>
#include "boot_info.h"              /* 与 boot.c / kernel.c 共享   */

/* ---------------------------------------------------------------
 * setup 阶段:接管固件 → 加载 kernel.elf → 建立 CPU/内存环境
 *
 * 步骤:
 *   1. 验证 boot_info 交接
 *   2. 从同分区读取 \kernel.elf,按 PT_LOAD 段映射到物理内存
 *   3. 重建 GDT(代码/数据/TSS)并加载
 *   4. 建立 IDT(接管 0~31 异常)并加载
 *   5. 建立 64 位 TSS(rsp0 = 独立内核栈顶)并 ltr
 *   6. 建立 PML4/PDPT/PD/PT 恒等页表并切换 CR3
 *   7. 重取最终 GetMemoryMap()
 *   8. ExitBootServices() 并跳转 kernel_entry(params)
 * --------------------------------------------------------------- */

#define KERNEL_PATH         L"\\kernel.elf"
#define PAGE_SIZE           4096ULL
#define KERNEL_STACK_PAGES  8ULL                /* 32 KB 内核栈        */
#define IDENTITY_MAP_LIMIT  0x100000000ULL      /* 恒等映射完整 4 GB   */
#define LOW_4GB_MAX_ADDR    0xFFFFFFFFULL       /* AllocateMaxAddress 上限 */

/* ---------------- ELF64 结构 ---------------- */
typedef struct {
    UINT8   e_ident[16];
    UINT16  e_type;
    UINT16  e_machine;
    UINT32  e_version;
    UINT64  e_entry;
    UINT64  e_phoff;
    UINT64  e_shoff;
    UINT32  e_flags;
    UINT16  e_ehsize;
    UINT16  e_phentsize;
    UINT16  e_phnum;
    UINT16  e_shentsize;
    UINT16  e_shnum;
    UINT16  e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    UINT32  p_type;
    UINT32  p_flags;
    UINT64  p_offset;
    UINT64  p_vaddr;
    UINT64  p_paddr;
    UINT64  p_filesz;
    UINT64  p_memsz;
    UINT64  p_align;
} Elf64_Phdr;

/* ---------------- GDT ---------------- */
typedef struct __attribute__((packed)) {
    UINT16  limit;
    UINT64  base;
} gdtr_t;

#define GDT_MAX_ENTRIES 64
static UINT64 gdt[GDT_MAX_ENTRIES] __attribute__((aligned(8)));
static gdtr_t gdtr, old_gdtr;
static UINT16 tss_sel;

/* ---------------- IDT ---------------- */
typedef struct __attribute__((packed)) {
    UINT16  offset_lo;
    UINT16  selector;
    UINT8   ist;
    UINT8   flags;
    UINT16  offset_hi;
    UINT32  offset_top;
    UINT32  reserved;
} idt_gate_t;

typedef struct __attribute__((packed)) {
    UINT16  limit;
    UINT64  base;
} idtr_t;

static idt_gate_t idt[256] __attribute__((aligned(8)));
static idtr_t idtr;
static idtr_t old_idtr;

/* ---------------- TSS(64 位,不含 IO 位图) ---------------- */
typedef struct __attribute__((packed)) {
    UINT32  reserved0;
    UINT64  rsp0;
    UINT64  rsp1;
    UINT64  rsp2;
    UINT64  reserved1;
    UINT64  ist1;
    UINT64  ist2;
    UINT64  ist3;
    UINT64  ist4;
    UINT64  ist5;
    UINT64  ist6;
    UINT64  ist7;
    UINT64  reserved2;
    UINT16  reserved3;
    UINT16  io_bitmap_base;
} tss_t;

#define TSS_SEL     0x28
#define CODE_SEL    0x08
#define DATA_SEL    0x10

typedef struct __attribute__((packed)) {
    UINT64  *pml4;
    UINT64  *pdpt;
    UINT64  *pd[4];             /* 4 张 PD → 恒等映射完整 4GB */
} page_tables_t;

/* 内核页表、栈、TSS 与参数包必须在低 4GB 内(页表仅恒等映射低 4GB)。
 * AllocateAnyPages 在 >4GB 内存的真机上会把这些对象分到高地址,
 * 切 CR3 后取指/访问页表立即 #PF → #DF,因此统一限制在 4GB 以下。 */
static UINT64 *alloc_zero_pages_below4g(EFI_MEMORY_TYPE type, UINTN pages)
{
    EFI_STATUS s;
    UINT64     *p = NULL;
    UINT64      max_addr = LOW_4GB_MAX_ADDR;

    s = uefi_call_wrapper(BS->AllocatePages, 4,
                          AllocateMaxAddress, type, pages, &max_addr);
    if (EFI_ERROR(s)) {
        Print(L"[!] AllocatePages(<4GB, %d pages) failed: 0x%lx\n",
              (int)pages, s);
        return NULL;
    }
    p = (UINT64 *)(UINTN)max_addr;
    ZeroMem(p, pages * PAGE_SIZE);
    return p;
}

/* ==================== 1. 读取并加载 kernel.elf ==================== */
static EFI_STATUS load_kernel_elf(EFI_HANDLE ImageHandle,
                                  UINT64 *entry_out,
                                  UINT64 *kernel_start_out,
                                  UINT64 *kernel_end_out)
{
    EFI_STATUS               s;
    EFI_LOADED_IMAGE        *li;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *sfs;
    EFI_FILE_HANDLE          root = NULL, file = NULL;
    EFI_GUID                 fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_GUID                 info_guid = EFI_FILE_INFO_ID;
    EFI_FILE_INFO           *info = NULL;
    UINTN                    info_size = 0, read_size;
    UINT8                   *buf = NULL;
    Elf64_Ehdr              *eh;
    Elf64_Phdr              *ph;
    UINT64                   i, segs_start = ~(UINT64)0, segs_end = 0;
    UINT64                   load_count = 0;

    s = uefi_call_wrapper(BS->HandleProtocol, 3,
                          ImageHandle, &LoadedImageProtocol, (VOID **)&li);
    if (EFI_ERROR(s)) return s;

    s = uefi_call_wrapper(BS->HandleProtocol, 3,
                          li->DeviceHandle, &fs_guid, (VOID **)&sfs);
    if (EFI_ERROR(s)) {
        Print(L"[!] HandleProtocol(FileSystem) failed: 0x%lx\n", s);
        return s;
    }

    s = uefi_call_wrapper(sfs->OpenVolume, 2, sfs, &root);
    if (EFI_ERROR(s)) return s;
    s = uefi_call_wrapper(root->Open, 5, root, &file, KERNEL_PATH,
                          EFI_FILE_MODE_READ, 0);    if (EFI_ERROR(s)) {
        Print(L"[!] cannot open %s: 0x%lx\n", KERNEL_PATH, s);
        goto out;
    }

    s = uefi_call_wrapper(file->GetInfo, 4, file, &info_guid,
                          &info_size, NULL);
    if (s != EFI_BUFFER_TOO_SMALL) {
        Print(L"[!] GetInfo size failed: 0x%lx\n", s);
        goto out;
    }
    s = uefi_call_wrapper(BS->AllocatePool, 3,
                          EfiLoaderData, info_size, (VOID **)&info);
    if (EFI_ERROR(s)) goto out;
    s = uefi_call_wrapper(file->GetInfo, 4, file, &info_guid,
                          &info_size, info);
    if (EFI_ERROR(s)) goto out;

    s = uefi_call_wrapper(BS->AllocatePool, 3,
                          EfiLoaderData, info->FileSize, (VOID **)&buf);
    if (EFI_ERROR(s)) goto out;
    read_size = info->FileSize;
    s = uefi_call_wrapper(file->Read, 3, file, &read_size, buf);
    if (EFI_ERROR(s)) goto out;

    eh = (Elf64_Ehdr *)buf;
    if (read_size < sizeof(Elf64_Ehdr) ||
        eh->e_ident[0] != 0x7F || eh->e_ident[1] != 'E' ||
        eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F' ||
        eh->e_ident[4] != 2 || eh->e_type != 2 || eh->e_machine != 62) {
        Print(L"[!] bad ELF hdr: sz=%lu magic=%02x %02x %02x %02x cls=%d type=%d mach=%d\n",
              read_size, eh->e_ident[0], eh->e_ident[1],
              eh->e_ident[2], eh->e_ident[3], eh->e_ident[4],
              eh->e_type, eh->e_machine);
        Print(L"[!] kernel.elf is not a valid x86-64 ELF executable\n");
        s = EFI_UNSUPPORTED;
        goto out;
    }
    if (eh->e_phentsize != sizeof(Elf64_Phdr) ||
        eh->e_phoff > read_size ||
        eh->e_phnum > (read_size - eh->e_phoff) / sizeof(Elf64_Phdr)) {
        Print(L"[!] corrupt program header table\n");
        s = EFI_LOAD_ERROR;
        goto out;
    }

    ph = (Elf64_Phdr *)(buf + eh->e_phoff);
    for (i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != 1) continue;      /* 只关心 PT_LOAD */
        if (ph[i].p_paddr == 0 || ph[i].p_paddr >= IDENTITY_MAP_LIMIT ||
            ph[i].p_memsz == 0 || ph[i].p_memsz > IDENTITY_MAP_LIMIT - ph[i].p_paddr ||
            ph[i].p_filesz > ph[i].p_memsz ||
            ph[i].p_offset > read_size ||
            ph[i].p_filesz > read_size - ph[i].p_offset) {
            Print(L"[!] bad PT_LOAD paddr=0x%lx filesz=%lu memsz=%lu\n",
                  ph[i].p_paddr, ph[i].p_filesz, ph[i].p_memsz);
            s = EFI_UNSUPPORTED;
            goto out;
        }
        if (ph[i].p_paddr < segs_start)
            segs_start = ph[i].p_paddr;
        if (ph[i].p_paddr + ph[i].p_memsz > segs_end)
            segs_end = ph[i].p_paddr + ph[i].p_memsz;
        load_count++;

        CopyMem((VOID *)ph[i].p_paddr,
                buf + ph[i].p_offset, ph[i].p_filesz);
        if (ph[i].p_memsz > ph[i].p_filesz) {
            ZeroMem((VOID *)(ph[i].p_paddr + ph[i].p_filesz),
                    ph[i].p_memsz - ph[i].p_filesz);
        }
    }
    if (load_count == 0 || eh->e_entry < segs_start || eh->e_entry >= segs_end) {
        Print(L"[!] ELF has no valid PT_LOAD entry range\n");
        s = EFI_LOAD_ERROR;
        goto out;
    }
    *entry_out = eh->e_entry;
    *kernel_start_out = segs_start;
    *kernel_end_out = segs_end;
    Print(L"[*] ELF segments @ [0x%lx, 0x%lx)\n",
          segs_start, segs_end);
    s = EFI_SUCCESS;

out:
    if (buf)  FreePool(buf);
    if (info) FreePool(info);
    if (file) uefi_call_wrapper(file->Close, 1, file);
    if (root) uefi_call_wrapper(root->Close, 1, root);
    return s;
}

/* ==================== 2. GDT / TSS / IDT / 页表 ==================== */
static void build_tss_descriptor(UINT16 sel, tss_t *tss)
{
    UINTN  idx   = sel >> 3;
    UINT64 base  = (UINT64)tss;
    UINT64 limit = sizeof(tss_t) - 1;

    /* 0x89: Present, DPL=0, Type=9(Available 64-bit TSS) */
    gdt[idx]     = (limit & 0xFFFF) |
                   ((base & 0xFFFFFFULL) << 16) |
                   (0x89ULL << 40) |
                   ((limit & 0xF0000ULL) << 32) |
                   (((base >> 24) & 0xFFULL) << 56);
    gdt[idx + 1] = base >> 32;
}

static EFI_STATUS init_paging(page_tables_t *pt)
{
    UINT64 i, j, addr;

    pt->pml4 = alloc_zero_pages_below4g(EfiBootServicesData, 1);
    pt->pdpt = alloc_zero_pages_below4g(EfiBootServicesData, 1);
    for (i = 0; i < 4; i++) {
        pt->pd[i] = alloc_zero_pages_below4g(EfiBootServicesData, 1);
        if (!pt->pd[i]) return EFI_OUT_OF_RESOURCES;
    }
    if (!pt->pml4 || !pt->pdpt) return EFI_OUT_OF_RESOURCES;

    /* PML4[0] → PDPT; PML4[256] → PDPT(内核高半虚拟地址空间起点) */
    pt->pml4[0]   = ((UINT64)pt->pdpt) | 0x03ULL;
    pt->pml4[256] = ((UINT64)pt->pdpt) | 0x03ULL;

    /* PDPT[0..3] → 4 张 PD,每张 512 项 × 2MB 大页 = 1GB,共恒等映射 4GB。
     * 必须覆盖 4GB:UEFI 固件(DXE 映像/GOP 帧缓冲/ACPI 表)常位于
     * 2GB~4GB(如 0x80000000),切 CR3 后还要调 GetMemoryMap 和
     * ExitBootServices,若只映射 1GB 固件一执行就会 #PF → #DF */
    for (i = 0; i < 4; i++) {
        pt->pdpt[i] = ((UINT64)pt->pd[i]) | 0x03ULL;
        for (j = 0; j < 512; j++) {
            addr = i * 0x40000000ULL + j * 0x200000ULL;
            UINT64 flags = 0x83ULL;             /* P | RW | PS (WB) */
            /* IOAPIC(0xFEC00000) 与 LAPIC(0xFEE00000) 是 MMIO 寄存器页,
             * 必须设为 UC(PCD|PWT),避免真机把寄存器访问缓存为 WB */
            if (addr == 0xFEC00000ULL || addr == 0xFEE00000ULL)
                flags |= 0x18ULL;               /* PCD | PWT */
            pt->pd[i][j] = (addr & 0x000FFFFFE00000ULL) | flags;
        }
    }
    return EFI_SUCCESS;
}

/* ==================== 3. 最终内存图 + ExitBootServices ==================== */
static EFI_STATUS exit_boot_services(EFI_HANDLE ImageHandle,
                                     kernel_params_t *kp)
{
    EFI_STATUS s;
    UINTN      i, mmap_size;
    EFI_MEMORY_DESCRIPTOR *md;
    UINT64     usable = 0;
    UINTN      mmap_capacity;

    mmap_size = 0;
    s = uefi_call_wrapper(BS->GetMemoryMap, 5,
                          &mmap_size, NULL, NULL, NULL, NULL);
    if (EFI_ERROR(s) && s != EFI_BUFFER_TOO_SMALL)
        return s;
    mmap_size += 16 * sizeof(EFI_MEMORY_DESCRIPTOR) + 8192;

    UINT64 mmap_pages = (mmap_size + PAGE_SIZE - 1) / PAGE_SIZE;
    UINT64 *mmap_buf = alloc_zero_pages_below4g(EfiLoaderData, mmap_pages);
    if (!mmap_buf) return EFI_OUT_OF_RESOURCES;
    kp->mmap_phys = (UINT64)mmap_buf;
    mmap_capacity = mmap_pages * PAGE_SIZE;

    /* 注意:此后不能再有会改动内存布局的 Boot Service 调用。
     * 若 ExitBootServices 因 key 失效失败,只能在既有缓冲区内重取图,
     * 绝不能再 Allocate/Free */
    for (i = 0; i < 8; i++) {
        kp->mmap_size = mmap_capacity;
        s = uefi_call_wrapper(BS->GetMemoryMap, 5,
                              &kp->mmap_size, (VOID *)kp->mmap_phys,
                              &kp->mmap_key, &kp->mmap_desc_size,
                              (UINT32 *)&kp->mmap_desc_ver);
        if (EFI_ERROR(s)) {
            Print(L"[!] GetMemoryMap(final) failed: 0x%lx\n", s);
            return s;
        }

        s = uefi_call_wrapper(BS->ExitBootServices, 2,
                              ImageHandle, kp->mmap_key);
        if (!EFI_ERROR(s)) {
            kp->mmap_entries = kp->mmap_size / kp->mmap_desc_size;
            md = (EFI_MEMORY_DESCRIPTOR *)kp->mmap_phys;
            for (i = 0; i < kp->mmap_entries; i++) {
                if (md->Type == EfiConventionalMemory)
                    usable += md->NumberOfPages * PAGE_SIZE;
                md = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)md +
                                               kp->mmap_desc_size);
            }
            kp->usable_ram_bytes = usable;
            return EFI_SUCCESS;
        }
        if (s != EFI_INVALID_PARAMETER) {
            Print(L"[!] ExitBootServices failed: 0x%lx\n", s);
            return s;
        }
        /* ExitBootServices 失败只说明 key 过期。保留完整缓冲区容量，
         * 不能把 GetMemoryMap 返回的实际字节数当成下一次容量。 */
    }
    return EFI_ABORTED;
}

/* ================================================================= */
EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
    EFI_STATUS        s;
    EFI_LOADED_IMAGE *li;
    boot_info_t      *bi;
    kernel_params_t  *kp;
    page_tables_t    *pt;
    UINT64            entry = 0, kernel_start = 0, kernel_end = 0;
    UINT64            stack_top = 0;
    kernel_entry_t    kernel_main;
    tss_t            *tss;

    InitializeLib(ImageHandle, SystemTable);
    Print(L"\n== baos setup ==\n");

    /* 1. 验证 boot_info */
    s = uefi_call_wrapper(BS->HandleProtocol, 3,
                          ImageHandle, &LoadedImageProtocol, (VOID **)&li);
    if (EFI_ERROR(s)) return s;
    if (li->LoadOptionsSize != sizeof(boot_info_t) || !li->LoadOptions)
        return EFI_INVALID_PARAMETER;
    bi = (boot_info_t *)li->LoadOptions;
    if (bi->magic != BOOT_INFO_MAGIC || bi->magic_end != BOOT_INFO_MAGIC) {
        Print(L"[!] bad boot_info magic\n");
        return EFI_INVALID_PARAMETER;
    }
    Print(L"[*] boot_info OK\n");

    /* 2. 分配参数包 */
    /* 内核参数包也必须位于低 4GB(切页表后内核要读取它) */
    kp = (kernel_params_t *)alloc_zero_pages_below4g(EfiLoaderData, 1);
    if (!kp) return EFI_OUT_OF_RESOURCES;
    kp->magic = KERNEL_PARAMS_MAGIC;

    /* 3. 加载 kernel.elf */
    s = load_kernel_elf(ImageHandle, &entry, &kernel_start, &kernel_end);
    if (EFI_ERROR(s)) return s;
    kp->kernel_entry = entry;
    kp->kernel_start = kernel_start;
    kp->kernel_end   = kernel_end;
    Print(L"[*] kernel.elf loaded, entry=0x%lx\n", entry);

    /* 4. 分配 GDT 用的内核栈、TSS、页表容器 */
    tss = (tss_t *)alloc_zero_pages_below4g(EfiBootServicesData, 1);
    pt  = (page_tables_t *)alloc_zero_pages_below4g(EfiBootServicesData, 1);
    if (!tss || !pt) return EFI_OUT_OF_RESOURCES;

    stack_top = (UINT64)alloc_zero_pages_below4g(EfiBootServicesData,
                                                 KERNEL_STACK_PAGES);
    if (!stack_top) return EFI_OUT_OF_RESOURCES;
    stack_top += KERNEL_STACK_PAGES * PAGE_SIZE - 16;

    /* 继承固件 GDT 的全部段描述符(固件内部会使用 CS=0x38 等高编号
     * 选择子,覆盖它们会导致固件调用或异常路径触发 #GP → #DF),
     * 只在原表末尾追加内核段与 TSS,绝不改动原有任何一项 */
    __asm__ volatile ("sgdt %0" : "=m"(old_gdtr));
    if (old_gdtr.limit + 1 > sizeof(gdt)) {
        Print(L"[!] firmware GDT too large (%u bytes)\n", old_gdtr.limit + 1);
        return EFI_UNSUPPORTED;
    }
    CopyMem(gdt, (VOID *)old_gdtr.base, old_gdtr.limit + 1);
    UINTN idx = (old_gdtr.limit / 8) + 1;
    if (idx + 6 >= GDT_MAX_ENTRIES) return EFI_OUT_OF_RESOURCES;

    gdt[idx]     = 0x00AF9A000000FFFFULL;   /* 64-bit 内核代码段 */
    gdt[idx + 1] = 0x00CF92000000FFFFULL;   /* 内核数据段        */
    gdt[idx + 2] = 0x00AFFA000000FFFFULL;   /* 64-bit 用户代码段 */
    gdt[idx + 3] = 0x00CFF2000000FFFFULL;   /* 用户数据段        */
    tss_sel      = (UINT16)((idx + 4) * 8);

    tss->rsp0           = stack_top;
    tss->io_bitmap_base = sizeof(tss_t);
    build_tss_descriptor(tss_sel, tss);

    gdtr.limit = (idx + 6) * 8 - 1;
    gdtr.base  = (UINT64)gdt;

    /* 继承固件 IDT 全部门描述符,建立 Setup 自有 IDT */
    __asm__ volatile ("sidt %0" : "=m"(old_idtr));
    if (old_idtr.limit + 1 > sizeof(idt)) {
        Print(L"[!] firmware IDT too large (%u bytes)\n", old_idtr.limit + 1);
        return EFI_UNSUPPORTED;
    }
    ZeroMem(idt, sizeof(idt));
    CopyMem(idt, (VOID *)old_idtr.base, old_idtr.limit + 1);
    idtr.limit = sizeof(idt) - 1;
    idtr.base  = (UINT64)idt;

    /* 安全检查:Setup 的代码/数据/GDT/IDT/TSS/栈/参数包必须都在低 4GB 恒等映射内,
     * 否则切 CR3 的瞬间取指/压栈/读参数就会 page fault */
    if ((UINT64)&efi_main >= IDENTITY_MAP_LIMIT ||
        gdtr.base >= IDENTITY_MAP_LIMIT ||
        idtr.base >= IDENTITY_MAP_LIMIT ||
        (UINT64)tss >= IDENTITY_MAP_LIMIT ||
        stack_top >= IDENTITY_MAP_LIMIT ||
        (UINT64)kp >= IDENTITY_MAP_LIMIT ||
        (UINT64)pt >= IDENTITY_MAP_LIMIT) {
        Print(L"[!] object above 4GB identity limit!\n");
        return EFI_UNSUPPORTED;
    }

    s = init_paging(pt);
    if (EFI_ERROR(s)) return s;

    kp->gdt_base         = gdtr.base;
    kp->gdt_limit        = gdtr.limit;
    kp->idt_base         = idtr.base;
    kp->idt_limit        = idtr.limit;
    kp->tss_selector     = tss_sel;
    kp->kernel_cs        = (UINT16)(idx * 8);
    kp->kernel_stack_top = stack_top;
    kp->pml4_phys        = (UINT64)pt->pml4;
    kp->rsdp             = bi->rsdp;
    kp->acpi1_rsdp       = bi->acpi1_rsdp;
    kp->fb_base          = bi->fb_base;
    kp->fb_size          = bi->fb_size;
    kp->fb_width         = bi->fb_width;
    kp->fb_height        = bi->fb_height;
    kp->fb_pitch         = bi->fb_pitch;
    kp->fb_bpp           = bi->fb_bpp;

    /* 所有固件调用必须在切换 CR3 前完成。ExitBootServices 成功后不再调用
     * Print/GetMemoryMap 等 UEFI 服务，避免新页表或新栈遗漏映射。 */
    Print(L"[*] GDT @0x%lx, IDT @0x%lx, TSS=%04x, RSP0=0x%lx\n",
          kp->gdt_base, kp->idt_base, kp->tss_selector, kp->kernel_stack_top);
    Print(L"[*] switching CR3 -> 0x%lx\n", kp->pml4_phys);

    s = exit_boot_services(ImageHandle, kp);
    if (EFI_ERROR(s)) {
        Print(L"[!] exit_boot_services failed: 0x%lx\n", s);
        return s;
    }

    /* 安装 GDT → TSS → IDT,并切换 CR3。
     * 注意:不在 Setup 里重装 ds/es/ss —— UEFI 固件的异常/返回路径
     * 依赖原有段寄存器缓存;新内核段选择子交给 kernel_entry 设置 */
    __asm__ volatile ("lgdt %0" : : "m"(gdtr) : "memory");
    __asm__ volatile ("ltr %0" : : "r"(tss_sel));
    __asm__ volatile ("lidt %0" : : "m"(idtr) : "memory");
    __asm__ volatile ("mov %0, %%cr3" : : "r"(pt->pml4) : "memory");

    /* 新世界:UEFI Boot Services 已关闭,切到内核栈并跳内核入口 */
    kernel_main = (kernel_entry_t)kp->kernel_entry;
    __asm__ volatile (
        "mov %0, %%rsp\n\t"
        "and $-16, %%rsp\n\t"
        "xor %%rbp, %%rbp\n\t"
        "mov %1, %%rdi\n\t"
        "jmp *%2\n\t"
        : : "r"(kp->kernel_stack_top), "r"(kp), "r"(kernel_main)
        : "memory");

    return EFI_SUCCESS;
}
