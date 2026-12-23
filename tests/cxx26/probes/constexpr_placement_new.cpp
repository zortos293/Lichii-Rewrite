#include <memory>
#include <new>
constexpr int f() {
    union U {
        int i;
        constexpr U() {}
    } u;
    new (&u.i) int(4);
    return u.i;
}
static_assert(f() == 4);
int main() {}
