#include "io.h"
#include "font8x8.h"

/* ---------------------------------------------------------------
 * baos kernel —— 帧缓冲控制台与 kprintf
 * --------------------------------------------------------------- */

static UINT32 *g_fb;
static UINT32 g_width, g_height, g_pitch_px;
static UINT32 g_x, g_y;

static void kbd_init(void);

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

static void fb_puts(const char *s)
{
    while (*s) {
        fb_putchar(*s++);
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
    char buf[24];

    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            char ch[2] = {*p, 0};
            fb_puts(ch);
            continue;
        }
        p++;
        switch (*p) {
        case 's': fb_puts(__builtin_va_arg(ap, const char *)); break;
        case 'c': { char ch[2] = {(char)__builtin_va_arg(ap, int), 0}; fb_puts(ch); break; }
        case 'd': u64_to_dec(__builtin_va_arg(ap, int), buf); fb_puts(buf); break;
        case 'u': u64_to_dec(__builtin_va_arg(ap, unsigned int), buf); fb_puts(buf); break;
        case 'l':
            if (p[1] == 'x') { p++; buf[0]='0'; buf[1]='x'; u64_to_hex(__builtin_va_arg(ap, uint64_t), buf+2); fb_puts(buf); }
            else             { u64_to_dec(__builtin_va_arg(ap, uint64_t), buf); fb_puts(buf); }
            break;
        case 'x': buf[0]='0'; buf[1]='x'; u64_to_hex(__builtin_va_arg(ap, uint64_t), buf+2); fb_puts(buf); break;
        case '%': fb_puts("%"); break;
        default:  fb_puts("%"); fb_puts((char[]){*p, 0}); break;
        }
    }
    __builtin_va_end(ap);
}

/* ==================== 键盘输入(i8042 轮询) ==================== */
#define KBD_DATA_PORT    0x60
#define KBD_STATUS_PORT  0x64
#define KBD_CMD_PORT     0x64

static inline UINT8 inb(UINT16 port)
{
    UINT8 v;
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void outb(UINT8 val, UINT16 port)
{
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static void kbd_wait_ibf(void)
{
    for (int i = 0; i < 100000; i++) {
        if (!(inb(KBD_STATUS_PORT) & 0x02)) return;
    }
}

/* 使能 i8042 键盘端口并清空固件遗留的扫描码 */
static void kbd_init(void)
{
    kbd_wait_ibf();
    outb(0xAE, KBD_CMD_PORT);       /* 使能第一 PS/2 端口 */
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

/* 读取一个按键的 ASCII 字符(处理 Shift 按下/释放与 0xE0 扩展码) */
static char kbd_getchar(void)
{
    static int shift_down = 0;
    UINT8 last_code = 0;

    for (;;) {
        /* 轮询等待输出缓冲非空(pause 省电,不依赖 PIC 键盘中断) */
        while (!(inb(KBD_STATUS_PORT) & 0x01)) {
            __asm__ volatile ("pause");
        }
        UINT8 sc = inb(KBD_DATA_PORT);

        if (sc == 0xE0) { last_code = sc; continue; }
        if (last_code == 0xE0) { last_code = 0; continue; }

        if (sc == 0x2A || sc == 0x36) { shift_down = 1; continue; }
        if (sc == 0xAA || sc == 0xB6) { shift_down = 0; continue; }
        if (sc & 0x80) continue;    /* 忽略其他释放码 */

        char c = shift_down ? scancode_shift[sc] : scancode_normal[sc];
        if (c) return c;
    }
}

char *kgets(char *buf, size_t size)
{
    if (!buf || size == 0) return NULL;

    size_t len = 0;
    for (;;) {
        char c = kbd_getchar();
        if (c == '\n' || c == '\r') {
            fb_putchar('\n');
            break;
        }
        if (c == '\b') {
            if (len > 0) {
                len--;
                fb_putchar('\b');
            }
            continue;
        }
        if ((unsigned char)c < 32 || (unsigned char)c >= 127)
            continue;
        if (len + 1 >= size)
            continue;               /* 缓冲区已满,丢弃多余按键 */
        buf[len++] = c;
        fb_putchar(c);
    }
    buf[len] = '\0';
    return buf;
}
