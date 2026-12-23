#include <mdspan>
int main() {
    int d[4]{};
    std::mdspan m(d, 2, 2);
    auto r = std::submdspan(m, 0, std::full_extent);
    return r[0];
}
