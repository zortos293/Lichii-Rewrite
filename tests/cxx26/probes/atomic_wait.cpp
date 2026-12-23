#include <atomic>
int main() {
    std::atomic<unsigned> a{0};
    a.wait(1);
    a.notify_all();
    return a;
}
