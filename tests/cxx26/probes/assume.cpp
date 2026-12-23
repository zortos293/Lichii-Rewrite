int f(int x) {
    [[assume(x > 0)]];
    return x / x - 1;
}
int main() {
    return f(2);
}
