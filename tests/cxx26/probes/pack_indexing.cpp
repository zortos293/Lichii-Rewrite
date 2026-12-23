template <class... T>
using First = T...[0];
template <auto... V>
constexpr auto last = V...[sizeof...(V) - 1];
static_assert(last<1, 2, 3> == 3);
First<int, char> x = 1;
int main() {
    return x - 1;
}
