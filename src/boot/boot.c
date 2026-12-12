#include <efi.h>
#include <efilib.h>
#include "boot_info.h"              /* boot_info_t(与 setup.c 共享)  */

#define SETUP_PATH L"\\EFI\\BOOT\\setup.efi"

/* ---------------- 通用小工具 ---------------- */
static void err_check(EFI_STATUS s, CHAR16 *what)
{
    if (EFI_ERROR(s))
        Print(L"[!] %s failed: 0x%lx\n", what, s);
}

/* ---------------- 1. 固件与系统配置表 ---------------- */
static void collect_firmware(boot_info_t *bi)
{
    EFI_CONFIGURATION_TABLE *ct;
    UINTN i;
    EFI_GUID acpi20 = ACPI_20_TABLE_GUID;
    EFI_GUID acpi1  = ACPI_TABLE_GUID;
    EFI_GUID smbios = SMBIOS_TABLE_GUID;
    EFI_GUID smbios3= SMBIOS3_TABLE_GUID;
    EFI_GUID mps    = MPS_TABLE_GUID;

    bi->fw_vendor   = ST->FirmwareVendor;
    bi->fw_revision = ST->FirmwareRevision;

    Print(L"[*] Firmware: %s rev 0x%x, %d config entries\n",
          bi->fw_vendor, bi->fw_revision, (int)ST->NumberOfTableEntries);

    ct = ST->ConfigurationTable;
    for (i = 0; i < ST->NumberOfTableEntries; i++, ct++) {
        if (!CompareGuid(&ct->VendorGuid, &acpi20))
            bi->rsdp        = (UINT64)ct->VendorTable;
        else if (!CompareGuid(&ct->VendorGuid, &acpi1))
            bi->acpi1_rsdp  = (UINT64)ct->VendorTable;
        else if (!CompareGuid(&ct->VendorGuid, &smbios))
            bi->smbios_eps  = (UINT64)ct->VendorTable;
        else if (!CompareGuid(&ct->VendorGuid, &smbios3))
            bi->smbios3_eps = (UINT64)ct->VendorTable;
        else if (!CompareGuid(&ct->VendorGuid, &mps))
            bi->mps_table   = (UINT64)ct->VendorTable;
    }

    if (bi->rsdp)       Print(L"[*] ACPI 2.0 RSDP @ 0x%lx\n", bi->rsdp);
    if (bi->acpi1_rsdp) Print(L"[*] ACPI 1.0 RSDP @ 0x%lx\n", bi->acpi1_rsdp);
    if (bi->smbios_eps || bi->smbios3_eps)
        Print(L"[*] SMBIOS EPS @ 0x%lx, 3.x EPS @ 0x%lx\n",
              bi->smbios_eps, bi->smbios3_eps);
}

/* ---------------- 2. SMBIOS 版本与结构表 ---------------- */
static void collect_smbios(boot_info_t *bi)
{
    SMBIOS_STRUCTURE_TABLE  *eps;
    SMBIOS3_STRUCTURE_TABLE *eps3;

    if (bi->smbios3_eps) {
        eps3 = (SMBIOS3_STRUCTURE_TABLE *)bi->smbios3_eps;
        bi->smbios_ver       = ((UINT64)eps3->MajorVersion << 8) | eps3->MinorVersion;
        bi->smbios_table_addr= eps3->TableAddress;
        bi->smbios_table_len = eps3->TableMaximumSize;
    } else if (bi->smbios_eps) {
        eps = (SMBIOS_STRUCTURE_TABLE *)bi->smbios_eps;
        bi->smbios_ver       = ((UINT64)eps->MajorVersion << 8) | eps->MinorVersion;
        bi->smbios_table_addr= eps->TableAddress;
        bi->smbios_table_len = eps->TableLength;
    }
    if (bi->smbios_ver)
        Print(L"[*] SMBIOS %d.%d, table @ 0x%lx (%lu bytes)\n",
              (int)(bi->smbios_ver >> 8), (int)(bi->smbios_ver & 0xff),
              bi->smbios_table_addr, bi->smbios_table_len);
}

