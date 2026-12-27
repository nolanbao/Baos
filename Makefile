all: build/baos.iso build/baos-usb.img

CEFI = gcc -I/usr/include/efi -DHAVE_USE_MS_ABI -fno-stack-protector -fpic -fshort-wchar -mno-red-zone
LEFI = ld -nostdlib -znocombreloc -T /usr/lib/elf_x86_64_efi.lds -shared -Bsymbolic /usr/lib/crt0-efi-x86_64.o
MEFI = objcopy -j .text -j .sdata -j .data -j .rodata -j .dynamic -j .dynsym -j .rel -j .rela -j .reloc -O efi-app-x86_64

# 内核: freestanding x86-64,无栈保护/无 SIMD/无 red zone
KCFLAGS = -DBAOS_KERNEL -ffreestanding -fno-stack-protector -fno-builtin -mno-red-zone -mgeneral-regs-only -O2 -Wall
KLDFLAGS = -nostdlib -T src/kernel/kernel.ld
OVMF ?= /usr/share/ovmf/OVMF.fd

build/baos.iso: build/BOOTX64.EFI build/SETUP.EFI build/kernel.elf
	dd if=/dev/zero of=build/efi.img bs=1M count=10
	mkfs.vfat build/efi.img
	mmd -i build/efi.img ::/EFI
	mmd -i build/efi.img ::/EFI/BOOT
	mcopy -i build/efi.img build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i build/efi.img build/SETUP.EFI ::/EFI/BOOT/setup.efi
	mcopy -i build/efi.img build/kernel.elf ::/kernel.elf
	mkdir -p build/iso_root/EFI/BOOT
	cp build/efi.img build/iso_root/efi.img
	cp build/kernel.elf build/iso_root/kernel.elf
	xorriso -as mkisofs \
		-o build/baos.iso \
		-e efi.img \
		-no-emul-boot \
		-append_partition 2 0xef build/iso_root/efi.img \
		build/iso_root/

# 真机 U 盘镜像: GPT 分区表 + 34 MiB FAT32 ESP(\EFI\BOOT\BOOTX64.EFI)
# 写入 U 盘: sudo dd if=build/baos-usb.img of=/dev/sdX bs=4M status=progress conv=fsync
USB_IMG_SECTORS = 73728
ESP_START_LBA   = 2048
ESP_SECTORS     = 69632

build/baos-usb.img: build/BOOTX64.EFI build/SETUP.EFI build/kernel.elf
	dd if=/dev/zero of=build/usb_esp.img bs=512 count=$(ESP_SECTORS) status=none
	mkfs.vfat -F 32 -n BAOS build/usb_esp.img >/dev/null
	mmd -i build/usb_esp.img ::/EFI ::/EFI/BOOT
	mcopy -i build/usb_esp.img build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i build/usb_esp.img build/SETUP.EFI ::/EFI/BOOT/setup.efi
	mcopy -i build/usb_esp.img build/kernel.elf ::/kernel.elf
	dd if=/dev/zero of=$@ bs=512 count=$(USB_IMG_SECTORS) status=none
	sgdisk -Z $@ >/dev/null
	sgdisk -n 1:$(ESP_START_LBA):+$(ESP_SECTORS)s -t 1:EF00 -c 1:BAOS $@ >/dev/null
	dd if=build/usb_esp.img of=$@ bs=512 seek=$(ESP_START_LBA) conv=notrunc status=none

usbimg: build/baos-usb.img

.PHONY: all build run run-usb usbimg clean uefishell

build:
	mkdir -p $@

build/BOOTX64.EFI: build/boot.so
	$(MEFI) build/boot.so build/BOOTX64.EFI

build/SETUP.EFI: build/setup.so
	$(MEFI) build/setup.so build/SETUP.EFI

build/boot.so: build/boot.o
	$(LEFI) build/boot.o /usr/lib/libefi.a /usr/lib/libgnuefi.a -o build/boot.so

build/setup.so: build/setup.o
	$(LEFI) build/setup.o /usr/lib/libefi.a /usr/lib/libgnuefi.a -o build/setup.so

build/boot.o: src/boot/boot.c src/boot/boot_info.h | build
	$(CEFI) -c src/boot/boot.c -o build/boot.o

build/setup.o: src/boot/setup.c src/boot/boot_info.h src/boot/acpi.h | build
	$(CEFI) -c src/boot/setup.c -o build/setup.o

build/kernel.elf: build/kernel.o build/io.o build/mm.o build/timer.o build/syscall.o build/shell.o build/entry.o src/kernel/kernel.ld
	ld $(KLDFLAGS) build/entry.o build/kernel.o build/io.o build/mm.o build/timer.o build/syscall.o build/shell.o -o build/kernel.elf

build/kernel.o: src/kernel/kernel.c src/kernel/io/io.h src/kernel/mm/mm.h src/kernel/timer/timer.h src/boot/boot_info.h | build
	gcc $(KCFLAGS) -c src/kernel/kernel.c -o build/kernel.o

build/io.o: src/kernel/io/io.c src/kernel/io/io.h src/kernel/io/font8x8.h src/boot/boot_info.h | build
	gcc $(KCFLAGS) -c src/kernel/io/io.c -o build/io.o

build/mm.o: src/kernel/mm/mm.c src/kernel/mm/mm.h src/kernel/syscall/syscall.h src/boot/boot_info.h | build
	gcc $(KCFLAGS) -c src/kernel/mm/mm.c -o build/mm.o

build/timer.o: src/kernel/timer/timer.c src/kernel/timer/timer.h src/kernel/io/io.h src/boot/boot_info.h src/boot/acpi.h | build
	gcc $(KCFLAGS) -c src/kernel/timer/timer.c -o build/timer.o

build/syscall.o: src/kernel/syscall/syscall.c src/kernel/syscall/syscall.h src/kernel/io/io.h src/kernel/timer/timer.h src/boot/boot_info.h src/boot/acpi.h | build
	gcc $(KCFLAGS) -c src/kernel/syscall/syscall.c -o build/syscall.o

build/shell.o: src/kernel/shell.c src/kernel/shell.h src/kernel/syscall/syscall.h src/kernel/io/io.h src/boot/boot_info.h | build
	gcc $(KCFLAGS) -c src/kernel/shell.c -o build/shell.o

build/entry.o: src/kernel/entry.S | build
	gcc -c src/kernel/entry.S -o build/entry.o

clean:
	rm -rf build/*

run: build/baos.iso
	qemu-system-x86_64 -bios $(OVMF) -cdrom build/baos.iso -net none

run-usb: build/baos-usb.img
	qemu-system-x86_64 -bios $(OVMF) -device qemu-xhci \
		-drive id=usbstick,if=none,file=build/baos-usb.img,format=raw \
		-device usb-storage,drive=usbstick -net none

uefishell:
	qemu-system-x86_64 -bios $(OVMF) -drive format=raw,file=fat:rw:./ -net none
