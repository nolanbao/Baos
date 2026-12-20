# Baos

Baos is a toy x86-64 UEFI operating system written from scratch in C and a tiny bit of GNU assembly. It boots through OVMF/UEFI using **gnu-efi**, hands hardware information from a boot loader to a setup stage, switches to its own GDT/IDT/TSS and 4-level page tables, exits UEFI boot services, and jumps to a freestanding kernel with an `int 0x80` syscall interface (`SYS_POWER_OFF`, `SYS_WRITE`, `SYS_MALLOC`, `SYS_FREE`, `SYS_USLEEP`), an interactive syscall shell, a GOP framebuffer console (`kprintf`/`kgets`), a syscall-backed kernel heap (`kmalloc`), and a 100 Hz PIT timer with TSC microsecond timing (`kusleep`).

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
   - Validates `boot_info_t` and loads `\kernel.elf` from the boot ESP (via `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL`).
   - Loads `PT_LOAD` segments of the x86-64 `ET_EXEC` kernel at physical address `0x400000` (verifying every segment stays below 4 GB).
   - **Low-4 GB allocations**: Page tables, TSS, kernel stack, `kernel_params_t`, and the final memory map buffer are all allocated with `AllocateMaxAddress(< 4 GB)` so the kernel's low-4 GB identity map never faults on machines with >4 GB RAM.
   - **GDT / TSS**: Inherits the firmware GDT (bounds-checked against the local GDT buffer so firmware selectors like `CS=0x38` remain valid), appends 64-bit kernel/user code & data descriptors plus a 64-bit TSS (`rsp0` = kernel stack top).
   - **IDT & Paging**: Installs an IDT and builds 4-level page tables (`PML4 → PDPT → 4×PD`) identity-mapping the full **4 GB** with 2 MB pages. The IOAPIC (`0xFEC00000`) and LAPIC (`0xFEE00000`) huge pages are marked uncacheable (`PCD|PWT`).
   - **Switch & Exit**: Switches `CR3`, re-fetches the final `GetMemoryMap`, calls `ExitBootServices()`, sets up the kernel stack, and jumps to `kernel_entry` with `kernel_params_t *` in `RDI`.

