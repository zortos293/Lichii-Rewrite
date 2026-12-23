int f(int x) pre(x >= 0) post(r : r >= 0) {
    contract_assert(x < 10);
    return x;
}
int main() {
    return f(0);
}
