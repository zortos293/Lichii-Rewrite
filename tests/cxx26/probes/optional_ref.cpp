#include <optional>
int main() {
    int i = 0;
    std::optional<int&> o(i);
    return *o;
}
