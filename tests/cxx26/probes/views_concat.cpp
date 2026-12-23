#include <ranges>
#include <vector>
int main() {
    std::vector a{1}, b{-1};
    int s = 0;
    for (int i : std::views::concat(a, b))
        s += i;
    return s;
}
