#include "io.h"
#include "font8x8.h"
#include "../syscall/syscall.h"

/* ---------------------------------------------------------------
 * baos kernel —— 帧缓冲控制台、kprintf 与键盘输入缓冲
 * --------------------------------------------------------------- */

#define KBD_RING_SIZE 256U

static UINT32 *g_fb;
static UINT32 g_width, g_height, g_pitch_px;
static UINT32 g_x, g_y;
static char g_console_buf[512];

/* 键盘环形缓冲区:IRQ1 中断直接写入,kgets 消费 */
static volatile char     g_kbd_ring[KBD_RING_SIZE];
static volatile uint32_t g_kbd_head;
static volatile uint32_t g_kbd_tail;
static volatile int      g_shift_down;
static volatile UINT8    g_last_code;

static void kbd_init(void);
static void fb_write(const char *buf, uint64_t len);

void *io_console_buf(void)
{
    return g_console_buf;
}

uint64_t io_console_write(const void *src, uint64_t len)
{
    if (!src) return 0;
    fb_write((const char *)src, len);
    return len;
}

/* 通过系统调用 1 (SYS_WRITE) 将 len 字节的字符输出到帧缓冲控制台 */
static uint64_t kwrite(const void *src, uint64_t len)
{
    uint64_t ret;
    __asm__ volatile (
        "int $0x80"
        : "=a"(ret)
        : "a"((uint64_t)SYS_WRITE),
          "D"(io_console_buf()),
          "S"((uint64_t)src),
          "d"(len)
        : "memory"
    );
    return ret;
}

void io_init(const kernel_params_t *params)
{
    g_fb       = (UINT32 *)(uintptr_t)params->fb_base;
    g_width    = params->fb_width;
    g_height   = params->fb_height;
    g_pitch_px = params->fb_pitch / 4;
    g_x = g_y  = 0;

    for (UINT32 y = 0; y < g_height; y++)
        for (UINT32 x = 0; x < g_width; x++)
            g_fb[y * g_pitch_px + x] = 0;

    /* 初始化键盘输入缓冲区:此后用户按键由 IRQ1 直接进入环形缓冲区 */
    g_kbd_head   = 0;
    g_kbd_tail   = 0;
    g_shift_down = 0;
    g_last_code  = 0;
    kbd_init();
}

static void fb_put_pixel(UINT32 x, UINT32 y, UINT32 color)
{
    if (x >= g_width || y >= g_height) return;
    g_fb[y * g_pitch_px + x] = color;
}

/* 2x 放大绘制字形,便于屏幕阅读 */
static void fb_draw_glyph_2x(const UINT8 glyph[8], UINT32 x, UINT32 y, UINT32 fg, UINT32 bg)
{
    for (UINT32 r = 0; r < 8; r++) {
        UINT8 bits = glyph[r];
        for (UINT32 c = 0; c < 8; c++) {
            UINT32 color = (bits & (0x80 >> c)) ? fg : bg;
            fb_put_pixel(x + c * 2,     y + r * 2,     color);
            fb_put_pixel(x + c * 2 + 1, y + r * 2,     color);
            fb_put_pixel(x + c * 2,     y + r * 2 + 1, color);
            fb_put_pixel(x + c * 2 + 1, y + r * 2 + 1, color);
        }
    }
}

static void fb_scroll(void)
{
    UINT32 x, y, src;
    if (g_y + 16 < g_height) return;
    /* 向上滚动 16 行 */
    for (y = 0; y < g_height - 16; y++) {
        for (x = 0; x < g_width; x++) {
            src = g_fb[(y + 16) * g_pitch_px + x];
            g_fb[y * g_pitch_px + x] = src;
        }
    }
    for (y = g_height - 16; y < g_height; y++) {
        for (x = 0; x < g_width; x++) {
            g_fb[y * g_pitch_px + x] = 0;
        }
    }
    g_y = g_height - 16;
}

static void fb_putchar(char c)
{
    if (c == '\n') {
        g_x = 0;
        g_y += 16;
        fb_scroll();
    } else if (c == '\b') {
        if (g_x >= 16) {
            g_x -= 16;
            fb_draw_glyph_2x(font8x8[' '], g_x, g_y, 0x00000000, 0x00000000);
        }
    } else {
        if (g_x + 16 > g_width) {
            g_x = 0;
            g_y += 16;
            fb_scroll();
        }
        UINT8 ch = (unsigned char)c;
        if (ch < 32 || ch > 126) ch = '?';
        fb_draw_glyph_2x(font8x8[ch], g_x, g_y, 0x00FFFFFF, 0x00000000);
        g_x += 16;
    }
}

