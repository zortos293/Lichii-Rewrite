#include <simd>
int main() {
    std::simd::vec<float, 4> v(0.f);
    return (int)v[0];
}
