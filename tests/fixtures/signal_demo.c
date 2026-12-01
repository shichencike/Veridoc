/*
 * signal_demo.c - 信号处理与崩溃现场测试
 *
 * 调试器以 ptrace 方式观察进程时，任何信号都会先交给调试器：
 *   - raise(SIGALRM) 且装了处理器：调试器应看到一次停止；继续后处理器
 *     照常运行（total 从 0 变 100），而不是被调试器吞掉。
 *   - 空指针解引用（SIGSEGV，默认动作）：进程不应直接消失，调试器应在
 *     崩溃现场停下，backtrace 能看到 raise_segv。
 *
 * 用法: signal_demo            只跑信号处理器部分
 *       signal_demo --crash    跑完信号部分后再触发空指针崩溃
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

volatile long total = 0;

static void on_alarm(int sig)
{
    (void)sig;
    total += 100;
}

static void raise_segv(void)
{
    volatile int *p = (volatile int *)0;
    *p = 1;
}

int main(int argc, char **argv)
{
    struct sigaction sa;
    sa.sa_handler = on_alarm;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGALRM, &sa, NULL);

    raise(SIGALRM);
    printf("total=%ld\n", total);

    if (argc > 1 && strcmp(argv[1], "--crash") == 0)
        raise_segv();
    return 0;
}
