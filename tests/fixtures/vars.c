/* Veridoc 测试夹具：覆盖浮点、负数与十六进制标量变量 */
#include <stdio.h>

double scale(double x, int times) {
    double acc = 1.0;
    for (int i = 0; i < times; ++i) {
        acc *= x;
    }
    return acc;
}

int main(void) {
    int neg = -7;
    double ratio = 2.5;
    double out = scale(ratio, 3);
    printf("%.2f\n", out);
    return 0;
}
