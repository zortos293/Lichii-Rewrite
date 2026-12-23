struct R {
    int v;
    bool ok;
    explicit constexpr operator bool() const { return ok; }
};
int main() {
    if (auto [v, ok] = R{0, true})
        return v;
    return 1;
}
