#include "timer.h"
#include "../io/io.h"

/* ---------------------------------------------------------------
 * baos kernel —— 8254 PIT 时钟中断 + 8259A PIC / APIC + TSC 微秒计时
 *
 * 向量分配:
 *   0x00~0x1F : CPU 异常(由 entry.S 的默认桩兜底)
 *   0x20~0x27 : 主 PIC IRQ0~IRQ7(IRQ0 = PIT, IRQ1 = 键盘)
 *   0x28~0x2F : 从 PIC IRQ8~IRQ15
 *   0x30      : LAPIC 定时器向量(预留)
 *   0xFF      : LAPIC Spurious 向量
 *
 * 微秒计时:启动时用 PIT 100 Hz 中断校准 TSC 频率,再通过 rdtsc 提供
 * 微秒级 uptime 与 kusleep;无论使用 8259A PIC 还是 APIC 均可工作。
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
#define LAPIC_TIMER_VECTOR  0x30
#define LAPIC_SPURIOUS_VEC  0xFF

#define IOAPIC_BASE         0xFEC00000ULL
#define IOAPIC_IOREGSEL     (*(volatile uint32_t *)(uintptr_t)(IOAPIC_BASE + 0x00))
#define IOAPIC_IOWIN        (*(volatile uint32_t *)(uintptr_t)(IOAPIC_BASE + 0x10))

#define MSR_IA32_APIC_BASE  0x1B
#define MSR_IA32_X2APIC_SIVR 0x80F
#define APIC_BASE_ENABLE    (1ULL << 11)
#define APIC_BASE_X2APIC    (1ULL << 10)
#define LAPIC_SVR_ENABLE    0x100U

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
static uint64_t          g_tsc_hz;
static int               g_apic_mode;
static idt_gate_t       *g_idt;

/* entry.S 中定义的中断入口桩 */
extern void isr_irq0(void);
extern void isr_irq1(void);
extern void isr_default(void);

static inline uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t val)
{
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"((uint32_t)val), "d"((uint32_t)(val >> 32)));
}

static void cpuid(uint32_t leaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx)
{
    __asm__ volatile ("cpuid"
                      : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                      : "a"(leaf), "c"(0));
}

/* 检测并启用 APIC:优先 x2APIC,其次 xAPIC;均不可用时回退 8259A PIC */
static void apic_init(void)
{
    uint32_t eax, ebx, ecx, edx;
    cpuid(1, &eax, &ebx, &ecx, &edx);
    if (ecx & (1U << 21)) {                 /* CPUID.01h:ECX[21] = x2APIC */
        wrmsr(MSR_IA32_APIC_BASE, rdmsr(MSR_IA32_APIC_BASE) | APIC_BASE_ENABLE | APIC_BASE_X2APIC);
        wrmsr(MSR_IA32_X2APIC_SIVR, LAPIC_SPURIOUS_VEC | LAPIC_SVR_ENABLE);
        g_apic_mode = 2;
    } else if (edx & (1U << 9)) {           /* CPUID.01h:EDX[9] = xAPIC */
        volatile uint32_t *lapic_svr = (volatile uint32_t *)(uintptr_t)0xFEE000F0ULL;
        uint64_t base = rdmsr(MSR_IA32_APIC_BASE);
        wrmsr(MSR_IA32_APIC_BASE, base | APIC_BASE_ENABLE);
        *lapic_svr = LAPIC_SPURIOUS_VEC | LAPIC_SVR_ENABLE;
        g_apic_mode = 1;
    }
}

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

    /* 开放 IRQ0(PIT)与 IRQ1(键盘),键盘中断将按键写入 io.c 环形缓冲区 */
    outb(0xF4, PIC1_DATA);
}

