#ifndef LICHII_CPU_SNX_BRIDGE_H
#define LICHII_CPU_SNX_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ScarletNX's JIT service and guest threads without its types: its internal headers are not C++. */

typedef struct LxSnxCode LxSnxCode;
typedef struct LxSnxThread LxSnxThread;
typedef struct LxSnxPage LxSnxPage;
typedef struct snx_recompiled LxSnxModule;

enum { LX_SNX_ABI = 1019, LX_SNX_PAGE_SIZE = 4096 };

typedef struct LxSnxImage {
    uint64_t address;
    uint64_t size;
    const uint64_t* entries; /* offsets from address, for as long as the image is mapped */
    size_t entry_count;
} LxSnxImage;

typedef struct LxSnxConfig {
    unsigned abi;
    uint8_t* memory;
    uint64_t address_mask;
    int ounce;
    const LxSnxImage* images; /* copied */
    size_t image_count;
    const char* cache_path; /* UTF-8, or NULL. Used in place */
} LxSnxConfig;

typedef enum LxSnxNext { LX_SNX_RESUME, LX_SNX_EXIT } LxSnxNext;

typedef enum LxSnxException { LX_SNX_UNDEFINED, LX_SNX_BREAKPOINT, LX_SNX_NO_CODE } LxSnxException;

typedef enum LxSnxLookup {
    LX_SNX_HIT,
    LX_SNX_JIT,
    LX_SNX_UNMAPPED,
    LX_SNX_REFUSED,
    LX_SNX_RESTART
} LxSnxLookup;

typedef struct LxSnxCallbacks {
    LxSnxNext (*svc)(void* context, uint32_t number);
    LxSnxNext (*poll)(void* context);
    LxSnxNext (*raise)(void* context, LxSnxException kind, uint64_t address, uint32_t detail);
    uint64_t (*ticks)(void* context);
    LxSnxLookup (*resolve)(void* context, uint64_t pc);
    void (*code_changed)(void* context, uint64_t address, uint64_t size);
} LxSnxCallbacks;

typedef struct LxSnxStats {
    uint64_t functions;
    uint64_t cached;
    uint64_t code_bytes;
} LxSnxStats;

LxSnxCode* lx_snx_code_new(const LxSnxConfig* config, char* error, size_t error_size);
/* Every thread of it is gone. */
void lx_snx_code_free(LxSnxCode* code);
/* 0, or -1 for an overlap or too many images. */
int lx_snx_map(LxSnxCode* code, const LxSnxImage* image);
void lx_snx_unmap(LxSnxCode* code, uint64_t address);
void lx_snx_drain(LxSnxCode* code);
typedef void (*LxSnxRetire)(void* context, uint64_t start, uint64_t end);
void lx_snx_invalidate(LxSnxCode* code, uint64_t address, uint64_t size, LxSnxRetire retire, void* context);
LxSnxModule* lx_snx_compile_ahead(LxSnxCode* code, size_t index, char* error, size_t error_size);
void lx_snx_module_free(LxSnxModule* module);
void lx_snx_module_range(const LxSnxModule* module, uint64_t* start, uint64_t* end);
int lx_snx_module_cached(const LxSnxModule* module);
void lx_snx_module_invalidate(LxSnxModule* module, uint64_t address, uint64_t size, LxSnxRetire retire,
                              void* context);
LxSnxStats lx_snx_stats(LxSnxCode* code);

LxSnxPage* lx_snx_page_new(void);
void lx_snx_page_free(LxSnxPage* page);
void lx_snx_clear(LxSnxPage* page, uint64_t first, uint64_t end);
LxSnxLookup lx_snx_resolve(LxSnxThread* thread, uint64_t pc, LxSnxPage* page, LxSnxModule* const* modules,
                           size_t count);
LxSnxThread* lx_snx_thread_new(const LxSnxCallbacks* callbacks, void* context);
void lx_snx_thread_free(LxSnxThread* thread);
/* Laid out as lichii::cpu::Registers, which layout.cpp checks. */
void* lx_snx_registers(LxSnxThread* thread);
/* Returns zero to resume on a replacement JIT after all native frames have unwound. */
int lx_snx_run(LxSnxThread* thread, LxSnxCode* code);
/* A fault escaped the dispatch loop without running its exit path. */
void lx_snx_finish(LxSnxThread* thread);
void lx_snx_request_poll(LxSnxThread* thread);

#ifdef __cplusplus
}
#endif

#endif
