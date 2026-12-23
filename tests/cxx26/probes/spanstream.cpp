#include <spanstream>
int main() {
    char b[4];
    std::ospanstream o(b);
    o << 1;
}
