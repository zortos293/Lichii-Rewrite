#include <climits>
#include <numeric>
int main() {
#if __cpp_lib_saturation_arithmetic >= 202603L
    return std::saturating_add(INT_MAX, 1) != INT_MAX;
#else
    return std::add_sat(INT_MAX, 1) != INT_MAX;
#endif
}
