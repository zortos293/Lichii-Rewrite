#include <expected>
std::expected<int, int> f() {
    return 0;
}
int main() {
    return *f().transform([](int i) { return i; });
}
