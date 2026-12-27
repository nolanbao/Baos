#include <stdint.h>
#include "../boot/boot_info.h"
#include "io/io.h"
#include "mm/mm.h"
#include "timer/timer.h"
#include "syscall/syscall.h"
#include "shell.h"

/* ---------------------------------------------------------------
 * baos kernel —— 独立运行阶段(UEFI Boot Services 已关闭)
 * 入口:kernel_entry(汇编桩) → kmain(kernel_params_t *params)
 * --------------------------------------------------------------- */

/* ==================== 1. CPU 环境自检 ==================== */
static uint64_t read_cr3(void)
{
    uint64_t v;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(v));
    return v;
}

static void read_gdtr(uint16_t *limit, uint64_t *base)
{
    struct __attribute__((packed)) { uint16_t lim; uint64_t base; } gdtr;
    __asm__ volatile ("sgdt %0" : "=m"(gdtr));
    *limit = gdtr.lim;
    *base  = gdtr.base;
}

static void read_idtr(uint16_t *limit, uint64_t *base)
{
    struct __attribute__((packed)) { uint16_t lim; uint64_t base; } idtr;
    __asm__ volatile ("sidt %0" : "=m"(idtr));
    *limit = idtr.lim;
    *base  = idtr.base;
}

/* ==================== 3. 内核入口 ==================== */
void kmain(kernel_params_t *params)
{
    uint16_t gdtr_lim, idtr_lim, tr;
    uint64_t gdtr_base, idtr_base;

    if (!params || params->magic != KERNEL_PARAMS_MAGIC) {
        while (1) __asm__ volatile ("hlt");
    }

    io_init(params);
    syscall_init(params);

    kprintf("Hello!\n");
    kprintf("baos kernel started (UEFI Boot Services exited).\n");
    kprintf("RSP0  = %lx  CR3 = %lx\n", params->kernel_stack_top, read_cr3());
    read_gdtr(&gdtr_lim, &gdtr_base);
    read_idtr(&idtr_lim, &idtr_base);
    __asm__ volatile ("str %0" : "=r"(tr));
    kprintf("GDT   = %lx (lim=%x, param=%lx)\n", gdtr_base, gdtr_lim, params->gdt_base);
    kprintf("IDT   = %lx (lim=%x, param=%lx)\n", idtr_base, idtr_lim, params->idt_base);
    kprintf("TR    = %x (TSS sel=%x)\n", tr, params->tss_selector);
    kprintf("MMap  = %lu entries, RAM = %lu MB\n",
            params->mmap_entries, params->usable_ram_bytes >> 20);
    kprintf("RSDP  = %lx\n", params->rsdp);
    kprintf("Kernel= [%lx, %lx)\n", params->kernel_start, params->kernel_end);

    /* ==================== 3. kmalloc / kfree 测试 ==================== */
    mm_init(params);
    void *p1 = kmalloc(100);
    void *p2 = kmalloc(2048);
    void *p3 = kmalloc(4096);
    int ok = (p1 && p2 && p3) &&
             (((uintptr_t)p1 & 15) == 0) &&
             (((uintptr_t)p2 & 15) == 0);

    if (p1) {
        for (int i = 0; i < 100; i++) ((UINT8 *)p1)[i] = (UINT8)(i * 7);
        for (int i = 0; i < 100; i++)
            if (((UINT8 *)p1)[i] != (UINT8)(i * 7)) ok = 0;
    }

    kfree(p2);          /* 释放中间块,供后续分配复用 */
    void *p4 = kmalloc(1024);
    ok = ok && (p4 != NULL);
    kfree(p4);
    kfree(p1);
    kfree(p3);
    kfree(p1);          /* 重复释放应被安全忽略 */

    void *arr[64];
    int stress = 1;
    for (int i = 0; i < 64; i++) {
        arr[i] = kmalloc(32 + (i % 7) * 48);
        if (!arr[i]) stress = 0;
    }
    for (int i = 0; i < 64; i++) kfree(arr[i]);
    void *reused = kmalloc(32);     /* 验证 SYS_FREE 回收的物理页可被复用 */
    ok = ok && (reused != NULL);
    kfree(reused);

    kprintf("Heap  = %s (p1=%lx, align=%s, stress=%s)\n",
            ok ? "OK" : "FAIL", (uint64_t)(uintptr_t)p1,
            (((uintptr_t)p1 & 15) == 0) ? "16B" : "bad",
            stress ? "OK" : "FAIL");

    /* ==================== 4. 系统调用测试(int 0x80) ==================== */
    static char sys_src[] = "hello from syscall write!";
    char        sys_dst[64] = {0};
    uint64_t    written;
    __asm__ volatile (
        "int $0x80"
        : "=a"(written)
        : "a"((uint64_t)SYS_WRITE),
          "D"((uint64_t)sys_dst),
          "S"((uint64_t)sys_src),
          "d"((uint64_t)(sizeof(sys_src) - 1))
        : "memory"
    );
    if (written >= sizeof(sys_dst)) written = sizeof(sys_dst) - 1;
    sys_dst[written] = '\0';
    kprintf("syscall write: ret=%lu, dst=\"%s\"\n", written, sys_dst);

    /* ==================== 5. 系统调用 Shell(先启动 PIT/APIC 与键盘中断) ==================== */
    timer_init(params);
    kprintf("Timer = %s, TSC uptime=%lu us\n",
            timer_has_apic() == 2 ? "x2APIC" : (timer_has_apic() == 1 ? "xAPIC" : "PIC"),
            timer_uptime_us());
    shell_run();

    /* ==================== 6. PIT 时钟中断测试(微秒级睡眠) ==================== */
    for (int i = 0;; i++) {
        kusleep(1000000ULL);
        kprintf("PIT tick: %lu (%lu us)\n",
                (uint64_t)timer_ticks(), timer_uptime_us());
    }

    for (;;) __asm__ volatile ("cli; hlt");
}