3. **Kernel (`kernel.elf`)**
   - Freestanding x86-64 (`-ffreestanding -mno-red-zone -mgeneral-regs-only`), linked at `0x400000` with `R E` and `RW` segments on separate 4 KB pages.
   - `kernel_entry` clears FS/GS and enters `kmain`.
   - **Syscalls (`syscall/syscall.c`)**: Installs a DPL=3 64-bit interrupt gate at vector `0x80` (`isr_syscall`). Calling convention: `RAX` = syscall number, `RDI`/`RSI`/`RDX` = arguments, return value in `RAX`.
     - `0` (`SYS_POWER_OFF`): parses the ACPI RSDP → XSDT/RSDT → FADT (`x_pm1a_cnt_blk`/`pm1a_cnt_blk` + optional PM1b) via the shared `boot/acpi.h` definitions and scans DSDT AML for `\_S5_` (`SLP_TYPa`, supporting multi-byte `PkgLength` and `Byte`/`Word` prefixes). If the chipset is still in Legacy mode, writes `FADT.SMI_CMD` (`ACPI_ENABLE`) first, then writes SLP_TYP/SLP_EN to both PM1a and PM1b to enter ACPI S5 power-off.
     - `1` (`SYS_WRITE`): renders to the framebuffer console when `RDI` targets the console buffer, otherwise copies `RDX` bytes from `RSI` to `RDI` (`memcpy`-like).
     - `2` (`SYS_MALLOC`): allocates 4 KB-aligned physical pages (`RDI` = size, `RSI` = RWX bits `R=1, W=2, X=4`, enforcing W^X so `W+X` is rejected). Splits 2 MB identity-map huge pages into 4 KB page tables on demand, sets PTE `RW`/`NX` bits (enabling `EFER.NXE`), and returns the base address (or `0` on failure).
     - `3` (`SYS_FREE`): frees pages previously allocated by `SYS_MALLOC` (`RDI` = base address), clears their PTEs, flushes the TLB, and merges the physical pages back into the free pool. Returns the number of pages freed, or `0` for invalid/already-freed addresses. All syscalls use a uniform convention: any failure returns `0`.
     - `4` (`SYS_USLEEP`): sleeps for `RDI` microseconds via `kusleep` (TSC-based, works with both 8259A PIC and LAPIC/x2APIC interrupt delivery), returning `0`.
   - **Syscall Shell (`shell.c`)**: Interactive `syscall>` prompt accepting `<rax> <rdi> <rsi> <rdx>` in decimal or `0x` hex (quoted strings for `write`, defaults missing args to `0`, `exit` to quit).
   - **Console & Keyboard (`io/io.c`)**: 2x-scaled 8x8 ASCII GOP framebuffer console (`kprintf` formats into a buffer and outputs via `SYS_WRITE`), plus IRQ1-driven i8042 PS/2 keyboard input (US Set 1 scancodes converted directly into a ring buffer on interrupt; `kgets` reads the ring buffer, echoes/edits the line, and writes it into the caller's buffer via `SYS_WRITE`).
   - **Memory (`mm/mm.c`)**: Tracks 4 GB `EfiConventionalMemory` free extents from the final UEFI memory map, allocating downward and coalescing adjacent ranges on `SYS_FREE`. Both `kmalloc(size)` and `kfree(ptr)` invoke `SYS_MALLOC(RW)` / `SYS_FREE` directly via inline-assembly `int $0x80`.
   - **Timer (`timer/timer.c`)**: Masks all stale firmware IOAPIC redirection entries, stops/masks any leftover LAPIC timer, remaps the 8259A PIC to `0x20~0x2F` (unmasking IRQ0 and IRQ1), and configures IOAPIC pin 0 for 8259 ExtINT delivery. Enables LAPIC (`x2APIC` via MSR `0x80F` or `xAPIC` via `0xFEE000F0` when CPUID advertises support, falling back to PIC otherwise) and starts the 8254 PIT at 100 Hz. Calibrates the TSC using the ACPI PM Timer (3.579545 MHz, immune to SMIs) when available, falling back to two aligned PIT ticks, and serializes `rdtsc` with `lfence` to provide microsecond-resolution `timer_uptime_us()` and `kusleep(us)` (used by syscall `4`).

---

## Directory Layout

```text
src/
├── boot/
│   ├── boot.c          # UEFI boot loader (BOOTX64.EFI): collects hardware info
│   ├── setup.c         # UEFI setup (SETUP.EFI): ELF loader, low-4G GDT/IDT/TSS, paging, ExitBootServices
│   ├── boot_info.h     # Shared boot_info_t & kernel_params_t ABI (UEFI + freestanding)
│   └── acpi.h          # Shared ACPI RSDP/XSDT/RSDT/FADT definitions + table lookup (boot + kernel)
└── kernel/
    ├── entry.S         # Kernel entry stub & interrupt stubs (isr_irq0/isr_irq1/isr_lapic_timer/isr_default/isr_syscall)
    ├── kernel.c        # kmain: CPU state self-check, heap, keyboard, syscall shell, and timer tests
    ├── syscall/
    │   ├── syscall.c / syscall.h # int 0x80 gate, dispatcher, SYS_POWER_OFF (ACPI S5), SYS_WRITE, SYS_MALLOC (W^X), SYS_FREE, SYS_USLEEP
    ├── shell.c / shell.h # Interactive syscall shell (<rax> <rdi> <rsi> <rdx>)
    ├── io/
    │   ├── io.c / io.h # GOP framebuffer console (kprintf via SYS_WRITE), i8042 keyboard (kgets), port I/O
    │   └── font8x8.h   # 8x8 ASCII bitmap font (0x20..0x7E)
    ├── mm/
    │   ├── mm.c / mm.h # Physical page extent allocator + syscall-backed kmalloc/kfree
    ├── timer/
    │   ├── timer.c / timer.h # 8254 PIT (100 Hz), 8259A PIC / LAPIC (xAPIC/x2APIC), IOAPIC, TSC calibration, kusleep(us)
    └── kernel.ld       # Freestanding kernel linker script (base 0x400000)
Makefile                # Builds EFI apps, freestanding kernel, FAT ESP, hybrid ISO, and GPT USB image
```

---

## Version History

- **v0.3.7**: Real-hardware compatibility hardening — allocate all setup-time structures below 4 GB (`AllocateMaxAddress`), bounds-check GDT copy, mark IOAPIC/LAPIC MMIO uncacheable (`PCD|PWT`), mask all stale IOAPIC redirections, stop/mask firmware LAPIC timer, fix 64-bit FADT field offsets via shared `src/boot/acpi.h`, enable ACPI mode (`SMI_CMD`/`ACPI_ENABLE`) and write PM1a+PM1b for S5 power-off, calibrate TSC via ACPI PM Timer (PIT fallback) with `lfence; rdtsc`, and add a GPT + FAT32 USB image target (`make usbimg` / `make run-usb`).
- **v0.3.4**: Added `SYS_USLEEP` (`4`) and TSC-based `kusleep(us)`.
- **v0.3.3**: IRQ1 keyboard ring buffer and `kgets` line editing via `SYS_WRITE`.

---

## Requirements

Install the build tools and OVMF firmware (Ubuntu 24.04):

```bash
sudo apt update
sudo apt install build-essential gnu-efi qemu-system-x86 ovmf xorriso mtools dosfstools gdisk
```

---

## Build & Run Commands

| Command | Description |
| --- | --- |
| `make` | Builds `BOOTX64.EFI`, `SETUP.EFI`, `kernel.elf`, and packs `build/baos.iso` + `build/baos-usb.img` |
| `make build/baos.iso` | Packs only the bootable El Torito/MBR hybrid ISO image |
| `make usbimg` | Builds a 36 MiB GPT + FAT32 USB image (`\EFI\BOOT\BOOTX64.EFI`, `\kernel.elf`) |
| `make run` | Runs `build/baos.iso` in QEMU with OVMF (`/usr/share/ovmf/OVMF.fd`) |
| `make run-usb` | Runs `build/baos-usb.img` as a QEMU USB mass-storage device |
| `make uefishell` | Boots a UEFI shell in QEMU using the project directory as a FAT drive |
| `make clean` | Removes all generated files under `build/` |

To write the GPT image to a physical USB stick on Linux (replace `/dev/sdX` with your stick):
```bash
sudo dd if=build/baos-usb.img of=/dev/sdX bs=4M status=progress conv=fsync
```

```bash
make
make run
```

Inside QEMU you should see:

1. Serial/debugcon-style boot log on the UEFI console (`baos boot` → `jumping to setup`).
2. Setup log (`baos setup`: ELF loaded, GDT/IDT/TSS addresses, `switching CR3`).
3. White 2x text rendered at the top-left of the graphical framebuffer starting with **`Hello!`**, followed by CPU state, heap self-test, a `syscall write` self-test, active interrupt controller (`PIC` / `xAPIC` / `x2APIC`) with TSC microsecond uptime, and an interactive **`syscall>` shell** (e.g. `1 "hello baos"`, `2 4096 3`, `4 500000` to sleep 500 ms, `0` to power off, or `exit` for 100 Hz `PIT tick` updates every 1,000,000 us).

---

## Debugging Tips

- **QEMU screen dump (headless)**: start QEMU with `-qmp unix:/tmp/baos_qmp.sock,server,nowait` and issue `{"execute":"screendump","arguments":{"filename":"/tmp/screen.ppm"}}`.
- **CPU exception trace**: add `-no-reboot -d int,guest_errors -D /tmp/qemu.log` to spot `#GP`, `#PF`, or triple faults right after switching `CR3` or calling `ExitBootServices`.
- **GDB stub**: add `-gdb tcp::12345 -S` and connect with `gdb build/kernel.elf` → `target remote :12345` (kernel symbols start at `0x400000`).
