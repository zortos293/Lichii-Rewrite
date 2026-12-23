constexpr unsigned char d[] = {
#embed "blob.bin"
};
static_assert(sizeof(d) == 4 && d[0] == 65);
int main() {
    return d[0] - 65;
}
