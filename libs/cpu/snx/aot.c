#include "cpu/snx/aot.h"

#include <stdio.h>
#include <stdlib.h>

#include "common/cpu/aarch64/a64_decoder.h"
#include "common/cpu/recompiler/jit/jit_cache.h"
#include <scarletnx/snx_recompiler.h>

static_assert(SNX_ABI == LX_SNX_ABI);

char* lx_snx_aot_key(int ounce) {
    return snx_jit_cache_key('2', 1, 0, ounce ? SNX_A64_TARGET_OUNCE : SNX_A64_TARGET_SWITCH);
}

LxSnxModule* lx_snx_aot(int ounce, const LxSnxRange* ranges, size_t count, const uint64_t* entries,
                        size_t entry_count, LxSnxBinary* binary, char* error, size_t error_size) {
    if (snx_recompiler_abi() != LX_SNX_ABI) {
        snprintf(error, error_size, "ScarletNX ABI mismatch");
        return NULL;
    }
    struct snx_recompiler* compiler = snx_recompiler_new(SNX_RECOMPILER_FLAG_NATIVE);
    struct snx_code_range* code = calloc(count, sizeof *code);
    LxSnxModule* module = NULL;
    if (!compiler || !code) {
        snprintf(error, error_size, "cannot allocate AOT compiler");
        goto done;
    }
    for (size_t i = 0; i < count; ++i)
        code[i] = (struct snx_code_range){ranges[i].address, ranges[i].bytes, ranges[i].size};
    struct snx_module_image image = {binary->data, binary->size};
    snx_recompiler_set_image(compiler, &image);
    snx_recompiler_set_jobs(compiler, 2);
    snx_recompiler_set_hook_direct_calls(compiler, 1);
    if (!snx_recompiler_set_a64_target(compiler,
                                       ounce ? SNX_RECOMPILER_A64_OUNCE : SNX_RECOMPILER_A64_SWITCH))
        module = snx_recompile_ranges(compiler, code, count, entries, entry_count);
    *binary = (LxSnxBinary){image.data, image.size};
    if (!module)
        snprintf(error, error_size, "%s", snx_recompiler_error(compiler));
done:
    free(code);
    snx_recompiler_free(compiler);
    return module;
}
