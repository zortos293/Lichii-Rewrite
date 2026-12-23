#include <memory>
int main() {
    alignas(4) char b[4]{};
    return *std::start_lifetime_as<int>(b);
}
