struct P {
    int a, b;
};
constexpr P p{1, 2};
constexpr auto [x, y] = p;
static_assert(y == 2);
int main() {}
