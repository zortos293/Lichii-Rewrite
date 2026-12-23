typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;
static inline long svc1(long a) {
    register long x0 __asm__("x0") = a;
    __asm__ volatile("svc #0x27" : "+r"(x0)::"memory");
    return x0;
}
static inline void svc_exit(long a) {
    register long x0 __asm__("x0") = a;
    __asm__ volatile("svc #0x7" : "+r"(x0)::"memory");
    __builtin_unreachable();
}
static inline void svc_thread(void (*f)(void*), void* arg, void* sp) {
    register void* x0 __asm__("x0") = (void*)f;
    register void* x1 __asm__("x1") = arg;
    register void* x2 __asm__("x2") = sp;
    __asm__ volatile("svc #0x8" : "+r"(x0) : "r"(x1), "r"(x2) : "memory");
}
static inline void svc_join(void) {
    __asm__ volatile("svc #0x9" ::: "memory", "x0");
}
void* memset(void* d, int c, u64 n) {
    u8* p = d;
    while (n--)
        *p++ = c;
    return d;
}
void* memcpy(void* d, const void* s, u64 n) {
    u8* p = d;
    const u8* q = s;
    while (n--)
        *p++ = *q++;
    return d;
}
static void puts_(const char* s) {
    while (*s)
        svc1(*s++);
}
static void hex(const char* n, u64 v) {
    puts_(n);
    for (int i = 60; i >= 0; i -= 4)
        svc1("0123456789abcdef"[(v >> i) & 15]);
    svc1('\n');
}
static u32 counter;
static u8 stk[2][65536] __attribute__((aligned(16)));
static void worker(void* a) {
    for (int i = 0; i < 200000; i++)
        __atomic_fetch_add(&counter, 1, __ATOMIC_SEQ_CST);
    (void)a;
}
static u8 sieve[2000000];
static u32 patchme[2]
    __attribute__((section(".text.patch"), aligned(64))) = {0x52800020, 0xd65f03c0}; /* mov w0,#1; ret */
__attribute__((noinline)) static u64 fib(u64 n) {
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}
typedef u64 (*fn)(u64);
static u64 f0(u64 x) {
    return x * 3 + 1;
}
static u64 f1(u64 x) {
    return x ^ 0x55;
}
static u64 f2(u64 x) {
    return x >> 1 | x << 63;
}
static fn volatile tab[3] = {f0, f1, f2};
void _start(void) {
    u64 tls, ticks, frq;
    __asm__("mrs %0,tpidrro_el0" : "=r"(tls));
    __asm__("mrs %0,cntpct_el0" : "=r"(ticks));
    __asm__("mrs %0,cntfrq_el0" : "=r"(frq));
    puts_("hello from A64\n");
    hex("tls=", tls);
    hex("cntfrq=", frq);
    hex("ticks_nonzero=", ticks != 0);
    int c = 0;
    for (int i = 2; i < 2000000; i++) {
        if (!sieve[i]) {
            c++;
            for (long j = (long)i * i; j < 2000000; j += i)
                sieve[j] = 1;
        }
    }
    hex("primes=", c);
    hex("fib32=", fib(32));
    double z = 0;
    for (int i = 1; i < 3000000; i++)
        z += 1.0 / ((double)i * i);
    union {
        double d;
        u64 u;
    } q = {z};
    hex("zeta2=", q.u);
    u64 h = 7;
    for (int i = 0; i < 3000000; i++)
        h = tab[i % 3](h);
    hex("indirect=", h);
    svc_thread(worker, 0, stk[0] + 65536);
    svc_thread(worker, 0, stk[1] + 65536);
    svc_join();
    hex("counter=", counter);
    int (*p)(void) = (int (*)(void))patchme;
    hex("patch_before=", p());
    *(volatile u32*)patchme = 0x52800540; /* mov w0,#42 */
    __asm__ volatile("dc cvau,%0; dsb ish; ic ivau,%0; dsb ish; isb" ::"r"(patchme) : "memory");
    hex("patch_after=", p());
    svc_exit(0);
}
