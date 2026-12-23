constexpr int f() {
    int i = 5;
    void* p = &i;
    return *static_cast<int*>(p);
}
static_assert(f() == 5);
int main() {}
