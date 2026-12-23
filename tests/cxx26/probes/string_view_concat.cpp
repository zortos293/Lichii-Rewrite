#include <string>
int main() {
    std::string s = "a";
    return (s + std::string_view("b")).size() - 2;
}
