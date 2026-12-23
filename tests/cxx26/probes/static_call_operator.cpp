struct S {
    static int operator()(int i) { return i; }
};
int main() {
    return S{}(0);
}
