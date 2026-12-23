struct N {
    N(int) {}
    ~N() {}
};
union U {
    N n;
    int i;
};
int main() {
    U u;
    u.i = 0;
    return u.i;
}
