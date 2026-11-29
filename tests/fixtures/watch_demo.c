/* Veridoc 测试夹具：监视点（数据断点），纯 C11 无编译器扩展 */
#include <stdio.h>

int main(void)
{
    int x = 1;        /* 第 6 行：在此设断点 */
    int y = 2;
    x = 42;           /* 第 8 行：监视 x 的写入 */
    y = 99;
    printf("%d %d\n", x, y);
    return 0;
}
