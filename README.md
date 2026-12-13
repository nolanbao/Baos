# Baos

Baos is a toy x86-64 UEFI operating system written from scratch in C and a tiny bit of GNU assembly. It boots through OVMF/UEFI using **gnu-efi**, hands hardware information from a boot loader to a setup stage, switches to its own GDT/IDT/TSS and 4-level page tables, exits UEFI boot services, and jumps to a freestanding kernel that prints `Hello!` to the GOP framebuffer.

> **Recommended build environment:** Ubuntu 24.04 (x86-64). Other distributions may have different gnu-efi / OVMF paths or linker behavior.

---

## Architecture & Boot Flow

```mermaid
flowchart LR
    A[OVMF / UEFI] --> B[BOOTX64.EFI<br/>src/boot/boot.c]
    B -->|LoadOptions: boot_info_t| C[SETUP.EFI<br/>src/boot/setup.c]
    C -->|Load \kernel.elf| D[kernel_entry<br/>src/kernel/entry.S]
    D --> E[kmain<br/>src/kernel/kernel.c]
```

1. **Boot stage (`BOOTX64.EFI`)**
   - Collects firmware info (ACPI RSDP 1.0/2.0, SMBIOS 2.x/3.x, MPS), GOP framebuffer mode, RTC time, memory map, block devices, and its own image location.
   - Packs everything into `boot_info_t` (with head/tail magic `0x00BA05B0`) and passes it via `LoadOptions` when starting `\EFI\BOOT\setup.efi`.

2. **Setup stage (`SETUP.EFI`)**
   - Validates `boot_info_t` and loads `\kernel.elf` from the El Torito FAT ESP (via `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL`).
   - Loads `PT_LOAD` segments of the x86-64 `ET_EXEC` kernel at physical address `0x400000`.
   - **GDT / TSS**: Inherits the firmware GDT (so firmware selectors like `CS=0x38` remain valid), appends 64-bit kernel/user code & data descriptors plus a 64-bit TSS (`rsp0` = kernel stack top).
   - **IDT & Paging**: Installs an IDT and builds 4-level page tables (`PML4 → PDPT → 4×PD`) identity-mapping the full **4 GB** with 2 MB pages.
   - **Switch & Exit**: Switches `CR3`, re-fetches the final `GetMemoryMap`, calls `ExitBootServices()`, sets up the kernel stack, and jumps to `kernel_entry` with `kernel_params_t *` in `RDI`.

3. **Kernel (`kernel.elf`)**
   - Freestanding x86-64 (`-ffreestanding -mno-red-zone -mgeneral-regs-only`), linked at `0x400000` with `R E` and `RW` segments on separate 4 KB pages.
   - `kernel_entry` clears FS/GS and enters `kmain`.
   - Implements a 2x-scaled 8x8 ASCII framebuffer console (`kprintf`) and prints `Hello!` together with the received GDT/IDT/TR/CR3/memory-map/RSDP state.

---

## Directory Layout

```text
src/
├── boot/
│   ├── boot.c          # UEFI boot loader (BOOTX64.EFI): collects hardware info
│   ├── setup.c         # UEFI setup (SETUP.EFI): ELF loader, GDT/IDT/TSS, paging, ExitBootServices
│   └── boot_info.h     # Shared boot_info_t & kernel_params_t ABI (UEFI + freestanding)
└── kernel/
    ├── entry.S         # Kernel entry stub (SysV ABI: RDI = kernel_params_t *)
    ├── kernel.c        # Framebuffer kprintf & kmain
    ├── font8x8.h       # 8x8 ASCII bitmap font (0x20..0x7E)
    └── kernel.ld       # Freestanding kernel linker script (base 0x400000)
Makefile                # Builds EFI apps, freestanding kernel, FAT ESP, and ISO
```

---

## Requirements

Install the build tools and OVMF firmware (Ubuntu 24.04):

```bash
sudo apt update
sudo apt install build-essential gnu-efi qemu-system-x86 ovmf xorriso mtools dosfstools
```

---

## Build & Run Commands

| Command | Description |
| --- | --- |
| `make` | Builds `BOOTX64.EFI`, `SETUP.EFI`, `kernel.elf`, and packs `build/baos.iso` |
| `make run` | Runs `build/baos.iso` in QEMU with OVMF (`/usr/share/ovmf/OVMF.fd`) |
| `make uefishell` | Boots a UEFI shell in QEMU using the project directory as a FAT drive |
| `make clean` | Removes all generated files under `build/` |

```bash
make
make run
```

Inside QEMU you should see:

1. Serial/debugcon-style boot log on the UEFI console (`baos boot` → `jumping to setup`).
2. Setup log (`baos setup`: ELF loaded, GDT/IDT/TSS addresses, `switching CR3`).
3. White 2x text rendered at the top-left of the graphical framebuffer starting with **`Hello!`**.

---

## Debugging Tips

- **QEMU screen dump (headless)**: start QEMU with `-qmp unix:/tmp/baos_qmp.sock,server,nowait` and issue `{"execute":"screendump","arguments":{"filename":"/tmp/screen.ppm"}}`.
- **CPU exception trace**: add `-no-reboot -d int,guest_errors -D /tmp/qemu.log` to spot `#GP`, `#PF`, or triple faults right after switching `CR3` or calling `ExitBootServices`.
- **GDB stub**: add `-gdb tcp::12345 -S` and connect with `gdb build/kernel.elf` → `target remote :12345` (kernel symbols start at `0x400000`).
