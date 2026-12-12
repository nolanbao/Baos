#include <efi.h>
#include <efilib.h>
#include "boot_info.h"              /* 与 boot.c 共享同一份定义     */

/* ---------------------------------------------------------------
 * setup 阶段(最简版):验证 boot_info 交接成功并打招呼
 *
 * BOOTX64.EFI 通过 LoadImage/StartImage 启动本镜像,并把
 * boot_info 指针放进了本镜像的 LoadedImage->LoadOptions。
 * 这里取回、验 magic、打印关键字段,证明整条链路通了。
 * --------------------------------------------------------------- */

EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
    EFI_STATUS         s;
    EFI_LOADED_IMAGE  *li;
    boot_info_t       *bi;

    InitializeLib(ImageHandle, SystemTable);

    Print(L"\n== baos setup: hello! ==\n");

    /* 1. 取回 boot 传来的 LoadOptions */
    s = uefi_call_wrapper(BS->HandleProtocol, 3,
                          ImageHandle, &LoadedImageProtocol, (VOID **)&li);
    if (EFI_ERROR(s)) {
        Print(L"[!] HandleProtocol(LoadedImage) failed: 0x%lx\n", s);
        return s;
    }

    if (li->LoadOptionsSize != sizeof(boot_info_t) || !li->LoadOptions) {
        Print(L"[!] bad LoadOptions: size=%d (expect %d)\n",
              (int)li->LoadOptionsSize, (int)sizeof(boot_info_t));
        return EFI_INVALID_PARAMETER;
    }

    /* 2. 校验头/尾哨兵 */
    bi = (boot_info_t *)li->LoadOptions;
    if (bi->magic != BOOT_INFO_MAGIC || bi->magic_end != BOOT_INFO_MAGIC) {
        Print(L"[!] boot_info magic mismatch: head=0x%x tail=0x%x\n",
              bi->magic, bi->magic_end);
        return EFI_INVALID_PARAMETER;
    }
    Print(L"[*] boot_info verified @ 0x%lx\n", (UINT64)bi);

    /* 3. 打印收到的硬件情报,证明数据完好 */
    Print(L"[*] fw      : %s rev 0x%x\n", bi->fw_vendor, bi->fw_revision);
    Print(L"[*] rsdp    : 0x%lx (acpi1: 0x%lx)\n", bi->rsdp, bi->acpi1_rsdp);
    Print(L"[*] smbios  : %d.%d table 0x%lx (%lu bytes)\n",
          (int)(bi->smbios_ver >> 8), (int)(bi->smbios_ver & 0xff),
          bi->smbios_table_addr, bi->smbios_table_len);
    Print(L"[*] fb      : %dx%d bpp=%d pitch=%d @0x%lx\n",
          (int)bi->fb_width, (int)bi->fb_height, (int)bi->fb_bpp,
          (int)bi->fb_pitch, bi->fb_base);
    Print(L"[*] rtc     : %04d-%02d-%02d %02d:%02d:%02d\n",
          (int)bi->rtc_year, (int)bi->rtc_month, (int)bi->rtc_day,
          (int)bi->rtc_hour, (int)bi->rtc_min, (int)bi->rtc_sec);
    Print(L"[*] memory  : %lu MB usable (%d mmap entries)\n",
          bi->mem_total_bytes >> 20, (int)bi->mmap_entries);
    Print(L"[*] disks   : %d\n", (int)bi->disk_count);
    Print(L"[*] boot img: 0x%lx (%lu KB)\n",
          bi->boot_image_base, bi->boot_image_size >> 10);

    Print(L"== baos setup: hello, world! ==\n");

    while (1) __asm__ volatile ("hlt");

    return EFI_SUCCESS;
}
