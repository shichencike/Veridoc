/*
 * loop_demo.c - attach / detach / 修改变量的测试夹具
 *
 * 进程会持续运行约 40 秒并不断累加 counter，便于在它"还活着"的时候
 * 从外部附加：读 counter、改成固定值、再放手让它继续跑。
 */
#include <stdio.h>
#include <unistd.h>

volatile long counter = 0;
volatile int running = 1;

int main(void)
{
    for (int i = 0; i < 2000 && running; ++i) {
        counter += i;
        usleep(20000);
    }
    printf("done counter=%ld\n", counter);
    return 0;
}
