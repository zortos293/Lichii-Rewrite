#include <bit>
#include <utility>
static_assert(std::byteswap(0x01020304u) == 0x04030201u);
enum class Q { a };
int main() {
    return std::to_underlying(Q::a);
}
