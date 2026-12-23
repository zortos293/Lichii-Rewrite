#include <flat_map>
int main() {
    std::flat_map<int, int> m;
    m[1] = 0;
    return m[1];
}
