#include <meta>
struct S {
    [[= 1]] int a;
};
int main() {
    static_assert(annotations_of(^^S::a).size() == 1);
}
