#ifndef LICHII_CPU_SNX_AOT_H
#define LICHII_CPU_SNX_AOT_H

#include "cpu/snx/bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LxSnxRange {
    uint64_t address;
    const uint8_t* bytes;
    size_t size;
} LxSnxRange;

typedef struct LxSnxBinary {
    uint8_t* data;
    size_t size;
} LxSnxBinary;

/* The caller frees the key and any newly linked binary with free(). */
char* lx_snx_aot_key(int ounce);
/* A nonempty binary is load-only; an empty one receives the image from a new compile. */
LxSnxModule* lx_snx_aot(int ounce, const LxSnxRange* ranges, size_t count, const uint64_t* entries,
                        size_t entry_count, LxSnxBinary* binary, char* error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
