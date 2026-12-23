#include <hive>
int main() {
    std::hive<int> h;
    h.insert(1);
    return h.size() - 1;
}
