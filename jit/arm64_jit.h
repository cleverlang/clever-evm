#ifndef CLEVER_ARM64_JIT_H
#define CLEVER_ARM64_JIT_H

#include <stddef.h>
#include <stdint.h>

typedef struct CleverJitProgram CleverJitProgram;

/* 64-byte direct-mapped hot storage slot cache entry (per-evmResume epoch). */
typedef struct {
    uint64_t epoch;
    uint64_t acct;
    uint8_t *entry;
    uint64_t pad;
    uint64_t key[4];
} CleverJitHotSlot;

/* Frame state shared with generated code. Gas, PC, SP and MSIZE are published
 * before returning to the same interpreter loop that entered native code. */
typedef struct {
    uint8_t *stack;
    uint8_t *memory;
    const uint8_t *input;
    const uint8_t *env;
    uint64_t input_len;
    uint64_t gas;
    uint64_t pc;
    uint64_t sp;
    uint64_t msize;
    const uint32_t *jumps;
    const uint8_t *image;
    uintptr_t helper;
    const uint8_t *code;
    uint64_t code_len;
    uint64_t memory_len;
    uint8_t *storage;
    uint64_t storage_len;
    uint8_t *journal;
    uint64_t journal_len;
    uint8_t *context;
    uint8_t *modulus_cache;
    uint8_t *logs;
    uint64_t logs_len;
    uint8_t *ldata;
    uint64_t ldata_len;
    uint64_t storage_mask;
    uint64_t journal_cap;
    CleverJitHotSlot *hot_slots;
    uint64_t hot_epoch;
    uint64_t self_acct;
    uint64_t is_static;
    uintptr_t keccak_fast;
} CleverJitFrame;

void clever_jit_hint_code(const uint8_t *ct, uint64_t ct_len,
                          const uint8_t *ca, uint64_t ca_len,
                          const uint8_t *ja, uint64_t ja_len, uint64_t id);
const CleverJitProgram *clever_jit_prepare(const uint8_t *code, uint64_t padded_len,
                                          const uint8_t *jd, uint64_t jd_len,
                                          const uint8_t *optable);
void clever_jit_run(const CleverJitProgram *program, CleverJitFrame *frame);

#ifdef CLEVER_JIT_PROFILE
void clever_jit_profile(unsigned op, uint64_t sp, const uint8_t *stack);
void clever_jit_profile_helper(unsigned op, const uint8_t *args);
#endif

#endif
