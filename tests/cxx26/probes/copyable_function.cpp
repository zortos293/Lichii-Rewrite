#include <functional>
int main() {
    std::copyable_function<int() const> f = [] { return 0; };
    return f();
}
