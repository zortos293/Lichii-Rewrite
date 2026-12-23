#include <charconv>
int main() {
    double d;
    const char s[] = "0.5";
    std::from_chars(s, s + 3, d);
    return d != 0.5;
}
