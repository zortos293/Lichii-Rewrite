struct M {
    constexpr const char* data() const { return "x"; }
    constexpr unsigned long long size() const { return 1; }
};
static_assert(true, M{});
int main() {}
