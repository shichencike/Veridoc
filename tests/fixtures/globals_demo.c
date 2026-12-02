/*
 * globals_demo.c - 全局变量在「表达式」与「条件断点」里的求值夹具
 *
 * 关键点：全局变量名必须能在 print 的算术表达式、以及 break ... if
 * 的条件表达式里被解析到，而不是只有裸写的 `p name` 才有效。
 * 用 volatile 保证循环不会被优化掉，同时让值可预期。
 */
#include <stdio.h>

volatile int counter = 0;
volatile int limit = 3;
int table[4] = {10, 20, 30, 40};

static void tick(void)
{
    counter += 1;
}

int main(void)
{
    for (int i = 0; i < 6; ++i) {
        tick();
    }
    printf("counter=%d limit=%d t3=%d\n", counter, limit, table[3]);
    return 0;
}
