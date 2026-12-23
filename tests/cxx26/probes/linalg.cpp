#include <linalg>
int main() {
    double d[2]{1, 2};
    std::mdspan m(d, 2);
    std::linalg::scale(2.0, m);
    return d[0] != 2;
}
