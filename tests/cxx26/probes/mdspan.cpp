#include <mdspan>
int main() {
    int d[4]{};
    std::mdspan m(d, 2, 2);
    return m[1, 1];
}
