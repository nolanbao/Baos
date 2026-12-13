#include "io.h"
#include "font8x8.h"

/* ---------------------------------------------------------------
 * baos kernel —— 帧缓冲控制台与 kprintf
 * --------------------------------------------------------------- */

static UINT32 *g_fb;
static UINT32 g_width, g_height, g_pitch_px;
static UINT32 g_x, g_y;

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

static void fb_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            g_x = 0;
            g_y += 16;
            fb_scroll();
        } else {
            if (g_x + 16 > g_width) {
                g_x = 0;
                g_y += 16;
                fb_scroll();
            }
            UINT8 ch = (unsigned char)*s;
            if (ch < 32 || ch > 126) ch = '?';
            fb_draw_glyph_2x(font8x8[ch], g_x, g_y, 0x00FFFFFF, 0x00000000);
            g_x += 16;
        }
        s++;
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