/* ---------------- 3. 显示(GOP + EDID) ---------------- */
static void collect_display(boot_info_t *bi)
{
    EFI_STATUS                     s;
    EFI_GRAPHICS_OUTPUT_PROTOCOL  *gop;
    EFI_EDID_DISCOVERED_PROTOCOL  *edidp;
    EFI_HANDLE                    *handles = NULL;
    UINTN                          n = 0, i;
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info;

    s = uefi_call_wrapper(BS->LocateHandleBuffer, 5,
                          ByProtocol, &GraphicsOutputProtocol, NULL, &n, &handles);
    if (EFI_ERROR(s) || n == 0) {
        Print(L"[!] no GOP, display info unavailable\n");
        return;
    }

    for (i = 0; i < n; i++) {
        s = uefi_call_wrapper(BS->HandleProtocol, 3,
                              handles[i], &GraphicsOutputProtocol, (VOID **)&gop);
        if (EFI_ERROR(s) || !gop->Mode || !gop->Mode->Info) continue;

        info = gop->Mode->Info;
        bi->fb_base   = gop->Mode->FrameBufferBase;
        bi->fb_size   = gop->Mode->FrameBufferSize;
        bi->fb_width  = info->HorizontalResolution;
        bi->fb_height = info->VerticalResolution;
        bi->fb_format = info->PixelFormat;

        /* 位深与 pitch 按像素格式推算 */
        switch (info->PixelFormat) {
        case PixelRedGreenBlueReserved8BitPerColor: /* BGRx 8:8:8:8 */
        case PixelBlueGreenRedReserved8BitPerColor: /* RGBx 8:8:8:8 */
            bi->fb_bpp   = 32;
            bi->fb_pitch = info->PixelsPerScanLine * 4;
            break;
        case PixelBitMask:
            bi->fb_red_mask   = info->PixelInformation.RedMask;
            bi->fb_green_mask = info->PixelInformation.GreenMask;
            bi->fb_blue_mask  = info->PixelInformation.BlueMask;
            bi->fb_bpp        = 32;     /* 现代固件均为 32 位掩码 */
            bi->fb_pitch      = info->PixelsPerScanLine * 4;
            break;
        case PixelBltOnly:
            bi->fb_bpp = 0;             /* 无线性 framebuffer */
            break;
        }
        break;                          /* 取第一个可用显示设备 */
    }
    FreePool(handles);

    Print(L"[*] GOP: %dx%d bpp=%d pitch=%d fb=0x%lx (%lu KB)\n",
          (int)bi->fb_width, (int)bi->fb_height, (int)bi->fb_bpp,
          (int)bi->fb_pitch, bi->fb_base, bi->fb_size >> 10);

    /* EDID:显示器物理信息,可选 */
    handles = NULL;
    s = uefi_call_wrapper(BS->LocateHandleBuffer, 5,
                          ByProtocol, &EdidDiscoveredProtocol, NULL, &n, &handles);
    if (!EFI_ERROR(s)) {
        for (i = 0; i < n; i++) {
            s = uefi_call_wrapper(BS->HandleProtocol, 3,
                                  handles[i], &EdidDiscoveredProtocol, (VOID **)&edidp);
            if (EFI_ERROR(s) || edidp->SizeOfEdid == 0) continue;
            bi->edid_size = edidp->SizeOfEdid;
            bi->edid      = edidp->Edid;
            Print(L"[*] EDID: %d bytes @ 0x%lx\n",
                  (int)bi->edid_size, (UINT64)bi->edid);
            break;
        }
        FreePool(handles);
    }
}

/* ---------------- 4. RTC ---------------- */
static void collect_time(boot_info_t *bi)
{
    EFI_STATUS s;
    EFI_TIME   t;

    s = uefi_call_wrapper(RT->GetTime, 2, &t, NULL);
    if (EFI_ERROR(s)) {
        err_check(s, L"GetTime");
        return;
    }
    bi->rtc_year = t.Year;  bi->rtc_month = t.Month;  bi->rtc_day = t.Day;
    bi->rtc_hour = t.Hour;  bi->rtc_min   = t.Minute; bi->rtc_sec = t.Second;
    Print(L"[*] RTC: %04d-%02d-%02d %02d:%02d:%02d\n",
          (int)bi->rtc_year, (int)bi->rtc_month, (int)bi->rtc_day,
          (int)bi->rtc_hour, (int)bi->rtc_min, (int)bi->rtc_sec);
}

