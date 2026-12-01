#include <stdio.h>
#include "calc.h"

int main(void)
{
    int n = 4;
    int s = calc_sum(n);
    printf("sum=%d\n", s);
    return 0;
}
