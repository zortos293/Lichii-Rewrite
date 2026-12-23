template <class... T>
class X {
    friend T...;
    int i = 0;
};
struct A {
    int g(X<A>& x) { return x.i; }
};
int main() {
    X<A> x;
    return A{}.g(x);
}
