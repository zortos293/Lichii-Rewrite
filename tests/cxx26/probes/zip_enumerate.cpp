#include <ranges>
#include <vector>
int main() {
    std::vector v{0};
    for (auto [i, x] : std::views::enumerate(v))
        return x;
    for (auto [x, y] : std::views::zip(v, v))
        return x;
}
