#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#include "jit_internal.h"

#include <stdlib.h>
#include <sys/mman.h>

#if defined(__APPLE__) && defined(__aarch64__)
#include "jit_arm64.h"
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#elif defined(__linux__) && defined(__x86_64__)
#include "jit_x86_64.h"
#else
#error "The native host requires macOS ARM64 or Linux x86_64"
#endif

uint64_t clever_jit_image_build(CleverJitProgram *p, const uint8_t *table, uint32_t *patches) {
    size_t image_size = p->len * 1024u + 16384;
#if defined(__aarch64__)
    void *map = mmap(NULL, image_size, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
#elif defined(__x86_64__)
    image_size += 32768;
    void *map = mmap(NULL, image_size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    if (map == MAP_FAILED) return 0;
    uint64_t *graph = calloc(2u * p->len, sizeof(*graph));
    if (!graph) {
        munmap(map, image_size);
        return 0;
    }
    uint64_t result;
#if defined(__aarch64__)
    pthread_jit_write_protect_np(0);
    result = evmJitCompile(p->code, p->len + 33, (const uint64_t *)table, 256,
                                    map, image_size / 4, p->entries, p->len,
                                    p->jumps, p->len, p->bitmap, (p->len + 63) / 64,
                                    patches, p->len * 8, graph, p->len * 2u);
    pthread_jit_write_protect_np(1);
    result = (result & UINT64_C(0xffffffff00000000)) | ((uint32_t)result * 4u);
#elif defined(__x86_64__)
    uint64_t features = 0;
    if (!getenv("CLEVER_JIT_DISABLE_AVX512") &&
        __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512vl"))
        features |= 1;
    if (!getenv("CLEVER_JIT_DISABLE_BMI2_ADX") &&
        __builtin_cpu_supports("bmi2") && __builtin_cpu_supports("adx"))
        features |= 2;
    if ((features & 1) && __builtin_cpu_supports("movbe")) features |= 4;
    result = evmJitCompileX86(p->code, p->len + 33, (const uint64_t *)table, 256,
                             map, image_size, p->entries, p->len,
                             p->jumps, p->len, p->bitmap, (p->len + 63) / 64,
                             patches, p->len * 8, graph, p->len * 2u, features);
    if (result && mprotect(map, (uint32_t)result, PROT_READ | PROT_EXEC)) result = 0;
#endif
    free(graph);
    if (!result) {
        munmap(map, image_size);
        return 0;
    }
#if defined(__aarch64__)
    sys_icache_invalidate(map, (uint32_t)result);
#endif
    p->image = map;
    p->image_size = image_size;
    return result;
}

void clever_jit_image_free(CleverJitProgram *p) {
    if (p->image) munmap(p->image, p->image_size);
}
