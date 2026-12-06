#define _DARWIN_C_SOURCE
#include "jit_internal.h"
#include "jit_arm64.h"

#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>

#if !defined(__APPLE__) || !defined(__aarch64__)
#error "The native host requires Apple Silicon"
#endif

uint64_t clever_jit_image_build(CleverJitProgram *p, const uint8_t *table, uint32_t *patches) {
    size_t image_size = p->len * 1024u + 16384;
    void *map = mmap(NULL, image_size, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (map == MAP_FAILED) return 0;
    uint64_t *graph = calloc(2u * p->len, sizeof(*graph));
    if (!graph) {
        munmap(map, image_size);
        return 0;
    }
    pthread_jit_write_protect_np(0);
    uint64_t result = evmJitCompile(p->code, p->len + 33, (const uint64_t *)table, 256,
                                    map, image_size / 4, p->entries, p->len,
                                    p->jumps, p->len, p->bitmap, (p->len + 63) / 64,
                                    patches, p->len * 8, graph, p->len * 2u);
    pthread_jit_write_protect_np(1);
    free(graph);
    if (!result) {
        munmap(map, image_size);
        return 0;
    }
    sys_icache_invalidate(map, (uint32_t)result * 4u);
    p->image = map;
    p->image_size = image_size;
    return result;
}

void clever_jit_image_free(CleverJitProgram *p) {
    if (p->image) munmap(p->image, p->image_size);
}

void clever_jit_run(const CleverJitProgram *p, CleverJitFrame *frame) {
    if (frame->pc >= p->len) return;
    uint32_t offset = p->entries[frame->pc];
    if (!offset) return;
    frame->jumps = p->jumps;
    frame->image = p->image;
    typedef void (*NativeEntry)(CleverJitFrame *, const void *);
    NativeEntry entry = (NativeEntry)(void *)p->image;
#if defined(__arm64e__)
    entry = __builtin_ptrauth_sign_unauthenticated(entry, 0, 0);
#endif
    entry(frame, p->image + offset);
}
