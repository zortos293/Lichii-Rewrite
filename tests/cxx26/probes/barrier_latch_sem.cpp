#include <barrier>
#include <latch>
#include <semaphore>
int main() {
    std::latch l(1);
    l.count_down();
    l.wait();
    std::counting_semaphore<1> s(1);
    s.acquire();
}
