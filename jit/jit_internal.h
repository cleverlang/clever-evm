#ifndef CLEVER_JIT_INTERNAL_H
#define CLEVER_JIT_INTERNAL_H

#include "arm64_jit.h"

enum { MAX_CODE = 49152, CACHE_SETS = 16, CACHE_WAYS = 4 };
enum { JIT_STORAGE = 1, JIT_MULMOD = 2 };

/* Both native encoders use these frame offsets directly. */
#define FIELD_AT(field, offset) \
    _Static_assert(offsetof(CleverJitFrame, field) == offset, "JIT frame ABI " #field)
FIELD_AT(stack, 0);
FIELD_AT(memory, 8);
FIELD_AT(input, 16);
FIELD_AT(env, 24);
FIELD_AT(input_len, 32);
FIELD_AT(gas, 40);
FIELD_AT(pc, 48);
FIELD_AT(sp, 56);
FIELD_AT(msize, 64);
FIELD_AT(jumps, 72);
FIELD_AT(image, 80);
FIELD_AT(helper, 88);
FIELD_AT(memory_len, 112);
FIELD_AT(storage, 120);
FIELD_AT(journal, 136);
FIELD_AT(context, 152);
FIELD_AT(logs, 168);
FIELD_AT(log_cap, 176);
FIELD_AT(ldata, 184);
FIELD_AT(ldata_len, 192);
FIELD_AT(journal_cap, 208);
FIELD_AT(hot_slots, 216);
FIELD_AT(hot_epoch, 224);
FIELD_AT(self_acct, 232);
FIELD_AT(is_static, 240);
FIELD_AT(keccak_fast, 248);
FIELD_AT(halt, 256);
#if defined(__x86_64__)
FIELD_AT(code_len, 104);
#endif
#undef FIELD_AT
_Static_assert(sizeof(CleverJitHotSlot) == 64, "JIT hot slot size");
_Static_assert(offsetof(CleverJitHotSlot, epoch) == 0, "JIT hot slot epoch");
_Static_assert(offsetof(CleverJitHotSlot, entry) == 8, "JIT hot slot entry");
_Static_assert(offsetof(CleverJitHotSlot, journaled) == 16, "JIT hot slot journaled");
_Static_assert(offsetof(CleverJitHotSlot, key) == 32, "JIT hot slot key");

struct CleverJitProgram {
    uint8_t *code;
    uint8_t *image;
    uint32_t *entries;
    uint32_t *jumps;
    uint64_t *bitmap;
    uint64_t hash;
    uint64_t last_use;
    uint64_t code_hash[4];
    const uint8_t *bound_code;
    const uint8_t *bound_jd;
    size_t image_size;
    unsigned len;
    unsigned hits;
    unsigned features;
};

uint64_t clever_jit_image_build(CleverJitProgram *program, const uint8_t *table,
                                uint32_t *patches);
void clever_jit_image_free(CleverJitProgram *program);

static inline void clever_jit_run_entry(const CleverJitProgram *p, CleverJitFrame *frame, uint32_t offset) {
    frame->jumps = p->jumps;
    frame->image = p->image;
    typedef void (*NativeEntry)(CleverJitFrame *, const void *);
    NativeEntry entry = (NativeEntry)(void *)p->image;
#if defined(__arm64e__)
    entry = __builtin_ptrauth_sign_unauthenticated(entry, 0, 0);
#endif
    entry(frame, p->image + offset);
}

static inline void clever_jit_run(const CleverJitProgram *p, CleverJitFrame *frame) {
    if (frame->pc >= p->len) return;
    uint32_t offset = p->entries[frame->pc];
    if (offset) clever_jit_run_entry(p, frame, offset);
}

#endif
