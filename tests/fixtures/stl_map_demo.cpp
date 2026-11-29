#include <map>
#include <string>

struct Val { int n; double x; };

int use_map() {
    std::map<int, std::string> m;           // 断点设在此函数
    m[1] = "one";
    m[2] = "two";
    m[5] = "five";

    std::map<int, int> nums;
    nums[3] = 30;
    nums[1] = 10;
    nums.erase(2);

    std::map<std::string, Val> objs;
    objs["alpha"] = {7, 1.25};
    return 0;                               // 断点行：验证全部初始化完成
}

int main() { return use_map(); }
