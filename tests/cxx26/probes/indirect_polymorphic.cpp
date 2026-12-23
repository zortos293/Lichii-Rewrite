#include <memory>
int main() {
    std::indirect<int> i(0);
    auto j = i;
    return *j;
}
