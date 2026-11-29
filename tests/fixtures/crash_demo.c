/*
 * crash_demo.c - 信号捕获（崩溃现场）测试夹具
 *
 * 故意触发可预测的崩溃，用于验证 catch SIGSEGV / SIGFPE。
 */
#include <stdio.h>

volatile int *null_ptr = 0;

/* 触发段错误：写入空指针。whole 函数便于调用栈回溯。 */
void crash_here(int marker)
{
    volatile int local = marker + 7;
    printf("crash_here: local=%d, about to deref null\n", local);
    fflush(stdout);
    *null_ptr = local;   /* SIGSEGV */
    printf("这行不会执行\n");
}

int main(void)
{
    int n = 42;
    printf("main: n=%d, calling crash_here\n", n);
    fflush(stdout);
    crash_here(n);
    return 0;
}
