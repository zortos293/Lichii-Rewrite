#include <chrono>
#include <format>
int main() {
    return std::format("{:%F}", std::chrono::sys_days{}).size() != 10;
}
