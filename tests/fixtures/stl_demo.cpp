#include <vector>

struct Item { int id; double weight; };

int use_vector() {
    std::vector<int> v;         // 断点设在此函数
    v.push_back(10);
    v.push_back(20);
    v.push_back(30);

    std::vector<double> d;
    d.push_back(1.5);
    d.push_back(2.5);

    std::vector<Item> items;
    Item a = {1, 3.25};
    items.push_back(a);

    std::vector<int> empty;
    return v[1];                // 在此行验证完整初始化的容器
}

int main() { return use_vector(); }
