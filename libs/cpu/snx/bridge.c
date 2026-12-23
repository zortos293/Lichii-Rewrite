#include "cpu/snx/bridge.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/cpu/recompiler/jit/jit_service.h"
#include <scarletnx/snx_recompiler.h>

/* The value that cmake/scarletnx/confine.patch gives it. An unpatched library stops here. */
static_assert(SNX_ABI == LX_SNX_ABI);

struct LxSnxCode {
    uint8_t* memory;
    uint64_t address_mask;
    SnxU64 features;
    int target;
    SnxCodeImage* images;
    size_t image_count;
    SnxJitService* jit;
};

struct LxSnxPage {
    _Atomic(GuestFn) slots[LX_SNX_PAGE_SIZE / 4];
};

enum { JUMP_RESUME = 1, JUMP_EXIT, JUMP_RESTART };

struct LxSnxThread {
    CPU cpu;
    RtAPI api;
    LxSnxCode* code;
    LxSnxCallbacks callbacks;
    void* context;
    jmp_buf loop;
    uint64_t previous_base;
    _Atomic(GuestFn)* previous;
    GuestFn target;
    uint32_t word;
    bool redispatch;
};

/* RtAPI.ticks has no argument. */
static thread_local LxSnxThread* running;

static SnxCodeImage code_image(const LxSnxCode* code, const LxSnxImage* image) {
    return (SnxCodeImage){
        .image = code->memory + image->address,
        .image_size = image->size,
        .base = image->address,
        .text_size = image->size,
        .functions = image->entries,
        .function_count = image->entry_count,
        .atomic_words = 1, /* the guest may write code while a compile reads it */
    };
}

LxSnxCode* lx_snx_code_new(const LxSnxConfig* config, char* error, size_t error_size) {
    if (config->abi != LX_SNX_ABI || snx_recompiler_abi() != LX_SNX_ABI) {
        snprintf(error, error_size, "ScarletNX ABI mismatch");
        return NULL;
    }
    snprintf(error, error_size, "out of memory");
    LxSnxCode* code = calloc(1, sizeof *code);
    if (!code)
        return NULL;
    code->memory = config->memory;
    code->address_mask = config->address_mask;
    code->features = config->ounce ? SNX_A64_TARGET_OUNCE : SNX_A64_TARGET_SWITCH;
    code->target = config->ounce ? SNX_RECOMPILER_A64_OUNCE : SNX_RECOMPILER_A64_SWITCH;
    code->image_count = config->image_count;
    code->images = calloc(config->image_count + 1, sizeof *code->images);
    if (!code->images)
        goto fail;

    for (size_t i = 0; i < config->image_count; ++i)
        code->images[i] = code_image(code, &config->images[i]);

    const SnxJitConfig jit = {
        .images = code->images,
        .image_count = code->image_count,
        .hook_direct_calls = 1, /* or Invalidate would miss direct calls */
        .features = code->features,
        .cache_path = config->cache_path,
    };
    code->jit = snx_jit_service_new(&jit, error, error_size);
    if (code->jit)
        return code;

fail:
    lx_snx_code_free(code);
    return NULL;
}

void lx_snx_code_free(LxSnxCode* code) {
    if (code->jit)
        snx_jit_service_free(code->jit);
    free(code->images);
    free(code);
}

int lx_snx_map(LxSnxCode* code, const LxSnxImage* image) {
    const SnxCodeImage added = code_image(code, image);
    return snx_jit_add_image(code->jit, &added);
}

void lx_snx_unmap(LxSnxCode* code, uint64_t address) {
    snx_jit_remove_image(code->jit, address);
}

void lx_snx_drain(LxSnxCode* code) {
    snx_jit_drain(code->jit);
}

void lx_snx_invalidate(LxSnxCode* code, uint64_t address, uint64_t size, LxSnxRetire retire, void* context) {
    if (running && running->cpu.mem == code->memory)
        running->redispatch = true;
    snx_jit_invalidate_ranges(code->jit, address, size, retire, context);
}

