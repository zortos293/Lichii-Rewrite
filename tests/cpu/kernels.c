typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;

static u8 composite[1000000];
static float a[128][128], b[128][128], c[128][128];
static u32 counter;
static u64 buffer[1 << 17];

u64 k_sieve(void) {
    u64 count = 0;
    for (int round = 0; round < 20; ++round) {
        for (int i = 0; i < 1000000; ++i)
            composite[i] = 0;
        count = 0;
        for (int i = 2; i < 1000000; ++i) {
            if (composite[i])
                continue;
            ++count;
            for (long j = (long)i * i; j < 1000000; j += i)
                composite[j] = 1;
        }
    }
    return count;
}

__attribute__((noinline)) static u64 fib(u64 n) {
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

u64 k_calls(void) {
    return fib(38);
}

u64 k_fp(void) {
    double z = 0, x = 0.5;
    for (int i = 1; i < 60000000; ++i) {
        x = x * 1.0000001 + z * 1e-9;
        z += 1.0 / (x + i);
    }
    return __builtin_bit_cast(u64, z);
}

u64 k_fma(void) {
    double z = 0, x = 0.5;
    for (int i = 1; i < 100000000; ++i) {
        z = __builtin_fma(z, x, 0.125);
        x = __builtin_fma(x, 0.25, 0.375);
    }
    return __builtin_bit_cast(u64, z);
}

static u64 multiply(void) {
    for (int round = 0; round < 60; ++round)
        for (int i = 0; i < 128; ++i)
            for (int k = 0; k < 128; ++k)
                for (int j = 0; j < 128; ++j)
                    c[i][j] += a[i][k] * b[k][j];
    return __builtin_bit_cast(u32, c[7][9]);
}

u64 k_matmul(void) {
    for (int i = 0; i < 128; ++i)
        for (int j = 0; j < 128; ++j) {
            a[i][j] = i + j;
            b[i][j] = i - j;
        }
    return multiply();
}

u64 k_matinx(void) {
    for (int i = 0; i < 128; ++i)
        for (int j = 0; j < 128; ++j) {
            a[i][j] = 1.0f / (i + j + 1);
            b[i][j] = 1.0f / (3 * i + j + 2);
            c[i][j] = 0.1f;
        }
    return multiply();
}

static u64 triple(u64 x) {
    return 3 * x + 1;
}
static u64 flip(u64 x) {
    return x ^ 0x55;
}
static u64 rotate(u64 x) {
    return x >> 1 | x << 63;
}
static u64 subtract(u64 x) {
    return x - 9;
}

u64 k_virtual(void) {
    static u64 (*volatile table[])(u64) = {triple, flip, rotate, subtract};
    u64 h = 7;
    for (int i = 0; i < 100000000; ++i)
        h = table[(h >> 3) & 3](h);
    return h;
}

u64 k_atomic(void) {
    for (int i = 0; i < 30000000; ++i)
        __atomic_fetch_add(&counter, 1, __ATOMIC_ACQ_REL);
    return counter;
}

u64 k_hash(void) {
    u64 h = 1469598103934665603ul;
    for (int round = 0; round < 600; ++round)
        for (int i = 0; i < (1 << 17); ++i) {
            h = (h ^ buffer[i]) * 1099511628211ul;
            h ^= h >> 29;
            buffer[i] = h;
        }
    return h;
}

u64 k_chase(void) {
    u64 p = 0;
    for (u64 i = 0; i < (1 << 17); ++i)
        buffer[i] = (i * 40503 + 1) & ((1 << 17) - 1);
    for (int i = 0; i < 200000000; ++i)
        p = buffer[p];
    return p;
}
