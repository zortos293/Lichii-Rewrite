#include <chrono>
int main() {
    auto z = std::chrono::locate_zone("Europe/Amsterdam");
    return z == nullptr;
}
