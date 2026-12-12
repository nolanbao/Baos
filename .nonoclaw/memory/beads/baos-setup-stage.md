---
id: baos-setup-stage
title: "baos: setup 阶段(接收 boot_info 并初始化环境)"
status: in_progress
priority: high
---
# setup 阶段进展

## 已完成
- `boot_info_t` 抽到共享头 `src/boot/boot_info.h`(boot.c 与
  setup.c 同一份定义,防失同步)
- `src/boot/setup.c` 最简版:取 LoadOptions → 验头/尾 magic
  (0x00BA05B0) → 打印收到的全部硬件情报 → 返回 EFI_SUCCESS
- Makefile:setup 的平行构建规则(SETUP.EFI ← setup.so ← setup.o),
  `mcopy ... build/SETUP.EFI ::/EFI/BOOT/setup.efi` 进 ESP
- QEMU/OVMF 全链路实测通过:boot 打印收集信息 → StartImage →
  setup 打印同源数据(fw/rsdp/smbios/fb/rtc/mem/disks 全部一致)
  → 返回 EFI_SUCCESS 落回 boot

## 下一步(setup 真正要做的事)
1. `ExitBootServices` 前重新 `GetMemoryMap`(boot 传来的已因
   LoadImage 失效,仅参考)
2. 加载内核(路径未定,建议 `\EFI\BAOS\kernel.elf` 或裸二进制)
3. 建页表、跳入 kernel(此后无 UEFI 服务)

## 构建事实(已验证)
- gcc flag: `-I/usr/include/efi -fno-stack-protector -fpic -fshort-wchar -mno-red-zone`
- setup.c 也需 `#include "boot_info.h"`(同目录相对 include)
- `make run` = OVMF + cdrom,SeaBIOS 跑不了 EFI
- 实测交接地址:boot_info @ EfiLoaderData 池(0x61C7018 左右)

## 约定
- 中文注释/交流;UEFI 大驼峰;收集失败仅打印不中止
