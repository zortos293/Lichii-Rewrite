#include <meta>
enum class E { a, b };
consteval unsigned long n() {
    return std::meta::enumerators_of(^^E).size();
}
static_assert(n() == 2);
int main() {}
