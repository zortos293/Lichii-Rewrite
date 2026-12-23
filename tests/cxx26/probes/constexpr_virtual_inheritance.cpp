struct A {
    int i = 1;
};
struct B : virtual A {
    constexpr B() {}
};
constexpr int f() {
    B b;
    return b.i;
}
static_assert(f() == 1);
int main() {}