/* ---------------- 5. 内存图 ---------------- */
static void collect_memory(boot_info_t *bi)
{
    EFI_STATUS              s;
    EFI_MEMORY_DESCRIPTOR  *md;
    UINTN                   i, mmap_entries;
    UINT64                  total = 0;

    /* 注意:此内存图在加载 setup.efi 之前获取,LoadImage 会使其失效。
     * 真正的"最终内存图"应由 setup 在 ExitBootServices 前重新
     * GetMemoryMap;这里的数据仅供 setup 早期参考(找大块内存等)。 */

    /* 分配缓冲区本身会改变内存图 → 先探询所需大小,再分配加余量,
     * GetMemoryMap 成功时缓冲区又刚好足够(BUFFER_TOO_SMALL 会回填
     * 需要的大小,这是 UEFI 的标准探询模式) */
    bi->mmap_size = 0;
    s = uefi_call_wrapper(BS->GetMemoryMap, 5,
                          &bi->mmap_size, NULL, NULL, NULL, NULL);
    if (EFI_ERROR(s) && s != EFI_BUFFER_TOO_SMALL) {
        err_check(s, L"GetMemoryMap(size)");
        return;
    }
    /* 再加 8 个描述符 + 一次额外分配的余量,防竞争 */
    bi->mmap_size += 8 * sizeof(EFI_MEMORY_DESCRIPTOR) + 4096;

    s = uefi_call_wrapper(BS->AllocatePool, 3,
                          EfiLoaderData, bi->mmap_size, &bi->mmap);
    if (EFI_ERROR(s)) {
        err_check(s, L"AllocatePool(mmap)");
        return;
    }

    i = bi->mmap_size;                   /* in/out 参数 */
    s = uefi_call_wrapper(BS->GetMemoryMap, 5,
                          &i, bi->mmap, &bi->mmap_key,
                          &bi->mmap_desc_size, &bi->mmap_desc_ver);
    if (EFI_ERROR(s)) {
        err_check(s, L"GetMemoryMap");
        FreePool(bi->mmap);
        bi->mmap = NULL;
        return;
    }
    bi->mmap_size = i;

    mmap_entries  = bi->mmap_size / bi->mmap_desc_size;
    bi->mmap_entries = mmap_entries;

    md = (EFI_MEMORY_DESCRIPTOR *)bi->mmap;
    for (i = 0; i < mmap_entries; i++) {
        if (md->Type == EfiConventionalMemory)
            total += md->NumberOfPages * 4096;
        md = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)md + bi->mmap_desc_size);
    }
    bi->mem_total_bytes = total;

    Print(L"[*] MemoryMap: %d entries, usable RAM = %lu MB\n",
          (int)mmap_entries, total >> 20);
}

/* ---------------- 6. 块设备 ---------------- */
static void collect_disks(boot_info_t *bi)
{
    EFI_STATUS              s;
    EFI_HANDLE             *handles = NULL;
    UINTN                   n = 0, i, cnt = 0;
    EFI_BLOCK_IO_PROTOCOL *bio;

    s = uefi_call_wrapper(BS->LocateHandleBuffer, 5,
                          ByProtocol, &BlockIoProtocol, NULL, &n, &handles);
    if (EFI_ERROR(s)) {
        err_check(s, L"LocateHandleBuffer(BlockIo)");
        return;
    }

    for (i = 0; i < n && cnt < 8; i++) {
        s = uefi_call_wrapper(BS->HandleProtocol, 3,
                              handles[i], &BlockIoProtocol, (VOID **)&bio);
        if (EFI_ERROR(s)) continue;
        if (!bio->Media || !bio->Media->MediaPresent) continue;
        if (bio->Media->LogicalPartition) continue;   /* 只记录整盘 */

        bi->disks[cnt].last_block = bio->Media->LastBlock;
        bi->disks[cnt].block_size = bio->Media->BlockSize;
        bi->disks[cnt].removable  = bio->Media->RemovableMedia;

        Print(L"[*] Disk%d: %lu MB, block=%d B%s\n",
              (int)cnt,
              (bio->Media->LastBlock + 1) * bio->Media->BlockSize >> 20,
              (int)bio->Media->BlockSize,
              bio->Media->RemovableMedia ? L" [removable]" : L"");
        cnt++;
    }
    bi->disk_count = cnt;
    FreePool(handles);
}

/* ---------------- 7. 本镜像信息 ---------------- */
static void collect_self(boot_info_t *bi, EFI_HANDLE ImageHandle)
{
    EFI_STATUS         s;
    EFI_LOADED_IMAGE  *li;

    s = uefi_call_wrapper(BS->HandleProtocol, 3,
                          ImageHandle, &LoadedImageProtocol, (VOID **)&li);
    if (EFI_ERROR(s)) {
        err_check(s, L"HandleProtocol(LoadedImage)");
        return;
    }
    bi->boot_image_base = (UINT64)li->ImageBase;
    bi->boot_image_size = li->ImageSize;
    Print(L"[*] boot image @ 0x%lx (%lu KB)\n",
          bi->boot_image_base, bi->boot_image_size >> 10);
}

