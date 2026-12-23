constexpr int f() {
    try {
        throw 3;
    } catch (int i) {
        return i;
    }
}
static_assert(f() == 3);
int main() {}
