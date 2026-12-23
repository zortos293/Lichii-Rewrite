struct S {
    int v = 0;
    auto&& g(this auto&& s) { return s.v; }
};
int main() {
    S s;
    return s.g();
}
