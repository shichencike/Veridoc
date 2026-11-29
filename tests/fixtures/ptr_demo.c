/* Veridoc 测试夹具：通过指针访问结构体成员（ptr->field） */
struct Point { int x; int y; };

int use_ptr(struct Point *pp) {
    int sum = pp->x + pp->y;
    return sum;
}

int main(void) {
    struct Point p = {3, 7};
    struct Point *pp = &p;
    return use_ptr(pp);
}
