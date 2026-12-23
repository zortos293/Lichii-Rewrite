#include <atomic>
int main() {
    std::atomic<int> a{0};
    a.fetch_max(0);
    return a;
}
