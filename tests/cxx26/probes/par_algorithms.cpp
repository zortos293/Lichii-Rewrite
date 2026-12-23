#include <algorithm>
#include <execution>
#include <vector>
int main() {
    std::vector v{2, 1, 0};
    std::sort(std::execution::par, v.begin(), v.end());
    return v[0];
}