void timer_init(const kernel_params_t *params)
{
    idtr_t idtr;
    __asm__ volatile ("sidt %0" : "=m"(idtr));
    g_idt = (idt_gate_t *)(uintptr_t)idtr.base;
    if (!g_idt) g_idt = (idt_gate_t *)(uintptr_t)params->idt_base;
    uint16_t cs = find_kernel_cs(params);

    /* 安装默认异常兜底与 IRQ0/IRQ1 中断门(使用中断门,进入时硬件自动清 IF) */
    for (int v = 0; v < 32; v++)
        idt_set_gate((uint8_t)v, cs, isr_default, 0x8E);
    idt_set_gate(IRQ_PIT, cs, isr_irq0, 0x8E);
    idt_set_gate(IRQ_KEYBOARD, cs, isr_irq1, 0x8E);
    idt_set_gate(LAPIC_TIMER_VECTOR, cs, isr_default, 0x8E);

    g_apic_mode = 0;
    pic_remap();
    apic_init();            /* 优先启用 x2APIC/xAPIC,不可用时保留 8259A PIC 路径 */

    /* 配置 PIT 通道 0: 模式 3(方波), 先低后高字节, 二进制计数 */
    g_ticks = 0;
    uint16_t divisor = (uint16_t)(PIT_BASE_FREQ / PIT_HZ);
    outb(0x36, PIT_CMD_PORT);
    outb((uint8_t)(divisor & 0xFF), PIT_CH0_PORT);
    outb((uint8_t)((divisor >> 8) & 0xFF), PIT_CH0_PORT);

    /* 用 PIT 100 Hz 中断校准 TSC 频率:先对齐到下一个完整 tick 边界,
     * 再测量完整 2 个 tick(20 ms)的 TSC 差值,避免半周期误差 */
    __asm__ volatile ("sti");
    uint64_t start_tick = g_ticks;
    while (g_ticks == start_tick)
        __asm__ volatile ("hlt");
    start_tick = g_ticks;
    uint64_t t0 = rdtsc();
    while (g_ticks - start_tick < 2)
        __asm__ volatile ("hlt");
    uint64_t t1 = rdtsc();
    g_tsc_hz = ((t1 - t0) * PIT_HZ) / 2;
}

/* 由 entry.S 中断桩调用 */
void isr_dispatch(uint64_t vector)
{
    if (vector == IRQ_PIT) {
        g_ticks++;
        outb(PIC_EOI, PIC1_CMD);
    } else if (vector == IRQ_KEYBOARD) {
        io_kbd_irq_handler();
        outb(PIC_EOI, PIC1_CMD);
    } else if (vector < 32) {
        /* 未处理 CPU 异常:关中断并停机,避免在固件 IDT 中崩溃 */
        for (;;) __asm__ volatile ("cli; hlt");
    } else if (g_apic_mode) {
        /* APIC 模式下确认 LAPIC EOI(0xFEE000B0 / x2APIC MSR 0x80B) */
        if (g_apic_mode == 2) {
            wrmsr(0x80B, 0);
        } else {
            *(volatile uint32_t *)(uintptr_t)0xFEE000B0ULL = 0;
        }
    }
}

uint64_t timer_ticks(void)
{
    return g_ticks;
}

int timer_has_apic(void)
{
    return g_apic_mode;
}

/* 基于校准后的 TSC 返回微秒级运行时间 */
uint64_t timer_uptime_us(void)
{
    if (!g_tsc_hz) return g_ticks * (1000000ULL / PIT_HZ);
    uint64_t tsc = rdtsc();
    /* 拆成 (tsc / hz) * 1e6 + (tsc % hz) * 1e6 / hz,避免 64 位乘法溢出 */
    return (tsc / g_tsc_hz) * 1000000ULL + ((tsc % g_tsc_hz) * 1000000ULL) / g_tsc_hz;
}

uint64_t timer_uptime_ms(void)
{
    return timer_uptime_us() / 1000ULL;
}

/* 微秒级睡眠:通过 TSC 判断到期,开中断时用 hlt 等待硬件中断唤醒(兼容 PIC/APIC) */
void kusleep(uint64_t us)
{
    if (!us) return;
    uint64_t target = timer_uptime_us() + us;
    uint64_t rflags;
    __asm__ volatile ("pushfq; pop %0" : "=r"(rflags));

    while ((int64_t)(timer_uptime_us() - target) < 0) {
        if (rflags & 0x200ULL) {
            __asm__ volatile ("hlt");
        } else {
            __asm__ volatile ("pause");
        }
    }
}
