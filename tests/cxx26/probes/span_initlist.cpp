#include <span>
int f(std::span<const int> s) {
    return s[0];
}
int main() {
    return f({{0, 1}});
}
