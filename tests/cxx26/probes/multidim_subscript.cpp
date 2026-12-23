struct S {
    int operator[](int a, int b) const { return a - b; }
};
int main() {
    return S{}[1, 1];
}
