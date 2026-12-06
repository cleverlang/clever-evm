#ifndef CLEVER_JIT_INTERNAL_H
#define CLEVER_JIT_INTERNAL_H

#include "arm64_jit.h"

enum { MAX_CODE = 49152, CACHE_SETS = 16, CACHE_WAYS = 4 };

/* The instruction encoder uses these AAPCS64 offsets directly. */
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
FIELD_AT(hot_slots, 216);
FIELD_AT(hot_epoch, 224);
FIELD_AT(self_acct, 232);
FIELD_AT(is_static, 240);
FIELD_AT(keccak_fast, 248);
#undef FIELD_AT
_Static_assert(sizeof(CleverJitHotSlot) == 64, "JIT hot slot size");
_Static_assert(offsetof(CleverJitHotSlot, epoch) == 0, "JIT hot slot epoch");
_Static_assert(offsetof(CleverJitHotSlot, acct) == 8, "JIT hot slot acct");
_Static_assert(offsetof(CleverJitHotSlot, entry) == 16, "JIT hot slot entry");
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
    size_t image_size;
    unsigned len;
    unsigned hits;
    unsigned has_code_hash;
};

uint64_t clever_jit_image_build(CleverJitProgram *program, const uint8_t *table,
                                uint32_t *patches);
void clever_jit_image_free(CleverJitProgram *program);

#endif
