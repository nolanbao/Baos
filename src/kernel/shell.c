#include "shell.h"
#include "syscall/syscall.h"
#include "io/io.h"

/* ---------------------------------------------------------------
 * baos kernel —— 系统调用 Shell
 *
 * 输入格式: <rax> <rdi> <rsi> <rdx>
 *   - 数字支持十进制与 0x 前缀十六进制,省略的参数默认为 0
 *   - rax = 1 (SYS_WRITE):
 *       * rdi = "..." 或省略时,将 rsi 指向的字符串(或默认测试串)
 *         写入控制台缓冲区并回显
 *       * rdi = 数字地址时,按 <1> <dst> <src> <len> 原样传入 int 0x80
 *   - rax = 0 (SYS_POWER_OFF): 立即断电,无参数
 *   - rax = 2 (SYS_MALLOC): rdi = 大小, rsi = 权限(RWX)
 *   - rax = 3 (SYS_FREE)  : rdi = malloc 返回的地址
 *   - rax = 4 (SYS_USLEEP): rdi = 微秒数(us),调用 kusleep 完成微秒级睡眠
 *   - 输入 exit 退出 Shell
 * --------------------------------------------------------------- */

static int str_eq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

static int is_space(char c)
{
    return c == ' ' || c == '\t';
}

/* 解析无符号整数(十进制或 0x 十六进制),失败返回 0 */
static int parse_u64(const char *s, uint64_t *out)
{
    uint64_t v = 0;
    int base = 10;
    int digits = 0;

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    while (*s) {
        int d;
        if (*s >= '0' && *s <= '9')      d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else return 0;
        if (d >= base) return 0;
        v = v * (uint64_t)base + (uint64_t)d;
        digits++;
        s++;
    }
    if (digits == 0) return 0;
    *out = v;
    return 1;
}

/* 将 src 的 len 字节通过系统调用 1 写入控制台 */
static void console_puts(const char *s, uint64_t len)
{
    uint64_t ret;
    __asm__ volatile (
        "int $0x80"
        : "=a"(ret)
        : "a"((uint64_t)SYS_WRITE),
          "D"((uint64_t)io_console_buf()),
          "S"((uint64_t)s),
          "d"(len)
        : "memory"
    );
    (void)ret;
}

void shell_run(void)
{
    char line[128];
    char *argv[4];
    static char default_msg[] = "hello from syscall shell!";

    kprintf("syscall shell: format '<rax> <rdi> <rsi> <rdx>' (0=poweroff, 1=write, 2=malloc, 3=free, 4=usleep, exit=quit)\n");

    for (;;) {
        kprintf("syscall> ");
        if (!kgets(line, sizeof(line))) break;

        /* 按空白切分,支持双引号字符串内包含空格 */
        int argc = 0;
        char *p = line;
        while (*p && argc < 4) {
            while (is_space(*p)) p++;
            if (!*p) break;
            argv[argc++] = p;
            if (*p == '"') {
                p++;
                while (*p && *p != '"') p++;
                if (*p == '"') p++;
            } else {
                while (*p && !is_space(*p)) p++;
            }
            if (*p) *p++ = '\0';
        }
        /* 引号后的空白仍需跳过 */
        while (is_space(*p)) p++;
        if (*p) {
            kprintf("error: too many arguments\n");
            continue;
        }
        if (argc == 0) continue;
        if (str_eq(argv[0], "exit")) break;

        uint64_t args[4] = {0, 0, 0, 0};
        int      is_str  = 0;

        if (argc > 0 && !parse_u64(argv[0], &args[0])) {
            kprintf("error: invalid rax '%s'\n", argv[0]);
            continue;
        }
        for (int i = 1; i < argc; i++) {
            if (args[0] == SYS_WRITE && i == 1 && argv[1][0] == '"') {
                /* 支持 write "字符串" 形式: 去掉首尾双引号 */
                char *q = argv[1] + 1;
                char *end = q;
                while (*end && *end != '"') end++;
                if (*end != '"') {
                    kprintf("error: unterminated string\n");
                    goto next;
                }
                *end = '\0';
                args[1] = (uint64_t)io_console_buf();
                args[2] = (uint64_t)q;
                args[3] = (uint64_t)(end - q);
                is_str  = 1;
                break;
            }
            if (!parse_u64(argv[i], &args[i])) {
                kprintf("error: invalid arg '%s'\n", argv[i]);
                goto next;
            }
        }

        if (args[0] == SYS_WRITE && !is_str) {
            if (argc == 1 || args[1] == 0) {
                /* 未指定目标地址或 rdi=0 时,输出到控制台 */
                args[1] = (uint64_t)io_console_buf();
                if (argc <= 2) {
                    /* 1 或 1 <len>: 输出默认测试串的前 len 字节 */
                    uint64_t len = (argc == 2) ? args[2] : (sizeof(default_msg) - 1);
                    if (len > sizeof(default_msg) - 1)
                        len = sizeof(default_msg) - 1;
                    args[2] = (uint64_t)default_msg;
                    args[3] = len;
                }
                /* 1 0 <src> <len>: 原样使用 src/len */
            } else if (argc == 2 && args[1] >= 0x10000) {
                /* 1 <str_addr>: 将以 NUL 结尾的字符串输出到控制台 */
                const char *s = (const char *)args[1];
                uint64_t n = 0;
                while (s[n] && n < 4096) n++;
                args[1] = (uint64_t)io_console_buf();
                args[2] = (uint64_t)s;
                args[3] = n;
            }
        }

        {
            uint64_t ret;
            __asm__ volatile (
                "int $0x80"
                : "=a"(ret)
                : "a"(args[0]), "D"(args[1]), "S"(args[2]), "d"(args[3])
                : "memory"
            );
            if (args[0] == SYS_WRITE && args[1] == (uint64_t)io_console_buf()) {
                console_puts("\n", 1);
            } else if (args[0] == SYS_MALLOC) {
                kprintf("malloc(%lu, %lu) = %lx\n", args[1], args[2], ret);
            } else if (args[0] == SYS_FREE) {
                kprintf("free(%lx) = %lu\n", args[1], ret);
            } else {
                kprintf("ret=%lu (0x%lx)\n", ret, ret);
            }
        }

next:
        continue;
    }
}
