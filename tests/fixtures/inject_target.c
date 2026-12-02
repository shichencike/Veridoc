/*
 * inject_target.c - 注入与函数调用测试的目标进程
 *
 * 只做两件事：提供一个可被 debug 调用的纯函数，然后一直活着，
 * 让调试器 attach 上去做注入实验。
 */
#include <unistd.h>

int add(int a, int b) { return a + b; }

int main(void)
{
    for (;;) usleep(100000);
    return 0;
}
