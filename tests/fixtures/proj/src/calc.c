#include "calc.h"

int calc_square(int x)
{
    return x * x;
}

int calc_sum(int n)
{
    int total = 0;
    for (int i = 1; i <= n; ++i)
        total += calc_square(i);
    return total;
}