static void fb_write(const char *buf, uint64_t len)
{
    for (uint64_t i = 0; i < len; i++) {
        fb_putchar(buf[i]);
    }
}

static void u64_to_hex(uint64_t v, char *buf)
{
    const char *hex = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        buf[15 - i] = hex[v & 0xF];
        v >>= 4;
    }
    buf[16] = '\0';
}

static void u64_to_dec(uint64_t v, char *buf)
{
    char tmp[24];
    int i = 0;
    if (v == 0) { buf[0] = '0'; buf[1] = '\0'; return; }
    while (v) { tmp[i++] = '0' + (v % 10); v /= 10; }
    for (int j = 0; j < i; j++) buf[j] = tmp[i - 1 - j];
    buf[i] = '\0';
}

void kprintf(const char *fmt, ...)
{
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    char buf[512];
    size_t len = 0;

    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            buf[len++] = *p;
            continue;
        }
        p++;
        char tmp[24];
        const char *s = NULL;
        char ch[2] = {0, 0};
        switch (*p) {
        case 's':
            s = __builtin_va_arg(ap, const char *);
            if (!s) s = "(null)";
            break;
        case 'c':
            ch[0] = (char)__builtin_va_arg(ap, int);
            s = ch;
            break;
        case 'd': {
            int v = __builtin_va_arg(ap, int);
            if (v < 0) {
                buf[len++] = '-';
                u64_to_dec((uint64_t)(-(int64_t)v), tmp);
            } else {
                u64_to_dec((uint64_t)v, tmp);
            }
            s = tmp;
            break;
        }
        case 'u':
            u64_to_dec(__builtin_va_arg(ap, unsigned int), tmp);
            s = tmp;
            break;
        case 'l':
            if (p[1] == 'x') {
                p++;
                tmp[0] = '0'; tmp[1] = 'x';
                u64_to_hex(__builtin_va_arg(ap, uint64_t), tmp + 2);
            } else {
                u64_to_dec(__builtin_va_arg(ap, uint64_t), tmp);
            }
            s = tmp;
            break;
        case 'x':
            tmp[0] = '0'; tmp[1] = 'x';
            u64_to_hex(__builtin_va_arg(ap, uint64_t), tmp + 2);
            s = tmp;
            break;
        case '%':
            ch[0] = '%';
            s = ch;
            break;
        default:
            ch[0] = '%';
            ch[1] = *p;
            if (!*p) ch[1] = '\0';
            s = ch;
            break;
        }
        if (s) {
            while (*s && len < sizeof(buf) - 1) buf[len++] = *s++;
        }
    }
    buf[len] = '\0';
    __builtin_va_end(ap);

    /* 格式化后的整段文本统一走系统调用 1 输出 */
    kwrite(buf, len);
}

/* ==================== 键盘输入(i8042 轮询) ==================== */
#define KBD_DATA_PORT    0x60
#define KBD_STATUS_PORT  0x64
#define KBD_CMD_PORT     0x64

static void kbd_wait_ibf(void)
{
    for (int i = 0; i < 100000; i++) {
        if (!(inb(KBD_STATUS_PORT) & 0x02)) return;
    }
}

/* 使能 i8042 键盘端口与 IRQ1 中断,并清空固件遗留的扫描码 */
static void kbd_init(void)
{
    kbd_wait_ibf();
    outb(0xAE, KBD_CMD_PORT);       /* 使能第一 PS/2 端口 */
    kbd_wait_ibf();
    outb(0x20, KBD_CMD_PORT);       /* 读取控制器命令字节 */
    while (!(inb(KBD_STATUS_PORT) & 0x01)) {}
    UINT8 cmd = inb(KBD_DATA_PORT);

    kbd_wait_ibf();
    outb(0x60, KBD_CMD_PORT);       /* 写回命令字节:开启 IRQ1(bit0=1) */
    kbd_wait_ibf();
    outb(cmd | 0x01, KBD_DATA_PORT);

    while (inb(KBD_STATUS_PORT) & 0x01)
        (void)inb(KBD_DATA_PORT);
}

