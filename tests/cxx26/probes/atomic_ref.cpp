#include <atomic>
int main() {
    int i = 0;
    std::atomic_ref r(i);
    r.fetch_add(0);
    return i;
}
