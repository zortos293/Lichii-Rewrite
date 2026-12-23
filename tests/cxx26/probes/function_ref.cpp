#include <functional>
int c(std::function_ref<int(int)> f) {
    return f(0);
}
int main() {
    return c([](int i) { return i; });
}
