namespace lichii {

using u32 = unsigned;
using u64 = unsigned long long;
extern "C" u64 Bootstrap(const char*);
extern "C" const u32 mode;
extern "C" u32 pixels[];

void Check(bool ok) {
    if (!ok) {
        __builtin_trap();
    }
}

template <unsigned Number>
u64 Svc(u64 a, u64 b = 0, u64 c = 0, u64 d = 0) {
    register u64 x0 asm("x0") = a;
    register u64 x1 asm("x1") = b;
    register u64 x2 asm("x2") = c;
    register u64 x3 asm("x3") = d;
    asm volatile("svc %4" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : "i"(Number) : "memory");
    Check(x0 == 0);
    return x1;
}

struct Vi {
    volatile u32* tls;
    u32 app, manager;
    alignas(8) u32 parcel[64];
    alignas(8) u32 native[4];

    u32 Send(u32 handle, u32 id, u32 count = 0, u32 argument = 0) {
        for (unsigned i = 0; i < 64; ++i) {
            tls[i] = 0;
        }
        const bool pid = id == 0 || id == 2020;
        tls[0] = id == 2020 ? 0x1000004 : 4;
        tls[1] = (pid ? 0x80000000 : 0) | (8 + count);
        tls[2] = pid ? 1 : 0;
        const unsigned start = pid ? 8 : 4;
        tls[start] = 0x49434653;
        tls[start + 2] = id;
        tls[start + 4] = argument;
        if (id == 2020) {
            const auto address = reinterpret_cast<u64>(parcel);
            tls[5] = sizeof(parcel);
            tls[6] = static_cast<u32>(address);
            tls[7] = static_cast<u32>(((address >> 32) << 28) | ((address >> 36) << 2));
            tls[12] = 0x61666544;
            tls[13] = 0x746c75;
            tls[28] = 1;
            tls[30] = 0x51;
        }
        Svc<0x21>(handle);
        Check(tls[4] == 0x4f434653 && tls[6] == 0);
        return tls[3];
    }

    void Start() {
        asm volatile("mrs %0, tpidrro_el0" : "=r"(tls));
        const auto sm = static_cast<u32>(Svc<0x1f>(0, reinterpret_cast<u64>("sm:")));
        Send(sm, 0, 2);
        const auto root = Send(sm, 1, 2, 0x6d3a6976);
        app = Send(root, 2, 1, 1);
        manager = Send(app, 102);
        Send(app, 1011);
        if (!mode) {
            const auto vsync = Send(app, 5202, 2);
            Svc<0x18>(0, reinterpret_cast<u64>(&vsync), 1, 2'000'000'000);
            Svc<0x17>(vsync);
        }
    }

    u32 Open() {
        Send(app, 2020, 20);
        native[0] = 0x6e69574e;
        native[1] = 0;
        native[2] = 0x101;
        native[3] = parcel[6];
        return Send(manager, 2300, 2, 1);
    }

    [[noreturn]] void Hold() {
        const auto vsync = Send(app, 5202, 2);
        for (;;) {
            Svc<0x18>(0, reinterpret_cast<u64>(&vsync), 1, 2'000'000'000);
            Svc<0x17>(vsync);
        }
    }
};

struct alignas(8) Object {
    u64 words[64];
};

template <class... Args>
u64 Call(const char* name, Args... args) {
    const auto fn = reinterpret_cast<u64 (*)(Args...)>(Bootstrap(name));
    return fn(args...);
}

extern "C" void Boot() {
    Vi vi;
    vi.Start();
    if (mode == 5) {
        vi.Hold();
    }
    const auto first = vi.Open();
    Object builder, device, queue, pool, sync, window, textures[2];
    Call("nvnDeviceBuilderSetDefaults", &builder);
    Check(Call("nvnDeviceInitialize", &device, &builder));
    Call("nvnQueueBuilderSetDevice", &builder, &device);
    Call("nvnQueueBuilderSetDefaults", &builder);
    Check(Call("nvnQueueInitialize", &queue, &builder));
    Check(Call("nvnSyncInitialize", &sync, &device));
    Call("nvnMemoryPoolBuilderSetDefaults", &builder);
    Call("nvnMemoryPoolBuilderSetDevice", &builder, &device);
    Call("nvnMemoryPoolBuilderSetStorage", &builder, pixels, 65536);
    Check(Call("nvnMemoryPoolInitialize", &pool, &builder));
    Call("nvnTextureBuilderSetDevice", &builder, &device);
    Call("nvnTextureBuilderSetDefaults", &builder);
    Call("nvnTextureBuilderSetSize2D", &builder, 32, 16);
    Call("nvnTextureBuilderSetFlags", &builder, 1);
    Call("nvnTextureBuilderSetFormat", &builder, 0x25);
    for (u32 i = 0; i < 2; ++i) {
        Call("nvnTextureBuilderSetStorage", &builder, &pool, i * 32768);
        Check(Call("nvnTextureInitialize", &textures[i], &builder));
    }
    Object* list[]{textures, textures + 1};
    Call("nvnWindowBuilderSetDefaults", &builder);
    Call("nvnWindowBuilderSetDevice", &builder, &device);
    Call("nvnWindowBuilderSetNativeWindow", &builder, mode == 2 ? vi.parcel : vi.native);
    Call("nvnWindowBuilderSetTextures", &builder, 2, list);
    Check(Call("nvnWindowInitialize", &window, &builder));
    Check(Call("nvnWindowGetPresentInterval", &window) == 1);
    u32 index = 99;
    Check(!Call("nvnWindowAcquireTexture", &window, &sync, &index) && index == 0);
    Check(!Call("nvnSyncWait", &sync, 0));
    Check(Call("nvnQueueWaitSync", &queue, &sync));
    Call("nvnQueuePresentTexture", &queue, &window, index);
    Svc<0x17>(first);
    Check(!Call("nvnQueueAcquireTexture", &queue, &window, &index) && index == 1);
    Call("nvnQueuePresentTexture", &queue, &window, index);
    Svc<0x17>(first);
    const auto old = vi.native[3];
    vi.Send(vi.app, 2021, 2, 1);
    const auto reopened = vi.Open();
    Check(old != vi.native[3]);
    if (mode == 1) {
        Call("nvnWindowAcquireTexture", &window, &sync, &index);
        __builtin_trap();
    }
    Call("nvnWindowFinalize", &window);
    Check(Call("nvnWindowInitialize", &window, &builder));
    Check(!Call("nvnQueueAcquireTexture", &queue, &window, &index) && index == 0);
    Object command;
    Check(Call("nvnCommandBufferInitialize", &command, &device));
    Call("nvnCommandBufferAddCommandMemory", &command, &pool, 0xc000, 4096);
    Call("nvnCommandBufferBeginRecording", &command);
    Call("nvnCommandBufferSetRenderTargets", &command, 1, list, 0, 0, 0);
    Call("nvnCommandBufferSetViewport", &command, 0, 0, 32, 16);
    Call("nvnCommandBufferSetScissor", &command, 0, 0, 32, 16);
    const float color[]{1, 0, 0, 1};
    Call("nvnCommandBufferClearColor", &command, 0, color, 15);
    const auto handle = Call("nvnCommandBufferEndRecording", &command);
    Call("nvnQueueSubmitCommands", &queue, 1, &handle);
    Call("nvnQueuePresentTexture", &queue, &window, index);
    Svc<0x17>(reopened);
    Call("nvnWindowFinalize", &window);
    if (mode == 4) {
        vi.Hold();
    }
    Svc<7>(0);
}

} // namespace lichii