/* US 键盘 Set 1 扫描码表(未按 Shift / 按住 Shift) */
static const char scancode_normal[128] = {
    [0x01] = 27,
    [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5',
    [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9', [0x0B] = '0',
    [0x0C] = '-', [0x0D] = '=', [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = '\n',
    [0x1E] = 'a', [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g',
    [0x23] = 'h', [0x24] = 'j', [0x25] = 'k', [0x26] = 'l',
    [0x27] = ';', [0x28] = '\'', [0x29] = '`',
    [0x2B] = '\\',
    [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b',
    [0x31] = 'n', [0x32] = 'm', [0x33] = ',', [0x34] = '.', [0x35] = '/',
    [0x39] = ' ',
};

static const char scancode_shift[128] = {
    [0x01] = 27,
    [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$', [0x06] = '%',
    [0x07] = '^', [0x08] = '&', [0x09] = '*', [0x0A] = '(', [0x0B] = ')',
    [0x0C] = '_', [0x0D] = '+', [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'Q', [0x11] = 'W', [0x12] = 'E', [0x13] = 'R', [0x14] = 'T',
    [0x15] = 'Y', [0x16] = 'U', [0x17] = 'I', [0x18] = 'O', [0x19] = 'P',
    [0x1A] = '{', [0x1B] = '}', [0x1C] = '\n',
    [0x1E] = 'A', [0x1F] = 'S', [0x20] = 'D', [0x21] = 'F', [0x22] = 'G',
    [0x23] = 'H', [0x24] = 'J', [0x25] = 'K', [0x26] = 'L',
    [0x27] = ':', [0x28] = '"', [0x29] = '~',
    [0x2B] = '|',
    [0x2C] = 'Z', [0x2D] = 'X', [0x2E] = 'C', [0x2F] = 'V', [0x30] = 'B',
    [0x31] = 'N', [0x32] = 'M', [0x33] = '<', [0x34] = '>', [0x35] = '?',
    [0x39] = ' ',
};

/* IRQ1 键盘中断处理:扫描码转换为字符后直接写入键盘环形缓冲区 */
void io_kbd_irq_handler(void)
{
    UINT8 sc = inb(KBD_DATA_PORT);

    if (sc == 0xE0) { g_last_code = sc; return; }
    if (g_last_code == 0xE0) { g_last_code = 0; return; }

    if (sc == 0x2A || sc == 0x36) { g_shift_down = 1; return; }
    if (sc == 0xAA || sc == 0xB6) { g_shift_down = 0; return; }
    if (sc & 0x80) return;          /* 忽略其他释放码 */

    char c = g_shift_down ? scancode_shift[sc] : scancode_normal[sc];
    if (!c) return;

    uint32_t next = (g_kbd_head + 1U) % KBD_RING_SIZE;
    if (next != g_kbd_tail) {       /* 环形缓冲区满时丢弃新按键 */
        g_kbd_ring[g_kbd_head] = c;
        g_kbd_head = next;
    }
}

/* 从键盘环形缓冲区取一个字符;无数据时开中断 hlt 等待 IRQ1 */
static char kbd_read_char(void)
{
    for (;;) {
        uint32_t tail = g_kbd_tail;
        if (tail != g_kbd_head) {
            char c = g_kbd_ring[tail];
            g_kbd_tail = (tail + 1U) % KBD_RING_SIZE;
            return c;
        }
        __asm__ volatile ("sti; hlt" ::: "memory");
    }
}

/* 通过系统调用 1 (SYS_WRITE) 将 len 字节写入普通内存 */
static uint64_t kwrite_mem(void *dst, const void *src, uint64_t len)
{
    uint64_t ret;
    __asm__ volatile (
        "int $0x80"
        : "=a"(ret)
        : "a"((uint64_t)SYS_WRITE),
          "D"(dst),
          "S"(src),
          "d"(len)
        : "memory"
    );
    return ret;
}

/* 从键盘缓冲区读取一行,回显与编辑后通过 SYS_WRITE 写入 buf 并补 '\0' */
char *kgets(char *buf, size_t size)
{
    if (!buf || size == 0) return NULL;

    char line[KBD_RING_SIZE];
    size_t len = 0;
    for (;;) {
        char c = kbd_read_char();
        if (c == '\n' || c == '\r') {
            kwrite(&c, 1);
            break;
        }
        if (c == '\b') {
            if (len > 0) {
                len--;
                kwrite(&c, 1);
            }
            continue;
        }
        if ((unsigned char)c < 32 || (unsigned char)c >= 127)
            continue;
        if (len + 1 >= sizeof(line))
            continue;               /* 行编辑缓冲已满,丢弃多余按键 */
        if (len + 1 >= size)
            continue;               /* 目标缓冲区已满,等待回车或退格 */
        line[len++] = c;
        kwrite(&c, 1);
    }

    /* 用 write 调用号把缓冲区内容写入用户提供的内存 */
    size_t written = (size_t)kwrite_mem(buf, line, len);
    if (written < size)
        buf[written] = '\0';
    return buf;
}
