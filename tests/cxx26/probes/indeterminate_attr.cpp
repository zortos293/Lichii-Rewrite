int main() {
    int x [[indeterminate]];
    (void)&x;
}
#if !__has_cpp_attribute(indeterminate)
#error no
#endif
