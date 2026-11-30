/*
 * 多线程测试夹具：两个工作线程各自累加共享计数器。
 *
 * 线程 2 启动时先等待 100ms，让两个线程的断点命中在时间上错开：
 * 并发命中同一断点在 all-stop 语义下只会为其中一次上报停止，属于正常
 * 行为，但测试无法稳定断言。错开后可以稳定要求 6 次命中、每个线程 3 次。
 *
 * 用于验证 Veridoc 的线程表、info threads、thread 切换与 all-stop。
 */
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static volatile int counter = 0;
static volatile int steps = 0;
static volatile int a_done = 0;   /* 线程 1 是否已跑完 */

static void *worker(void *arg)
{
    int id = *(int *)arg;

    /* 线程 2 等线程 1 完全结束后再开始，两个线程的命中时间窗完全错开 */
    if (id == 2)
        while (!a_done)
            usleep(1000);

    for (int i = 0; i < 3; ++i) {
        counter += id * 10 + i;   /* 观察点：worker 内累加 */
        ++steps;
        usleep(2000);
    }
    if (id == 1)
        a_done = 1;
    return NULL;
}

int main(void)
{
    pthread_t t1, t2;
    int a = 1, b = 2;

    pthread_create(&t1, NULL, worker, &a);
    pthread_create(&t2, NULL, worker, &b);

    pthread_join(t1, NULL);
    pthread_join(t2, NULL);

    printf("counter=%d steps=%d\n", counter, steps);
    return 0;
}
