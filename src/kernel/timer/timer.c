#include "timer.h"
#include "../io/io.h"

/* ---------------------------------------------------------------
 * baos kernel —— 8254 PIT 时钟中断 + 8259A PIC + IDT 中断门
 *
 * 向量分配:
 *   0x00~0x1F : CPU 异常(由 entry.S 的默认桩兜底)
 *   0x20~0x27 : 主 PIC IRQ0~IRQ7(IRQ0 = PIT, IRQ1 = 键盘)
 *   0x28~0x2F : 从 PIC IRQ8~IRQ15
 * --------------------------------------------------------------- */

#define PIT_BASE_FREQ       1193182U
#define PIT_CMD_PORT        0x43
#define PIT_CH0_PORT        0x40

#define PIC1_CMD            0x20
#define PIC1_DATA           0x21
#define PIC2_CMD            0xA0
#define PIC2_DATA           0xA1
#define PIC_EOI             0x20

#define PIC_VECTOR_BASE     0x20
#define IRQ_PIT             0x20
#define IRQ_KEYBOARD        0x21

#define IOAPIC_BASE         0xFEC00000ULL
#define IOAPIC_IOREGSEL     (*(volatile uint32_t *)(uintptr_t)(IOAPIC_BASE + 0x00))
#define IOAPIC_IOWIN        (*(volatile uint32_t *)(uintptr_t)(IOAPIC_BASE + 0x10))

typedef struct __attribute__((packed)) {
    uint16_t offset_lo;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_hi;
    uint32_t reserved;
} idt_gate_t;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} idtr_t;

static volatile uint64_t g_ticks;
static idt_gate_t       *g_idt;

/* entry.S 中定义的中断入口桩 */
extern void isr_irq0(void);
extern void isr_irq1(void);
extern void isr_default(void);

static void idt_set_gate(uint8_t vec, uint16_t cs_sel, void (*handler)(void), uint8_t type_attr)
{
    uint64_t addr = (uint64_t)(uintptr_t)handler;
    g_idt[vec].offset_lo  = (uint16_t)(addr & 0xFFFF);
    g_idt[vec].selector   = cs_sel;
    g_idt[vec].ist        = 0;
    g_idt[vec].type_attr  = type_attr;          /* 0x8E = Present, DPL=0, 64 位中断门 */
    g_idt[vec].offset_mid = (uint16_t)((addr >> 16) & 0xFFFF);
    g_idt[vec].offset_hi  = (uint32_t)(addr >> 32);
    g_idt[vec].reserved   = 0;
}

/* 在继承后的 GDT 中定位 64 位内核代码段(0x00AF9A000000FFFF) */
static uint16_t find_kernel_cs(const kernel_params_t *params)
{
    const uint64_t *gdt = (const uint64_t *)(uintptr_t)params->gdt_base;
    for (uint32_t i = 1; i <= (params->gdt_limit / 8); i++) {
        if (gdt[i] == 0x00AF9A000000FFFFULL)
            return (uint16_t)(i * 8);
    }
    return 0x38;    /* OVMF 默认 64 位代码段兜底 */
}

static void pic_remap(void)
{
    /* 先全屏蔽 IRQ,清空挂起状态 */
    outb(0x11, PIC1_CMD);
    outb(0x11, PIC2_CMD);
    outb(PIC_VECTOR_BASE, PIC1_DATA);
    outb(PIC_VECTOR_BASE + 8, PIC2_DATA);
    outb(0x04, PIC1_DATA);
    outb(0x02, PIC2_DATA);
    outb(0x01, PIC1_DATA);
    outb(0x01, PIC2_DATA);
    outb(0xFF, PIC1_DATA);
    outb(0xFF, PIC2_DATA);

    /* Q35 平台上 8259 PIC 的 INT 输出接在 IOAPIC pin 0:
     * 设为电平触发(Level)、Fixed、向量 0x20、物理目标 CPU0 并解除屏蔽。
     * 电平触发可保证 8259 INT 持续为高时中断持续投递,不会丢失边沿。 */
    IOAPIC_IOREGSEL = 0x10;
    IOAPIC_IOWIN    = 0x00004020;
    IOAPIC_IOREGSEL = 0x11;
    IOAPIC_IOWIN    = 0x00000000;

    /* 最后仅开放 IRQ0(PIT),键盘仍由 io.c 轮询读取 */
    outb(0xFE, PIC1_DATA);
}

void timer_init(const kernel_params_t *params)
{
    idtr_t idtr;
    __asm__ volatile ("sidt %0" : "=m"(idtr));
    g_idt = (idt_gate_t *)(uintptr_t)idtr.base;
    if (!g_idt) g_idt = (idt_gate_t *)(uintptr_t)params->idt_base;
    uint16_t cs = find_kernel_cs(params);

    /* 安装默认异常兜底与 IRQ0 中断门(使用中断门,进入时硬件自动清 IF) */
    for (int v = 0; v < 32; v++)
        idt_set_gate((uint8_t)v, cs, isr_default, 0x8E);
    idt_set_gate(IRQ_PIT, cs, isr_irq0, 0x8E);
    idt_set_gate(IRQ_KEYBOARD, cs, isr_irq1, 0x8E);

    pic_remap();

    /* 配置 PIT 通道 0: 模式 3(方波), 先低后高字节, 二进制计数 */
    g_ticks = 0;
    uint16_t divisor = (uint16_t)(PIT_BASE_FREQ / PIT_HZ);
    outb(0x36, PIT_CMD_PORT);
    outb((uint8_t)(divisor & 0xFF), PIT_CH0_PORT);
    outb((uint8_t)((divisor >> 8) & 0xFF), PIT_CH0_PORT);

    __asm__ volatile ("sti");
}

/* 由 entry.S 中断桩调用 */
void isr_dispatch(uint64_t vector)
{
    if (vector == IRQ_PIT) {
        g_ticks++;
        outb(PIC_EOI, PIC1_CMD);
    } else if (vector == IRQ_KEYBOARD) {
        /* 键盘中断暂由 io.c 轮询读取;这里只读掉数据并发送 EOI,避免中断风暴 */
        (void)inb(0x60);
        outb(PIC_EOI, PIC1_CMD);
    } else if (vector < 32) {
        /* 未处理 CPU 异常:关中断并停机,避免在固件 IDT 中崩溃 */
        for (;;) __asm__ volatile ("cli; hlt");
    }
}

uint64_t timer_ticks(void)
{
    return g_ticks;
}

uint64_t timer_uptime_ms(void)
{
    return g_ticks * (1000ULL / PIT_HZ);
}

void timer_sleep_ms(uint64_t ms)
{
    uint64_t target = g_ticks + (ms * PIT_HZ + 999ULL) / 1000ULL;
    while ((int64_t)(g_ticks - target) < 0) {
        __asm__ volatile ("hlt");
    }
}
