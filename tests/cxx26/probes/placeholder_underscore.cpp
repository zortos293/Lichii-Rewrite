struct P {
    int a, b;
};
int main() {
    auto [_, b] = P{1, 0};
    auto _ = 3;
    return b;
}
