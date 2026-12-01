/*
 * siginfo.c - 查询被调试进程对某个信号的处置方式
 *
 * 背景：以 ptrace 方式观察进程时，任何非 SIGTRAP 的停止都会先给调试器一次
 * "插话"机会。如果调试器把信号（SIG_DFL 传给 PTRACE_CONT 的第 4 参数）原样
 * 转发，进程会按默认动作处理——SIGSEGV 直接死亡、SIGALRM/SIGUSR1 直接终止，
 * 用户装的信号处理器根本来不及运行。
 *
 * 于是 gdb 的做法是：信号来自"陷阱"（raise / kill 自己 / 硬件异常）时，先
 * 看看进程对该信号的处置：
 *   - 有处理器：不转发，恢复执行后内核会重新投递，处理器正常执行；
 *   - 默认动作：由调试器接管（用户报告后继续 = 放行，否则以 0 恢复执行）。
 *
 * 处置信息可以直接从 /proc/<pid>/status 的 SigCgt / SigIgn 掩码读到，不需要
 * 注入代码或解析 ELF。
 */
#ifndef VD_WINDOWS

#include "internal.h"

#include <stdio.h>
#include <string.h>

/* 取 status 中形如 "SigCgt:\t0000000000000400" 的掩码（低 64 位即可覆盖 Linux 信号） */
static unsigned long long read_mask(const char *status, const char *key)
{
    const char *p = strstr(status, key);
    if (!p) return 0;
    p += strlen(key);
    while (*p == ':' || *p == '\t' || *p == ' ') ++p;
    unsigned long long v = 0;
    for (; *p && *p != '\n'; ++p) {
        int d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
        else break;
        v = (v << 4) | (unsigned long long)d;
    }
    return v;
}

int vd_sig_is_handled(pid_t pid, int signo)
{
    if (pid <= 0 || signo <= 0 || signo > 63) return -1;

    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';

    unsigned long long bit = 1ULL << (signo - 1);
    if (read_mask(buf, "SigCgt") & bit) return 1;   /* 用户处理器 */
    if (read_mask(buf, "SigIgn") & bit) return 2;   /* 显式忽略 */
    return 0;                                        /* 默认动作 */
}

#endif /* !VD_WINDOWS */