/* ---------------- 启动 setup.efi ---------------- */
static EFI_STATUS jump_to_setup(EFI_HANDLE ImageHandle, boot_info_t *bi)
{
    EFI_STATUS            s;
    EFI_HANDLE            loaded_image = NULL;
    EFI_DEVICE_PATH      *dp = NULL;
    EFI_LOADED_IMAGE     *li = NULL, *self = NULL;
    UINTN                 exit_data_size = 0;
    CHAR16               *exit_data = NULL;

    /* 用自己所在卷的设备句柄拼 setup.efi 的完整设备路径,
     * 保证从同一分区加载(比裸文件路径可靠) */
    s = uefi_call_wrapper(BS->HandleProtocol, 3,
                          ImageHandle, &LoadedImageProtocol, (VOID **)&self);
    if (EFI_ERROR(s)) {
        err_check(s, L"HandleProtocol(self)");
        return s;
    }

    dp = FileDevicePath(self->DeviceHandle, SETUP_PATH);
    if (!dp) {
        Print(L"[!] cannot build device path for setup.efi\n");
        return EFI_OUT_OF_RESOURCES;
    }

    s = uefi_call_wrapper(BS->LoadImage, 6,
                          FALSE,          /* BootPolicy: 手动加载 */
                          ImageHandle,    /* ParentImageHandle */
                          dp,
                          NULL, 0,        /* SourceBuffer=NULL → 固件读文件 */
                          &loaded_image);
    if (EFI_ERROR(s)) {
        Print(L"[!] LoadImage(setup.efi) failed: 0x%lx\n", s);
        FreePool(dp);
        return s;
    }

    /* 把 boot_info 指针塞进 setup 镜像的 LoadOptions:
     * setup 侧 HandleProtocol(其 ImageHandle, LoadedImage) 即可取回 */
    s = uefi_call_wrapper(BS->HandleProtocol, 3,
                          loaded_image, &LoadedImageProtocol, (VOID **)&li);
    if (EFI_ERROR(s)) {
        err_check(s, L"HandleProtocol(setup LoadedImage)");
        goto out;
    }
    li->LoadOptionsSize = sizeof(boot_info_t);
    li->LoadOptions     = bi;

    /* 关看门狗:防止 setup 卡死后 5 分钟被固件复位 */
    uefi_call_wrapper(BS->SetWatchdogTimer, 4, 0, 0, 0, NULL);

    Print(L"[*] Starting setup.efi, boot_info @ 0x%lx ...\n", (UINT64)bi);

    s = uefi_call_wrapper(BS->StartImage, 3,
                          loaded_image, &exit_data_size, &exit_data);
    if (EFI_ERROR(s)) {
        Print(L"[!] setup.efi exited with 0x%lx\n", s);
        if (exit_data_size && exit_data)
            Print(L"    exit msg: %s\n", exit_data);
    } else {
        Print(L"[*] setup.efi returned EFI_SUCCESS\n");
    }

out:
    FreePool(dp);
    return s;
}

/* ================================================================= */
EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
    EFI_STATUS   s;
    boot_info_t *bi = NULL;

    InitializeLib(ImageHandle, SystemTable);

    Print(L"\n== baos boot: collecting hardware info ==\n");

    s = uefi_call_wrapper(BS->AllocatePool, 3,
                          EfiLoaderData, sizeof(boot_info_t), (VOID **)&bi);
    if (EFI_ERROR(s)) {
        Print(L"[!] cannot allocate boot_info\n");
        return s;
    }
    ZeroMem(bi, sizeof(boot_info_t));
    bi->magic     = BOOT_INFO_MAGIC;
    bi->magic_end = BOOT_INFO_MAGIC;

    collect_firmware(bi);
    collect_smbios(bi);
    collect_display(bi);
    collect_time(bi);
    collect_memory(bi);
    collect_disks(bi);
    collect_self(bi, ImageHandle);

    Print(L"== done, jumping to setup ==\n");

    s = jump_to_setup(ImageHandle, bi);

    /* setup 返回(或失败)后落回这里 */
    FreePool(bi);
    return s;
}
