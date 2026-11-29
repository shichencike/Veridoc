/* Veridoc 测试夹具：数组、结构体数组与指针索引 */
struct Point { int x; int y; };

int array_demo(void) {
    int nums[4] = {10, 20, 30, 40};
    struct Point pts[2] = {{1, 2}, {3, 4}};
    int *p = nums;
    int total = nums[1] + pts[1].x + p[2];
    return total;   /* 断点设在第 9 行：此时所有变量已初始化 */
}

int main(void) { return array_demo(); }
