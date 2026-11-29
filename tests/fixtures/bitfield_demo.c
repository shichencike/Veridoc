struct Flags {
    unsigned int a : 3;
    unsigned int b : 5;
    unsigned int c : 8;
    int d : 4;                 // 有符号位域，验证符号扩展
    unsigned int e : 12;
};

int use_bits() {
    struct Flags f;
    f.a = 5;
    f.b = 19;
    f.c = 200;
    f.d = -3;
    f.e = 3000;
    return f.a + f.b;           // 断点行：验证全部赋值完成
}

int main() { return use_bits(); }
