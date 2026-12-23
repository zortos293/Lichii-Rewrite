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
    uint64_t code_lo, code_hi;
    _Atomic(GuestFn)* dispatch;
    SnxJitService* jit;
    struct snx_recompiled* ahead;
};

enum { JUMP_RESUME = 1, JUMP_EXIT };

struct LxSnxThread {
    CPU cpu;
    RtAPI api;
    LxSnxCode* code;
    LxSnxCallbacks callbacks;
    void* context;
    jmp_buf loop;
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

    for (size_t i = 0; i < config->image_count; ++i) {
        const LxSnxImage* image = &config->images[i];
        code->images[i] = code_image(code, image);
        if (!i || image->address < code->code_lo)
            code->code_lo = image->address;
        if (image->address + image->size > code->code_hi)
            code->code_hi = image->address + image->size;
    }
    code->dispatch = calloc((code->code_hi - code->code_lo) / 4 + 1, sizeof *code->dispatch);
    if (!code->dispatch)
        goto fail;

    const SnxJitConfig jit = {
        .images = code->images,
        .image_count = code->image_count,
        .dispatch = code->dispatch,
        .code_lo = code->code_lo,
        .code_hi = code->code_hi,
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
    if (code->ahead)
        snx_recompiled_free(code->ahead);
    free(code->dispatch);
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

/* The JIT service knows only the slots of its own functions, so it is told how far each of these reaches. */
static void retired(void* context, uint64_t start, uint64_t end) {
    const LxSnxCode* code = context;
    snx_jit_invalidate(code->jit, start, end - start);
}

void lx_snx_invalidate(LxSnxCode* code, uint64_t address, uint64_t size) {
    if (running && running->code == code)
        running->redispatch = true;
    if (code->ahead)
        snx_recompiled_invalidate(code->ahead, address, size, retired, code);
    snx_jit_invalidate(code->jit, address, size);
}

int lx_snx_compile_ahead(LxSnxCode* code, char* error, size_t error_size) {
    size_t entry_count = 0;
    for (size_t i = 0; i < code->image_count; ++i)
        entry_count += code->images[i].function_count;
    if (code->ahead || !entry_count) {
        snprintf(error, error_size, "%s", code->ahead ? "already compiled" : "no function entries");
        return -1;
    }
    struct snx_recompiler* recompiler = snx_recompiler_new(SNX_RECOMPILER_FLAG_NATIVE);
    struct snx_code_range* ranges = calloc(code->image_count + 1, sizeof *ranges);
    uint64_t* entries = calloc(entry_count + 1, sizeof *entries);
    struct snx_recompiled* module = NULL;
    snprintf(error, error_size, "out of memory");
    if (!recompiler || !ranges || !entries)
        goto done;

    size_t at = 0;
    for (size_t i = 0; i < code->image_count; ++i) {
        const SnxCodeImage* image = &code->images[i];
        ranges[i] = (struct snx_code_range){image->base, image->image, image->text_size};
        for (size_t j = 0; j < image->function_count; ++j)
            entries[at++] = image->base + image->functions[j];
    }
    snx_recompiler_set_a64_target(recompiler, code->target);
    snx_recompiler_set_live_code(recompiler, 1);
    snx_recompiler_set_hook_direct_calls(recompiler, 1);
    module = snx_recompile_ranges(recompiler, ranges, code->image_count, entries, entry_count);
    if (!module) {
        snprintf(error, error_size, "%s", snx_recompiler_error(recompiler));
        goto done;
    }
    code->ahead = module;
    for (uint64_t pc = code->code_lo; pc < code->code_hi; pc += 4) {
        const GuestFn function = snx_recompiled_function(module, pc);
        GuestFn empty = NULL;
        if (function)
            atomic_compare_exchange_strong_explicit(&code->dispatch[(pc - code->code_lo) / 4], &empty,
                                                    function, memory_order_release, memory_order_relaxed);
    }

done:
    free(entries);
    free(ranges);
    if (recompiler)
        snx_recompiler_free(recompiler);
    return module ? 0 : -1;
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

static void on_miss(CPU* cpu, uint64_t pc) {
    LxSnxThread* thread = cpu->thread;
    SnxJitService* jit = thread->code->jit;
    if (atomic_load_explicit(&cpu->poll, memory_order_relaxed)) {
        cpu->pc = pc;
        longjmp(thread->loop, JUMP_RESUME);
    }
    if (pc % 4)
        raise_exception(cpu, LX_SNX_NO_CODE, pc, 0);
    const GuestFn function = snx_jit_wait(jit, pc);
    if (function) {
        thread->callbacks.miss(thread->context);
        function(cpu, pc);
        return;
    }
    if (!snx_jit_covers(jit, pc))
        raise_exception(cpu, LX_SNX_NO_CODE, pc, 0);
    uint32_t word;
    memcpy(&word, thread->code->memory + pc, sizeof word);
    raise_exception(cpu, LX_SNX_UNDEFINED, pc, word);
}

static uint64_t on_ticks(void) {
    return running->callbacks.ticks(running->context);
}

static void on_code_changed(CPU* cpu, uint64_t line) {
    LxSnxThread* thread = cpu->thread;
    thread->callbacks.code_changed(thread->context, line & cpu->mem_mask, 64);
}

LxSnxThread* lx_snx_thread_new(LxSnxCode* code, const LxSnxCallbacks* callbacks, void* context) {
    LxSnxThread* thread = calloc(1, sizeof *thread);
    if (!thread)
        return NULL;
    thread->code = code;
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
    cpu->mem = code->memory;
    cpu->mem_mask = code->address_mask;
    cpu->disp = code->dispatch;
    cpu->code_lo = code->code_lo;
    cpu->code_hi = code->code_hi;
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

void lx_snx_run(LxSnxThread* thread) {
    CPU* cpu = &thread->cpu;
    cpu->excl_on = 0;
    running = thread;
    if (setjmp(thread->loop) != JUMP_EXIT)
        for (;;) {
            thread->redispatch = false;
            if (atomic_load_explicit(&cpu->poll, memory_order_relaxed))
                on_poll(cpu);
            snx_lookup(cpu, cpu->pc)(cpu, cpu->pc);
        }
    running = NULL;
}

void lx_snx_request_poll(LxSnxThread* thread) {
    atomic_store_explicit(&thread->cpu.poll, 1, memory_order_release);
}
