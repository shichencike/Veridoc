/* Veridoc 示例程序：一个简单的阶乘计算，便于演示断点、单步与变量查看。 */
#include <stdio.h>

long factorial(int n) {
    long result = 1;
    for (int i = 1; i <= n; ++i) {
        result *= i;
    }
    return result;
}

int main(void) {
    int n = 5;
    int base = n + 1;
    long answer = factorial(n);
    printf("factorial(%d) = %ld (base=%d)\n", n, answer, base);
    return 0;
}
