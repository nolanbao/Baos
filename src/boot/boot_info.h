#ifndef BAOS_BOOT_INFO_H
#define BAOS_BOOT_INFO_H

/* 同时被 UEFI 应用(efi.h)与 freestanding 内核使用:
 * 在 UEFI 侧复用固件类型,在内核侧映射到 C 标准定宽类型 */
#ifdef BAOS_KERNEL
#include <stdint.h>
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef uint16_t  CHAR16;
typedef uintptr_t UINTN;
typedef uint8_t   BOOLEAN;
#define VOID      void
#endif

/* ---------------------------------------------------------------
 * boot_info —— BOOTX64.EFI 收集后交给 setup.efi 的硬件情报包
 * 传递方式:boot 侧写入子镜像 LoadedImage->LoadOptions
 *          setup 侧 HandleProtocol(自身, LoadedImage) 取回
 * 解析前必须校验头/尾 magic(== BOOT_INFO_MAGIC)
 * 注意:boot.c 与 setup.c 必须使用本文件同一份定义
 * --------------------------------------------------------------- */
#define BOOT_INFO_MAGIC 0x00BA05B0      /* "BAOS BOOT" */

typedef struct {
    /* ---- 哨兵 ---- */
    UINT32  magic;                      /* == BOOT_INFO_MAGIC,首字段     */

    /* ---- 固件 ---- */
    CHAR16  *fw_vendor;                 /* SystemTable->FirmwareVendor  */
    UINT32  fw_revision;                /* SystemTable->FirmwareRevision */
    UINT64  rsdp;                       /* ACPI 2.0 RSDP 物理地址       */
    UINT64  acpi1_rsdp;                 /* ACPI 1.0 RSDP(老机器)        */
    UINT64  smbios_eps;                 /* SMBIOS 2.x 入口点            */
    UINT64  smbios3_eps;                /* SMBIOS 3.x 入口点            */
    UINT64  mps_table;                  /* MPS 多处理器规范表           */
    UINT64  smbios_ver;                 /* (maj<<8)|min,无表则为 0      */
    UINT64  smbios_table_addr;          /* 结构表物理地址               */
    UINT64  smbios_table_len;           /* 结构表字节数                 */

    /* ---- 显示 ---- */
    UINT64  fb_base;                    /* framebuffer 物理基址         */
    UINT64  fb_size;
    UINT32  fb_width;                   /* 像素分辨率                   */
    UINT32  fb_height;
    UINT32  fb_pitch;                   /* 每行字节                     */
    UINT32  fb_bpp;                     /* 位深(由像素格式推算)          */
    UINT32  fb_format;                  /* EFI_GRAPHICS_PIXEL_FORMAT    */
    UINT32  fb_red_mask, fb_green_mask, fb_blue_mask; /* bitmask 格式时有效 */
    UINTN   edid_size;                  /* EDID 原始块大小              */
    UINT8  *edid;                       /* EDID 数据(128/256 字节)      */

    /* ---- RTC ---- */
    UINT16  rtc_year;
    UINT8   rtc_month, rtc_day, rtc_hour, rtc_min, rtc_sec;

    /* ---- 内存 ---- */
    UINTN   mmap_size;                  /* GetMemoryMap 原始字节数      */
    UINTN   mmap_key;
    UINTN   mmap_desc_size;             /* 单个描述符大小(≠sizeof!)     */
    UINT32  mmap_desc_ver;
    VOID   *mmap;                       /* EFI_MEMORY_DESCRIPTOR 数组   */
    UINTN   mmap_entries;               /* mmap_size / mmap_desc_size   */
    UINT64  mem_total_bytes;            /* EfiConventionalMemory 总和   */

    /* ---- 块设备 ---- */
    UINTN   disk_count;
    struct {
        UINT64  last_block;             /* 总 LBA 数(不含 0 号块)      */
        UINT32  block_size;
        BOOLEAN removable;
    } disks[8];

    /* ---- 本镜像 ---- */
    UINT64  boot_image_base;            /* BOOTX64.EFI 加载基址         */
    UINT64  boot_image_size;

    /* ---- 尾哨兵 ---- */
    UINT32  magic_end;                  /* == BOOT_INFO_MAGIC           */
} boot_info_t;

/* ---------------------------------------------------------------
 * kernel_params —— Setup 阶段建立好环境后交给 Kernel 的参数包
 * 与 boot_info 不同:这是 ExitBootServices 之后的"新世界"状态
 * --------------------------------------------------------------- */
#define KERNEL_PARAMS_MAGIC 0x00BA05C0  /* "BAOS SETUP" */

typedef struct {
    /* ---- 哨兵 ---- */
    UINT64  magic;                      /* == KERNEL_PARAMS_MAGIC       */

    /* ---- 段与中断 ---- */
    UINT64  gdt_base;
    UINT16  gdt_limit;
    UINT64  idt_base;
    UINT16  idt_limit;
    UINT16  tss_selector;               /* 继承固件 GDT 后追加的 TSS 选择子 */
    UINT16  kernel_cs;                  /* 追加的内核 64 位代码段选择子 */
    UINT64  kernel_stack_top;           /* 内核 TSS.rsp0 / 入口初始栈   */

    /* ---- 分页 ---- */
    UINT64  pml4_phys;                  /* 写入 CR3 的值                */

    /* ---- 内存布局(ExitBootServices 前的最终快照) ---- */
    UINT64  mmap_phys;                  /* EFI_MEMORY_DESCRIPTOR 数组   */
    UINT64  mmap_size;                  /* 字节数                       */
    UINT64  mmap_desc_size;
    UINT64  mmap_entries;
    UINT64  mmap_key;
    UINT64  mmap_desc_ver;
    UINT64  usable_ram_bytes;           /* EfiConventionalMemory 总和   */

    /* ---- 固件表与显示(原样转交,供驱动/解析器使用) ---- */
    UINT64  rsdp;
    UINT64  acpi1_rsdp;                 /* ACPI 1.0 RSDP(RSDT 回退)   */
    UINT64  fb_base;
    UINT64  fb_size;
    UINT32  fb_width;
    UINT32  fb_height;
    UINT32  fb_pitch;
    UINT32  fb_bpp;

    /* ---- 内核映像 ---- */
    UINT64  kernel_entry;               /* 虚拟地址(= 物理地址,恒等映射)*/
    UINT64  kernel_start;               /* ELF PT_LOAD 覆盖的物理起点      */
    UINT64  kernel_end;                 /* ELF PT_LOAD 覆盖的物理终点(不含) */
} kernel_params_t;

/* 内核入口:SysV ABI,参数在 RDI 中;要求内核在 16 字节对齐栈上运行 */
typedef void (*kernel_entry_t)(kernel_params_t *params);

#endif /* BAOS_BOOT_INFO_H */
