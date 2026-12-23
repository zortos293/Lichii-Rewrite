#include <ranges>
#include <vector>
int main() {
    auto v = std::views::iota(0, 3) | std::ranges::to<std::vector>();
    return v[0];
}
