template <template <class> concept C, class T>
constexpr bool v = C<T>;
template <class T>
concept I = sizeof(T) == 4;
static_assert(v<I, int>);
int main() {}