LxSnxModule* lx_snx_compile_ahead(LxSnxCode* code, size_t index, char* error, size_t error_size) {
    const SnxCodeImage* image = &code->images[index];
    const struct snx_code_range range = {image->base, image->image, image->text_size};
    struct snx_recompiler* recompiler = snx_recompiler_new(SNX_RECOMPILER_FLAG_NATIVE);
    uint64_t* entries = calloc(image->function_count + 1, sizeof *entries);
    LxSnxModule* module = NULL;
    snprintf(error, error_size, "out of memory");
    if (!recompiler || !entries)
        goto done;

    for (size_t i = 0; i < image->function_count; ++i)
        entries[i] = image->base + image->functions[i];
    snx_recompiler_set_a64_target(recompiler, code->target);
    snx_recompiler_set_live_code(recompiler, 1);
    snx_recompiler_set_hook_direct_calls(recompiler, 1);
    module = snx_recompile_ranges(recompiler, &range, 1, entries, image->function_count);
    if (!module)
        snprintf(error, error_size, "%s", snx_recompiler_error(recompiler));

done:
    free(entries);
    if (recompiler)
        snx_recompiler_free(recompiler);
    return module;
}

void lx_snx_module_free(LxSnxModule* module) {
    snx_recompiled_free(module);
}

void lx_snx_module_range(const LxSnxModule* module, uint64_t* start, uint64_t* end) {
    snx_recompiled_range(module, start, end);
}

int lx_snx_module_cached(const LxSnxModule* module) {
    return snx_recompiled_functions(module) != 0 && snx_recompiled_x64_functions(module) == 0;
}

void lx_snx_module_invalidate(LxSnxModule* module, uint64_t address, uint64_t size, LxSnxRetire retire,
                              void* context) {
    snx_recompiled_invalidate(module, address, size, retire, context);
}

LxSnxStats lx_snx_stats(LxSnxCode* code) {
    SnxJitStats stats;
    snx_jit_stats(code->jit, &stats);
    return (LxSnxStats){.functions = stats.functions, .cached = stats.cached, .code_bytes = stats.bytes};
}

/* Generated code holds no guest state across a call to RtAPI, so the loop in lx_snx_run can take over. */
static void go_on(LxSnxThread* thread, uint64_t pc, LxSnxNext next) {
    thread->cpu.excl_on = 0;
    if (next == LX_SNX_EXIT)
        longjmp(thread->loop, JUMP_EXIT);
    if (thread->cpu.pc != pc || thread->redispatch)
        longjmp(thread->loop, JUMP_RESUME);
}

static void on_poll(CPU* cpu) {
    LxSnxThread* thread = cpu->thread;
    const uint64_t pc = cpu->pc;
    if (atomic_exchange_explicit(&cpu->poll, 0, memory_order_acquire))
        go_on(thread, pc, thread->callbacks.poll(thread->context));
}

static void on_svc(CPU* cpu, uint32_t number) {
    LxSnxThread* thread = cpu->thread;
    const uint64_t pc = cpu->pc;
    go_on(thread, pc, thread->callbacks.svc(thread->context, number));
    if (atomic_load_explicit(&cpu->poll, memory_order_relaxed))
        on_poll(cpu);
}

[[noreturn]] static void raise_exception(CPU* cpu, LxSnxException kind, uint64_t pc, uint32_t detail) {
    LxSnxThread* thread = cpu->thread;
    cpu->pc = pc;
    const LxSnxNext next = thread->callbacks.raise(thread->context, kind, pc, detail);
    cpu->excl_on = 0;
    longjmp(thread->loop, next == LX_SNX_EXIT ? JUMP_EXIT : JUMP_RESUME);
}

static void on_undefined(CPU* cpu, uint64_t pc, uint32_t word) {
    raise_exception(cpu, LX_SNX_UNDEFINED, pc, word);
}

static void on_breakpoint(CPU* cpu, uint64_t pc, uint32_t immediate) {
    raise_exception(cpu, LX_SNX_BREAKPOINT, pc, immediate);
}

LxSnxPage* lx_snx_page_new(void) {
    return calloc(1, sizeof(LxSnxPage));
}

void lx_snx_page_free(LxSnxPage* page) {
    free(page);
}

void lx_snx_clear(LxSnxPage* page, uint64_t first, uint64_t end) {
    for (uint64_t i = first / 4; i * 4 < end; ++i)
        atomic_store_explicit(&page->slots[i], NULL, memory_order_release);
}

static void select_page(LxSnxThread* thread, uint64_t base, _Atomic(GuestFn)* slots) {
    CPU* cpu = &thread->cpu;
    if (cpu->disp == slots)
        return;
    thread->previous_base = cpu->code_lo;
    thread->previous = cpu->disp;
    cpu->code_lo = base;
    cpu->code_hi = base + LX_SNX_PAGE_SIZE;
    cpu->disp = slots;
}

