#include <string>
#include <vector>

int use_string() {
    std::string short_s = "hi";                                              // SSO
    std::string long_s = "this is a long string that will not fit in SSO buffer";  // 堆分配
    std::string empty_s;
    std::vector<std::string> names;
    names.push_back("alice");
    names.push_back("bob");
    return 0;                    // 断点设在此行，验证全部初始化完成
}

int main() { return use_string(); }
