#include <generator>
std::generator<int> g() {
    co_yield 0;
}
int main() {
    for (int i : g())
        return i;
}
