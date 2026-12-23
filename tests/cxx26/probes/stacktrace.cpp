#include <stacktrace>
int main() {
    auto s = std::stacktrace::current();
    (void)s;
}