LxSnxLookup lx_snx_resolve(LxSnxThread* thread, uint64_t pc, LxSnxPage* page, LxSnxModule* const* modules,
                           size_t count) {
    select_page(thread, pc - pc % LX_SNX_PAGE_SIZE, page->slots);
    _Atomic(GuestFn)* slot = &page->slots[(pc % LX_SNX_PAGE_SIZE) / 4];
    GuestFn function = atomic_load_explicit(slot, memory_order_acquire);
    if (function) {
        thread->target = function;
        return LX_SNX_HIT;
    }
    for (size_t i = 0; !function && i < count; ++i)
        function = snx_recompiled_function(modules[i], pc);
    LxSnxLookup result = LX_SNX_HIT;
    if (!function) {
        function = snx_jit_wait(thread->code->jit, pc);
        if (!function) {
            memcpy(&thread->word, thread->code->memory + pc, sizeof thread->word);
            return LX_SNX_REFUSED;
        }
        result = LX_SNX_JIT;
    }
    atomic_store_explicit(slot, function, memory_order_release);
    thread->target = function;
    return result;
}

static void on_miss(CPU* cpu, uint64_t pc) {
    LxSnxThread* thread = cpu->thread;
    if (atomic_load_explicit(&cpu->poll, memory_order_relaxed)) {
        cpu->pc = pc;
        longjmp(thread->loop, JUMP_RESUME);
    }
    if (thread->previous && !(pc % 4) && pc - thread->previous_base < LX_SNX_PAGE_SIZE) {
        select_page(thread, thread->previous_base, thread->previous);
        thread->target = atomic_load_explicit(&cpu->disp[(pc - cpu->code_lo) / 4], memory_order_acquire);
        if (thread->target)
            goto dispatch;
    }
    switch (thread->callbacks.resolve(thread->context, pc)) {
    case LX_SNX_RESTART:
        cpu->pc = pc;
        longjmp(thread->loop, JUMP_RESTART);
    case LX_SNX_UNMAPPED:
        raise_exception(cpu, LX_SNX_NO_CODE, pc, 0);
    case LX_SNX_REFUSED:
        raise_exception(cpu, LX_SNX_UNDEFINED, pc, thread->word);
    case LX_SNX_HIT:
    case LX_SNX_JIT:
        break;
    }
dispatch:
    __extension__({ [[clang::musttail]] return thread->target(cpu, pc); });
}

static uint64_t on_ticks(void) {
    return running->callbacks.ticks(running->context);
}

static void on_code_changed(CPU* cpu, uint64_t line) {
    LxSnxThread* thread = cpu->thread;
    thread->callbacks.code_changed(thread->context, line & cpu->mem_mask, 64);
}

LxSnxThread* lx_snx_thread_new(const LxSnxCallbacks* callbacks, void* context) {
    LxSnxThread* thread = calloc(1, sizeof *thread);
    if (!thread)
        return NULL;
    thread->callbacks = *callbacks;
    thread->context = context;
    snx_runtime_defaults(&thread->api);
    thread->api.svc = on_svc;
    thread->api.undef = on_undefined;
    thread->api.brk = on_breakpoint;
    thread->api.poll = on_poll;
    thread->api.miss = on_miss;
    thread->api.ticks = on_ticks;
    thread->api.code_changed = on_code_changed;
    CPU* cpu = &thread->cpu;
    cpu->rt = &thread->api;
    cpu->thread = thread;
    return thread;
}

void lx_snx_thread_free(LxSnxThread* thread) {
    free(thread);
}

void* lx_snx_registers(LxSnxThread* thread) {
    return &thread->cpu;
}

int lx_snx_run(LxSnxThread* thread, LxSnxCode* code) {
    CPU* cpu = &thread->cpu;
    thread->code = code;
    cpu->mem = code->memory;
    cpu->mem_mask = code->address_mask;
    cpu->disp = NULL;
    thread->previous = NULL;
    cpu->code_lo = cpu->code_hi = 0;
    running = thread;
    switch (setjmp(thread->loop)) {
    case JUMP_RESTART:
        running = NULL;
        return 0;
    case JUMP_EXIT:
        lx_snx_finish(thread);
        return 1;
    default:
        for (;;) {
            thread->redispatch = false;
            if (atomic_load_explicit(&cpu->poll, memory_order_relaxed))
                on_poll(cpu);
            snx_lookup(cpu, cpu->pc)(cpu, cpu->pc);
        }
    }
}

void lx_snx_finish(LxSnxThread* thread) {
    thread->cpu.excl_on = 0;
    running = NULL;
}

void lx_snx_request_poll(LxSnxThread* thread) {
    atomic_store_explicit(&thread->cpu.poll, 1, memory_order_release);
}
