#ifndef BAOS_KERNEL_SHELL_H
#define BAOS_KERNEL_SHELL_H

/* 运行系统调用交互 Shell:解析 "<rax> <rdi> <rsi> <rdx>" 并执行 int 0x80 */
void shell_run(void);

#endif /* BAOS_KERNEL_SHELL_H */
