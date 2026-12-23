namespace lichii {

using u32 = unsigned;
using u64 = unsigned long long;
using Resolver = u64 (*)(void*, const char*);
extern "C" Resolver (*slot)(const char*);
extern "C" u32 expected;
extern "C" volatile u32 storage[];

struct Object {
    u64 words[64];
};

void Check(bool ok) {
    if (!ok) {
        __builtin_trap();
    }
}

extern "C" void Upload() {
    const auto resolve = slot("nvnDeviceGetProcAddress");
    const auto call = [resolve]<class... Args>(const char* name, Args... args) {
        const auto address = resolve(nullptr, name);
        Check(address != 0);
        return reinterpret_cast<u64 (*)(Args...)>(address)(args...);
    };
    Object builder, device, queue, pool, commands;
    call("nvnDeviceBuilderSetDefaults", &builder);
    Check(call("nvnDeviceInitialize", &device, &builder));
    call("nvnQueueBuilderSetDevice", &builder, &device);
    call("nvnQueueBuilderSetDefaults", &builder);
    Check(call("nvnQueueInitialize", &queue, &builder));
    call("nvnMemoryPoolBuilderSetDefaults", &builder);
    call("nvnMemoryPoolBuilderSetDevice", &builder, &device);
    call("nvnMemoryPoolBuilderSetStorage", &builder, storage, 65536);
    Check(call("nvnMemoryPoolInitialize", &pool, &builder));
    const auto address = call("nvnMemoryPoolGetBufferAddress", &pool);
    Check(call("nvnCommandBufferInitialize", &commands, &device));
    call("nvnCommandBufferBeginRecording", &commands);
    const u32 payload = 0x6543abcd;
    call("nvnCommandBufferUpdateUniformBuffer", &commands, address, 128, 20, 4, &payload);
    const auto handle = call("nvnCommandBufferEndRecording", &commands);
    Check(storage[5] == 0);
    call("nvnQueueSubmitCommands", &queue, 1, &handle);
    call("nvnQueueFinish", &queue);
    Check(storage[4] == 0 && storage[5] == expected && storage[6] == 0);
}

} // namespace lichii
