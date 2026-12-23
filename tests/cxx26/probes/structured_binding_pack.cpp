struct P {
    int a, b, c;
};
template <class T>
int sum(T t) {
    auto [... xs] = t;
    return (xs + ...);
}
int main() {
    return sum(P{1, 2, -3});
}
