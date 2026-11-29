/* Veridoc 测试夹具：条件断点（纯 C11，无编译器私有扩展） */
#include <stdio.h>

int sum_upto(int n)
{
    int total = 0;
    for (int i = 0; i <= n; ++i) {
        total += i;      /* 条件断点位置：第 8 行 */
    }
    return total;
}

int main(void)
{
    printf("%d\n", sum_upto(5));
    return 0;
}
