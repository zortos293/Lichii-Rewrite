#include <inplace_vector>
int main() {
    std::inplace_vector<int, 4> v;
    v.push_back(0);
    return v[0];
}
