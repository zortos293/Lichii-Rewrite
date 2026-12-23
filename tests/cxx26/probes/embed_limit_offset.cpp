constexpr unsigned char d[] = {
#embed "blob.bin" limit(2) if_empty(0)
};
static_assert(sizeof(d) == 2);
int main() {}
