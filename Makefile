CEFI = gcc -I/usr/include/efi -fno-stack-protector -fpic -fshort-wchar -mno-red-zone
LEFI = ld -nostdlib -znocombreloc -T /usr/lib/elf_x86_64_efi.lds -shared -Bsymbolic /usr/lib/crt0-efi-x86_64.o
MEFI = objcopy -j .text -j .sdata -j .data -j .dynamic -j .dynsym -j .rel -j .rela -j .reloc --target=efi-app-x86_64

build/baos.iso: build/BOOTX64.EFI build/SETUP.EFI
	dd if=/dev/zero of=build/efi.img bs=1M count=10
	mkfs.vfat build/efi.img
	mmd -i build/efi.img ::/EFI
	mmd -i build/efi.img ::/EFI/BOOT
	mcopy -i build/efi.img build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i build/efi.img build/SETUP.EFI ::/EFI/BOOT/setup.efi
	mkdir -p build/iso_root/EFI/BOOT
	cp build/efi.img build/iso_root/efi.img
	xorriso -as mkisofs \
		-o build/baos.iso \
		-e efi.img \
		-no-emul-boot \
		-append_partition 2 0xef build/iso_root/efi.img \
		build/iso_root/

build/BOOTX64.EFI: build/boot.so
	$(MEFI) build/boot.so build/BOOTX64.EFI

build/SETUP.EFI: build/setup.so
	$(MEFI) build/setup.so build/SETUP.EFI

build/boot.so: build/boot.o
	$(LEFI) build/boot.o /usr/lib/libefi.a /usr/lib/libgnuefi.a -o build/boot.so

build/setup.so: build/setup.o
	$(LEFI) build/setup.o /usr/lib/libefi.a /usr/lib/libgnuefi.a -o build/setup.so

build/boot.o: src/boot/boot.c src/boot/boot_info.h
	$(CEFI) -c src/boot/boot.c -o build/boot.o

build/setup.o: src/boot/setup.c src/boot/boot_info.h
	$(CEFI) -c src/boot/setup.c -o build/setup.o

clean:
	rm -rf build/*

run: build/baos.iso
	qemu-system-x86_64 -bios /usr/share/ovmf/OVMF.fd -cdrom build/baos.iso -net none

uefishell:
	qemu-system-x86_64 -bios /usr/share/ovmf/OVMF.fd -drive format=raw,file=fat:rw:./ -net none
