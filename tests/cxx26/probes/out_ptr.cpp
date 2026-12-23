#include <memory>
void f(int** p) {
    *p = new int(0);
}
int main() {
    std::unique_ptr<int> p;
    f(std::out_ptr(p));
    return *p;
}
