/* Veridoc 测试夹具：C++ 名称反修饰、prologue 跳过与成员函数 DIE */
class Box {
    double value_;
public:
    explicit Box(double v) : value_(v) {}
    double get() const { return value_; }
};

int fib(int n) {
    if (n <= 1) return n;
    return fib(n - 1) + fib(n - 2);
}

int main() {
    Box b(4.0);
    return fib(5) + static_cast<int>(b.get());
}
