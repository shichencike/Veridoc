/*
 * 多线程测试夹具：两个工作线程各自累加共享计数器。
 * 用于验证 Veridoc 的线程表、info threads 与 thread 切换。
 */
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static volatile int counter = 0;
static volatile int steps = 0;

static void *worker(void *arg)
{
    int id = *(int *)arg;
    for (int i = 0; i < 3; ++i) {
        counter += id * 10 + i;   /* 观察点：worker 内累加 */
        ++steps;
        usleep(2000);
    }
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
