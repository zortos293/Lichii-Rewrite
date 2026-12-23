#include <thread>
int main() {
    int r = 1;
    {
        std::jthread t([&](std::stop_token) { r = 0; });
    }
    return r;
}
