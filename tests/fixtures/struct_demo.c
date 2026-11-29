/* Veridoc 测试夹具：结构体、嵌套结构体与成员路径求值 */
#include <stdio.h>

struct Point {
    int x;
    int y;
};

struct Line {
    struct Point a;
    struct Point b;
    double length;
};

int main(void) {
    struct Point p = {3, 7};
    struct Line line = {{1, 2}, {4, 6}, 5.0};
    int total = p.x + line.a.y;
    printf("total = %d\n", total);
    return 0;
}
