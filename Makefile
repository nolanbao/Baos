CEFI = gcc -I/usr/include/efi -fno-stack-protector -fpic -fshort-wchar -mno-red-zone
LEFI = ld -nostdlib -znocombreloc -T /usr/lib/elf_x86_64_efi.lds -shared -Bsymbolic /usr/lib/crt0-efi-x86_64.o
MEFI = objcopy -j .text -j .sdata -j .data -j .dynamic -j .dynsym -j .rel -j .rela -j .reloc --target=efi-app-x86_64

build/BOOTX64.EFI: build/boot.so
	$(MEFI) build/boot.so build/BOOTX64.EFI

build/boot.so: build/boot.o
	$(LEFI) build/boot.o /usr/lib/libefi.a /usr/lib/libgnuefi.a -o build/boot.so

build/boot.o: src/boot/boot.c
	$(CEFI) -c src/boot/boot.c -o build/boot.o

clean:
	rm -rf build/*

uefishell:
	qemu-system-x86_64 -bios /usr/share/ovmf/OVMF.fd -drive format=raw,file=fat:rw:./ -net none
