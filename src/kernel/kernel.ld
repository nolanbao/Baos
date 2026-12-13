OUTPUT_FORMAT("elf64-x86-64")
ENTRY(kernel_entry)

SECTIONS
{
    /* 恒等映射低地址:Setup 从 4MB 起加载,避开 1MB 以下的 BIOS/EBDA 区 */
    . = 0x400000;

    .text : {
        *(.text*)
    }

    .rodata : {
        *(.rodata*)
    }

    /* 可写段独立 4KB 页对齐,避免生成 RWX 段 */
    . = ALIGN(0x1000);
    .data : {
        *(.data*)
    }

    .bss : {
        *(.bss*)
        *(COMMON)
    }
}
