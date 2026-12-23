#include <tuple>
int main() {
    int s = 0;
    template for (auto x : std::tuple{1, 2L, -3}) s += x;
    return s;
}
