#include "clever_evm.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint8_t cpad[2048];
    uint64_t jd[32];
    uint8_t input[32];
    uint64_t env[64];
    uint64_t stack[4096];
    uint8_t memory[128];
    uint64_t res[16];
} Frame;

static uint64_t run_with_state(Frame *f, size_t len, uint64_t gas, uint64_t *state, size_t state_len,
                               uint64_t *journal, size_t journal_len, uint64_t *logs, size_t logs_len,
                               uint8_t *ldata, size_t ldata_len) {
    uint64_t transient[8] = {0};
    return clever_evm_run(f->cpad, len + 33, f->jd, 32, f->input, sizeof(f->input),
                          f->env, 64, gas, f->stack, f->memory, sizeof(f->memory),
                          state, state_len, transient, 8, logs, logs_len, ldata, ldata_len,
                          journal, journal_len, f->res, 16);
}

static uint64_t run(Frame *f, size_t len, uint64_t gas) {
    uint64_t state[8] = {0}, journal[8] = {0}, logs[24] = {0};
    uint8_t ldata[32] = {0};
    return run_with_state(f, len, gas, state, 8, journal, 8, logs, 24, ldata, sizeof(ldata));
}

static void load(Frame *f, const uint8_t *code, size_t len) {
    assert(clever_evm_analyze(code, len, f->cpad, sizeof(f->cpad), f->jd, 32) == len);
}

static void outcome(Frame *f, uint64_t pc, uint64_t sp, uint64_t gas, uint64_t msize) {
    assert(f->res[7] == pc);
    assert(f->res[8] == sp);
    assert(f->res[1] == gas);
    assert(f->res[9] == msize);
}

static void test_const_keccak(Frame *f) {
    const uint8_t hash[] = {
        0x60, 1, 0x5f, 0x52,                 /* [0,32) */
        0x60, 2, 0x60, 32, 0x52,             /* [32,64) */
        0x60, 64, 0x5f, 0x20, 0x00
    };
    uint8_t preimage[64] = {[31] = 1, [63] = 2};
    uint64_t digest[4];
    clever_evm_keccak256(preimage, sizeof(preimage), digest, 4);
    load(f, hash, sizeof(hash));
    assert(run(f, sizeof(hash), 100) == 0);
    outcome(f, 13, 1, 30, 64);
    assert(memcmp(f->stack, digest, sizeof(digest)) == 0);
    assert(run(f, sizeof(hash), 69) == 16);
    outcome(f, 12, 2, 0, 64);

    /* An overlapping byte store invalidates the stored-word fact. */
    uint8_t alias[sizeof(hash) + 5];
    memcpy(alias, hash, 9);
    memcpy(alias + 9, (const uint8_t[]){0x60, 9, 0x60, 31, 0x53}, 5);
    memcpy(alias + 14, hash + 9, sizeof(hash) - 9);
    preimage[31] = 9;
    clever_evm_keccak256(preimage, sizeof(preimage), digest, 4);
    load(f, alias, sizeof(alias));
    assert(run(f, sizeof(alias), 100) == 0);
    assert(memcmp(f->stack, digest, sizeof(digest)) == 0);
}

static void test_paired_keccak(Frame *f) {
    uint8_t code[] = {
        0x60, 6, 0x60, 32, 0x52,
        0x36, 0x5f, 0x35, 0x5f, 0x52,
        0x60, 0, 0x5f, 0x20,
        0x90, 0x5f, 0x52,
        0x60, 0, 0x60, 16, 0x01,            /* Assemble the second length with ADD. */
        0x60, 1, 0x60, 1, 0x03, 0x20, 0x00 /* Assemble offset zero with SUB. */
    };
    for (size_t i = 0; i < sizeof(f->input); ++i) f->input[i] = (uint8_t)(i + 17);
    for (uint8_t len = 32; len <= 64; len += 32) {
        code[11] = len;
        code[18] = len - 16;
        uint8_t first[64] = {[63] = 6}, second[64] = {[31] = 32, [63] = 6};
        uint64_t digests[8];
        memcpy(first, f->input, sizeof(f->input));
        clever_evm_keccak256(first, len, digests, 4);
        clever_evm_keccak256(second, len, digests + 4, 4);
        load(f, code, sizeof(code));
        assert(run(f, sizeof(code), 1000) == 0);
        assert(f->res[8] == 2 && memcmp(f->stack, digests, sizeof(digests)) == 0);
        uint64_t just_short = 999 - f->res[1];
        assert(run(f, sizeof(code), just_short) == 16);
        assert(f->res[7] == sizeof(code) - 2 && f->res[1] == 0);
        assert(memcmp(f->stack, digests, 4 * sizeof(uint64_t)) == 0);
    }
}

static void test_independent_keccak(Frame *f) {
    uint8_t code[] = {
        0x60, 1, 0x5f, 0x52,       /* m[0..32) = 1 */
        0x60, 2, 0x60, 64, 0x52,  /* m[64..96) = 2 */
        0x5f, 0x60, 96, 0x52,     /* expand to 128 bytes for the 64-byte pair */
        0x60, 32, 0x5f, 0x20,     /* first hash of m[0..n) */
        0x60, 32, 0x60, 64, 0x20, /* second hash of m[64..64+n) */
        0x00
    };
    const uint8_t first[64] = {[31] = 1}, second[64] = {[31] = 2};
    for (uint8_t n = 32; n <= 64; n += 32) {
        code[14] = code[18] = n;
        uint64_t hashes[8];
        clever_evm_keccak256(first, n, hashes, 4);
        clever_evm_keccak256(second, n, hashes + 4, 4);
        load(f, code, sizeof(code));
        assert(run(f, sizeof(code), 1000) == 0);
        assert(f->res[8] == 2 && memcmp(f->stack, hashes, sizeof(hashes)) == 0);
        uint64_t just_short = 999 - f->res[1];
        assert(run(f, sizeof(code), just_short) == 16);
        assert(f->res[7] == sizeof(code) - 2 && f->res[1] == 0);
        assert(memcmp(f->stack, hashes, 32) == 0);
    }
}

static void test_leaf_continuation(Frame *f) {
    const uint8_t code[] = {
        0x60, 7, 0x60, 40, 0x60, 9, 0x56,
        0x5b, 0x00,
        0x5b, 0x60, 2, 0x01, 0x90, 0x56,
    };
    load(f, code, sizeof(code));
    assert(run(f, sizeof(code), 100) == 0);
    outcome(f, 8, 1, 64, 0);
    assert(f->stack[0] == 42);
    assert(run(f, sizeof(code), 35) == 16);
    outcome(f, 7, 1, 0, 0);
    assert(f->stack[0] == 42);
    assert(run(f, sizeof(code), 34) == 16);
    outcome(f, 14, 2, 0, 0);
    assert(f->stack[0] == 42 && f->stack[4] == 7);

    const uint8_t split[] = {
        0x60, 7, 0x60, 40, 0x60, 9, 0x56,
        0x5b, 0x00,
        0x5b, 0x60, 14, 0x56, 0x00,
        0x5b, 0x60, 2, 0x01, 0x90, 0x56,
    };
    load(f, split, sizeof(split));
    assert(run(f, sizeof(split), 100) == 0);
    outcome(f, 8, 1, 52, 0);
    assert(f->stack[0] == 42);
}

static void test_signed_mac(Frame *f) {
    const uint8_t code[] = {
        0x5f, 0x35, 0x36, 0x52,             /* Store input at CALLDATASIZE. */
        0x5f, 0x35,                         /* Accumulator. */
        0x5f, 0x35, 0x5f, 0x0b,             /* Signed low byte of input. */
        0x36, 0x51, 0x02, 0x01, 0x00
    };
    load(f, code, sizeof(code));
    memset(f->input, 0, sizeof(f->input));
    f->input[31] = 254;
    assert(run(f, sizeof(code), 100) == 0);
    outcome(f, sizeof(code) - 1, 1, 54, 64);
    assert(f->stack[0] == UINT64_MAX - 253);
    assert(f->stack[1] == UINT64_MAX && f->stack[2] == UINT64_MAX && f->stack[3] == UINT64_MAX);
    assert(run(f, sizeof(code), 45) == 16);
    outcome(f, sizeof(code) - 2, 2, 0, 64);

    /* A wide memory operand takes the original EVM path. */
    f->input[21] = 1;
    f->input[31] = 3;
    assert(run(f, sizeof(code), 100) == 0);
    outcome(f, sizeof(code) - 1, 1, 54, 64);
    assert(f->stack[0] == 12 && f->stack[1] == (UINT64_C(1) << 18));
    assert(!(f->stack[2] | f->stack[3]));
}

static void test_signed_subtract_carry(Frame *f) {
    const uint8_t code[] = {
        0x60, 1,                         /* subtrahend */
        0x60, 255, 0x5f, 0x0b,           /* sign-extended -1 */
        0x03, 0x00
    };
    load(f, code, sizeof(code));
    assert(run(f, sizeof(code), 100) == 0);
    assert(f->res[8] == 1 && f->stack[0] == UINT64_MAX - 1);
    assert(f->stack[1] == UINT64_MAX && f->stack[2] == UINT64_MAX && f->stack[3] == UINT64_MAX);
}

static void test_wide_jump_destination(Frame *f) {
    const uint8_t code[] = {0x64, 1, 0, 0, 0, 7, 0x56, 0x5b, 0};
    load(f, code, sizeof(code));
    assert(run(f, sizeof(code), 100) == 19);
}

static void test_taken_loop_body(Frame *f) {
    const uint8_t code[] = {
        0x60, 3,
        0x5b, 0x5f, 0x81, 0x11, 0x60, 10, 0x57, 0x00,
        0x5b, 0x60, 1, 0x90, 0x03, 0x60, 255, 0x16, 0x60, 2, 0x56,
    };
    load(f, code, sizeof(code));
    assert(run(f, sizeof(code), 172) == 0);
    outcome(f, 9, 1, 0, 0);
    assert(f->stack[0] == 0);
    assert(run(f, sizeof(code), 171) == 16);
}

static void test_address_add(Frame *f) {
    const uint8_t code[] = {
        0x60, 42, 0x5f, 0x52,
        0x5f, 0x35, 0x60, 1, 0x01, 0x51, 0x00
    };
    load(f, code, sizeof(code));
    memset(f->input, 0, sizeof(f->input));
    assert(run(f, sizeof(code), 100) == 0);
    outcome(f, sizeof(code) - 1, 1, 72, 64);
    assert(f->stack[0] == 42 * 256);
    assert(run(f, sizeof(code), 27) == 16);
    outcome(f, sizeof(code) - 2, 1, 0, 32);

    /* The native guard must resume at ADD for a full-width wrapping base. */
    memset(f->input, 0xff, sizeof(f->input));
    assert(run(f, sizeof(code), 100) == 0);
    outcome(f, sizeof(code) - 1, 1, 75, 32);
    assert(f->stack[0] == 42 && !(f->stack[1] | f->stack[2] | f->stack[3]));
}

static void test_signed_shift_division(Frame *f) {
    const uint8_t code[] = {0x60, 2, 0x5f, 0x35, 0x05, 0x00};
    load(f, code, sizeof(code));
    memset(f->input, 0xff, sizeof(f->input));
    f->input[23] = 0xfe;
    f->input[31] = 0xfd; /* -2^64 - 3. */
    assert(run(f, sizeof(code), 100) == 0);
    outcome(f, sizeof(code) - 1, 1, 87, 0);
    assert(f->stack[0] == (UINT64_MAX >> 1));
    assert(f->stack[1] == UINT64_MAX && f->stack[2] == UINT64_MAX && f->stack[3] == UINT64_MAX);
}

static void test_load_windows(Frame *f) {
    const uint8_t wide_shift[] = {0x5f, 0x35, 0x60, 135, 0x1c, 0x00};
    load(f, wide_shift, sizeof(wide_shift));
    for (unsigned i = 0; i < 32; ++i) f->input[i] = (uint8_t)(240 + i);
    assert(run(f, sizeof(wide_shift), 100) == 0);
    outcome(f, 5, 1, 89, 0);
    assert(f->stack[0] == UINT64_C(0xeff1f3f5f7f9fbfd));
    assert(f->stack[1] == UINT64_C(0x01e1e3e5e7e9ebed));
    assert(!(f->stack[2] | f->stack[3]));

    const uint8_t memory_sign[] = {
        0x5f, 0x35, 0x36, 0x52,
        0x60, 32, 0x51, 0x60, 240, 0x1d, 0x00,
    };
    load(f, memory_sign, sizeof(memory_sign));
    assert(run(f, sizeof(memory_sign), 100) == 0);
    outcome(f, 10, 1, 72, 64);
    assert(f->stack[0] == UINT64_C(0xfffffffffffff0f1));
    assert(f->stack[1] == UINT64_MAX && f->stack[2] == UINT64_MAX && f->stack[3] == UINT64_MAX);

    const uint8_t dynamic_sign[] = {0x5f, 0x35, 0x34, 0x0b, 0x00};
    load(f, dynamic_sign, sizeof(dynamic_sign));
    memset(f->input, 0, sizeof(f->input));
    f->input[22] = 0x80;
    f->input[23] = 0x31;
    f->env[8] = 9;
    assert(run(f, sizeof(dynamic_sign), 100) == 0);
    outcome(f, 4, 1, 88, 0);
    assert(f->stack[0] == 0 && f->stack[1] == UINT64_C(0xffffffffffff8031));
    assert(f->stack[2] == UINT64_MAX && f->stack[3] == UINT64_MAX);
    f->env[9] = 1;
    assert(run(f, sizeof(dynamic_sign), 100) == 0);
    assert(f->stack[0] == 0 && f->stack[1] == 0x8031 && !(f->stack[2] | f->stack[3]));
    f->env[8] = f->env[9] = 0;
}

static void test_overlapping_copy(Frame *f) {
    const uint8_t code[] = {
        0x61, 1, 2, 0x5f, 0x52,
        0x61, 3, 4, 0x60, 32, 0x52,
        0x60, 5, 0x60, 64, 0x52,
        0x60, 3, 0x60, 31, 0x60, 30, 0x5e,
        0x5f, 0x51, 0x60, 32, 0x51, 0x60, 64, 0x51, 0x00,
    };
    load(f, code, sizeof(code));
    assert(run(f, sizeof(code), 100) == 0);
    assert(f->res[8] == 3 && f->res[9] == 96);
    assert(f->stack[0] == 0x0200 && f->stack[4] == 0x0304 && f->stack[8] == 5);
}

static void test_log_and_halt(Frame *f) {
    uint64_t state[8] = {0}, journal[8] = {0}, logs[24];
    uint8_t ldata[32];
    for (unsigned topics = 0; topics <= 4; ++topics) {
        uint8_t code[24] = {0x5f, 0x35, 0x5f, 0x52}; /* MSTORE(0, CALLDATALOAD(0)) */
        size_t len = 4;
        for (unsigned i = topics; i > 0; --i) {
            code[len++] = 0x60;
            code[len++] = (uint8_t)i;
        }
        memcpy(code + len, (const uint8_t[]){0x36, 0x5f, 0xa0 + topics, 0x00}, 4);
        len += 4;
        load(f, code, len);
        memset(f->input, 0xab, sizeof(f->input));
        memset(logs, 0xff, sizeof(logs));
        assert(run_with_state(f, len, 4000, state, 8, journal, 8, logs, 24, ldata, sizeof(ldata)) == 0);
        assert(f->res[5] == 1 && f->res[6] == sizeof(ldata));
        assert(logs[0] == 0 && logs[1] == topics && logs[2] == 0 && logs[3] == sizeof(ldata));
        for (unsigned i = 0; i < 4; ++i) {
            size_t base = 4 + 4 * i;
            assert(logs[base] == (i < topics ? i + 1 : 0));
            assert((logs[base + 1] | logs[base + 2] | logs[base + 3]) == 0);
        }
        assert(memcmp(ldata, f->input, sizeof(ldata)) == 0);
        assert(run_with_state(f, len, 4000, state, 8, journal, 8, logs, 23, ldata, sizeof(ldata)) == 64);
        f->env[57] = 1;
        assert(run_with_state(f, len, 4000, state, 8, journal, 8, logs, 24, ldata, sizeof(ldata)) == 21);
        f->env[57] = 0;
    }
    /* LOG0 expands two words and includes the zero-filled suffix. */
    const uint8_t expanding_log[] = {0x60, 33, 0x5f, 0xa0, 0x00};
    uint8_t large_log[64];
    load(f, expanding_log, sizeof(expanding_log));
    memset(f->memory, 0xff, sizeof(f->memory));
    assert(run_with_state(f, sizeof(expanding_log), 1000, state, 8, journal, 8,
                          logs, 24, large_log, sizeof(large_log)) == 0);
    outcome(f, 4, 0, 350, 64);
    assert(f->res[5] == 1 && f->res[6] == 33 && logs[3] == 33);
    for (size_t i = 0; i < 33; ++i) assert(large_log[i] == 0);
    assert(run_with_state(f, sizeof(expanding_log), 649, state, 8, journal, 8,
                          logs, 24, large_log, sizeof(large_log)) == 16);
    outcome(f, 3, 2, 0, 0);

    const uint8_t empty_revert[] = {0x5f, 0x5f, 0x19, 0xfd};
    load(f, empty_revert, sizeof(empty_revert));
    assert(run(f, sizeof(empty_revert), 7) == 2);
    outcome(f, 3, 0, 0, 0);
    assert(f->res[3] == 0 && f->res[4] == 0);
}

static void test_warm_storage(Frame *f) {
    // Storage account 0, key 0 hashes to the first entry. Original value is 1.
    uint64_t state[8 + 8 * 16] = {[0] = 8, [1] = 1, [8] = 1, [14] = 1, [18] = 1};
    uint64_t journal[25] = {0}, logs[24] = {0};
    uint8_t ldata[32] = {0};
    const uint8_t code[] = {
        0x5f, 0x54, 0x50,                    /* cold SLOAD */
        0x61, 0x12, 0x34, 0x5f, 0x55,        /* clean reset */
        0x5f, 0x54, 0x50,                    /* warm SLOAD */
        0x5f, 0x5f, 0x55,                    /* dirty clear */
        0x60, 1, 0x5f, 0x55,                 /* dirty restore */
        0x60, 1, 0x5f, 0x55,                 /* no-op */
        0x00
    };
    load(f, code, sizeof(code));
    assert(run_with_state(f, sizeof(code), 10000, state, sizeof(state) / 8, journal, 25, logs, 24,
                          ldata, sizeof(ldata)) == 0);
    assert(f->res[1] == 4573 && f->res[2] == 2800);
    assert(state[14] == 1 && state[18] == 1);
    assert(journal[0] == 5); /* cold flag plus the first write's four old limbs */
}

int main(void) {
    Frame f = {0};
    const uint8_t store[] = {0x60, 1, 0x60, 2, 1, 0x5f, 0x52, 0x60, 32, 0x5f, 0xf3};
    load(&f, store, sizeof(store));
    assert(run(&f, sizeof(store), 100) == 1);
    outcome(&f, 10, 0, 78, 32);
    assert(f.res[3] == 0 && f.res[4] == 32 && f.memory[31] == 3);
    assert(run(&f, sizeof(store), 7) == 16);
    outcome(&f, 4, 2, 0, 0);
    assert(f.stack[0] == 1 && f.stack[4] == 2);

    const uint8_t memory[] = {0x61, 0x0a, 0xbc, 0x5f, 0x52, 0x5b, 0x5f, 0x51, 0x5f, 0x53, 0};
    load(&f, memory, sizeof(memory));
    assert(run(&f, sizeof(memory), 100) == 0);
    outcome(&f, 10, 0, 78, 32);
    assert(f.memory[0] == 0xbc && f.memory[30] == 0x0a && f.memory[31] == 0xbc);

    const uint8_t copy[] = {0x60, 1, 0x5f, 0x60, 33, 0x37, 0x38, 0};
    load(&f, copy, sizeof(copy));
    f.input[0] = 0xab;
    assert(run(&f, sizeof(copy), 100) == 0);
    outcome(&f, 7, 1, 78, 64);
    assert(f.stack[0] == sizeof(copy) && f.memory[33] == 0xab);

    /* A word copied into freshly expanded memory must initialize every byte. */
    uint8_t copy_word[] = {0x60, 32, 0x60, 0, 0x5f, 0x37, 0};
    const uint8_t starts[] = {0, 31, 32};
    f.input[31] = 0xcd;
    for (size_t k = 0; k < sizeof(starts); ++k) {
        copy_word[3] = starts[k];
        load(&f, copy_word, sizeof(copy_word));
        memset(f.memory, 0xa5, sizeof(f.memory));
        assert(run(&f, sizeof(copy_word), 100) == 0);
        outcome(&f, 6, 0, 83, 32);
        for (size_t i = 0; i < 32; ++i) {
            size_t src = starts[k] + i;
            assert(f.memory[i] == (src < sizeof(f.input) ? f.input[src] : 0));
        }
        assert(f.memory[32] == 0xa5);
    }

    const uint8_t underflow[] = {0x5f, 0x01};
    load(&f, underflow, sizeof(underflow));
    assert(run(&f, sizeof(underflow), 100) == 17);
    outcome(&f, 1, 1, 0, 0);
    uint8_t overflow[1025];
    memset(overflow, 0x5f, sizeof(overflow));
    load(&f, overflow, sizeof(overflow));
    assert(run(&f, sizeof(overflow), 3000) == 18);
    outcome(&f, 1024, 1024, 0, 0);

    const uint8_t truncated[] = {0x61, 0x12};
    load(&f, truncated, sizeof(truncated));
    assert(run(&f, sizeof(truncated), 100) == 0);
    outcome(&f, 3, 1, 97, 0);
    assert(f.stack[0] == 0x1200);
    f.cpad[1] = 0x89; /* Same padded code address and length with new content. */
    assert(run(&f, sizeof(truncated), 100) == 0);
    assert(f.stack[0] == 0x8900);

    const uint8_t mask[] = {0x67, 0xff, 0xff, 0xff, 0xff, 0x12, 0x34, 0x56, 0x78, 0};
    load(&f, mask, sizeof(mask));
    assert(run(&f, sizeof(mask), 100) == 0);
    outcome(&f, 9, 1, 97, 0);
    assert(f.stack[0] == UINT64_C(0xffffffff12345678));

    const uint8_t permute[] = {0x60, 1, 0x60, 2, 0x60, 3, 0x5b, 0x91, 0x81, 0x90, 0x00};
    load(&f, permute, sizeof(permute));
    assert(run(&f, sizeof(permute), 100) == 0);
    outcome(&f, 10, 4, 81, 0);
    assert(f.stack[0] == 3 && f.stack[4] == 2 && f.stack[8] == 2 && f.stack[12] == 1);

    const uint8_t computed[] = {0x5f, 0x35, 0x56, 0xfe, 0x5b, 0x60, 42, 0};
    load(&f, computed, sizeof(computed));
    memset(f.input, 0, sizeof(f.input));
    f.input[31] = 4;
    assert(run(&f, sizeof(computed), 100) == 0);
    outcome(&f, 7, 1, 83, 0);
    assert(f.stack[0] == 42);
    f.jd[0] = 0; /* A caller-provided bitmap must override native analysis. */
    assert(run(&f, sizeof(computed), 100) == 19);
    outcome(&f, 2, 1, 0, 0);

    const uint8_t cond[] = {0x5f, 0x60, 0xff, 0x57, 0x5a, 0};
    load(&f, cond, sizeof(cond));
    assert(run(&f, sizeof(cond), 100) == 0);
    outcome(&f, 5, 1, 83, 0);
    assert(f.stack[0] == 83);

    const uint8_t compared[] = {0x60, 1, 0x60, 2, 0x11, 0x60, 9, 0x57, 0, 0x5b, 0x60, 42, 0};
    load(&f, compared, sizeof(compared));
    assert(run(&f, sizeof(compared), 100) == 0);
    outcome(&f, 12, 1, 74, 0);
    assert(f.stack[0] == 42);
    f.cpad[4] = 0x10;
    assert(run(&f, sizeof(compared), 100) == 0);
    outcome(&f, 8, 0, 78, 0);

    /* The top nine slots cross a backedge with one wide and eight narrow values. */
    enum { LOOP_HEADER = 21 };
    const uint8_t deep_loop[] = {
        0x60, 1, 0x60, 2, 0x60, 3, 0x60, 4, 0x60, 5, 0x60, 6, 0x60, 7, 0x60, 8, 0x60, 9,
        0x60, LOOP_HEADER, 0x56,
        0x5b, 0x88, 0x50, 0x60, 1, 0x90, 0x03, 0x80, 0x60, LOOP_HEADER, 0x57,
        0x88, 0
    };
    load(&f, deep_loop, sizeof(deep_loop));
    assert(run(&f, sizeof(deep_loop), 1000) == 0);
    outcome(&f, sizeof(deep_loop) - 1, 10, 680, 0);
    for (size_t i = 0; i < 10; ++i) {
        uint64_t expected = i < 8 ? i + 1 : i - 8;
        assert(f.stack[i * 4] == expected);
        assert(!(f.stack[i * 4 + 1] | f.stack[i * 4 + 2] | f.stack[i * 4 + 3]));
    }

    /* A computed jump can enter a block with a wider value than its static predecessor. */
    enum { NARROW_ENTRY = 20, WIDTH_JOIN = 26 };
    const uint8_t guarded_join[] = {
        0x5f, 0x35, 0x15, 0x60, NARROW_ENTRY, 0x57,
        0x68, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0x5f, 0x35, 0x56, 0xfe,
        0x5b, 0x60, 3, 0x60, WIDTH_JOIN, 0x56,
        0x5b, 0x80, 0
    };
    load(&f, guarded_join, sizeof(guarded_join));
    memset(f.input, 0, sizeof(f.input));
    assert(run(&f, sizeof(guarded_join), 100) == 0);
    outcome(&f, WIDTH_JOIN + 2, 2, 60, 0);
    assert(f.stack[0] == 3 && f.stack[4] == 3);
    f.input[31] = WIDTH_JOIN;
    assert(run(&f, sizeof(guarded_join), 100) == 0);
    outcome(&f, WIDTH_JOIN + 2, 2, 59, 0);
    assert(f.stack[0] == 0 && f.stack[1] == 1 && f.stack[4] == 0 && f.stack[5] == 1);

    /* A cloned loop path must preserve both the early exit and the second iteration's gas. */
    enum { TRACE_HEADER = 8, TRACE_BODY = 16 };
    const uint8_t loop_trace[] = {
        0x60, 3, 0x5f, 0x5f, 0x5f, 0x60, TRACE_HEADER, 0x56,
        0x5b, 0x83, 0x15, 0x15, 0x60, TRACE_BODY, 0x57, 0,
        0x5b, 0x92, 0x60, 1, 0x90, 0x03, 0x92, 0x83, 0x01, 0x60, TRACE_HEADER, 0x56
    };
    load(&f, loop_trace, sizeof(loop_trace));
    assert(run(&f, sizeof(loop_trace), 1000) == 0);
    outcome(&f, TRACE_BODY - 1, 4, 789, 0);
    assert(f.stack[0] == 0 && f.stack[12] == 3);
    assert(run(&f, sizeof(loop_trace), 131) == 16);
    outcome(&f, sizeof(loop_trace) - 1, 5, 0, 0);
    assert(f.stack[0] == 1 && f.stack[12] == 3 && f.stack[16] == TRACE_HEADER);

    /* Failed storage lookup restores all prepaid gas after the current op. */
    uint8_t expensive[66];
    memset(expensive, 0x19, sizeof(expensive));
    expensive[0] = 0x5f;
    expensive[1] = 0x54;
    expensive[65] = 0;
    load(&f, expensive, sizeof(expensive));
    assert(run(&f, sizeof(expensive), 7000) == 66);
    outcome(&f, 1, 1, 6998, 0);

    /* SDIV widens a signed machine overflow into a positive EVM word. */
    const uint8_t signed_div[] = {
        0x5f, 0x19, 0x67, 0x80, 0, 0, 0, 0, 0, 0, 0, 0x60, 7, 0x0b, 0x05, 0
    };
    load(&f, signed_div, sizeof(signed_div));
    assert(run(&f, sizeof(signed_div), 100) == 0);
    outcome(&f, 15, 1, 79, 0);
    assert(f.stack[0] == UINT64_C(0x8000000000000000));
    assert(!(f.stack[1] | f.stack[2] | f.stack[3]));

    /* With signed arithmetic in the frame, MUL still handles two wide inputs. */
    const uint8_t wide_mul[] = {
        0x60, 1, 0x60, 1, 0x05, 0x50, 0x5f, 0x35,
        0x68, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0x02, 0
    };
    load(&f, wide_mul, sizeof(wide_mul));
    memset(f.input, 0, sizeof(f.input));
    f.input[23] = 1;
    f.input[31] = 3;
    assert(run(&f, sizeof(wide_mul), 100) == 0);
    outcome(&f, 19, 1, 74, 0);
    assert(f.stack[0] == 3 && f.stack[1] == 4 && f.stack[2] == 1 && f.stack[3] == 0);

    /* Multiplication sees the same word after both the narrow and wide load paths. */
    const uint8_t load_mul[] = {
        0x60, 1, 0x80, 0x05, 0x50, 0x5f, 0x35, 0x80, 0x5f, 0x52,
        0x5f, 0x51, 0x02, 0
    };
    load(&f, load_mul, sizeof(load_mul));
    memset(f.input, 0, sizeof(f.input));
    f.input[31] = 2;
    assert(run(&f, sizeof(load_mul), 100) == 0);
    outcome(&f, sizeof(load_mul) - 1, 1, 61, 32);
    assert(f.stack[0] == 4 && !(f.stack[1] | f.stack[2] | f.stack[3]));
    memset(f.input, 0xff, sizeof(f.input));
    assert(run(&f, sizeof(load_mul), 100) == 0);
    outcome(&f, sizeof(load_mul) - 1, 1, 61, 32);
    assert(f.stack[0] == 1 && !(f.stack[1] | f.stack[2] | f.stack[3]));
    memset(f.input, 0, sizeof(f.input));
    f.input[22] = 1;
    f.input[31] = 3;
    assert(run(&f, sizeof(load_mul), 100) == 0);
    outcome(&f, sizeof(load_mul) - 1, 1, 61, 32);
    assert(f.stack[0] == 9 && f.stack[1] == 1536 && f.stack[2] == 65536 && f.stack[3] == 0);

    test_const_keccak(&f);
    test_paired_keccak(&f);
    test_independent_keccak(&f);
    test_leaf_continuation(&f);
    test_signed_mac(&f);
    test_signed_subtract_carry(&f);
    test_wide_jump_destination(&f);
    test_taken_loop_body(&f);
    test_address_add(&f);
    test_signed_shift_division(&f);
    test_load_windows(&f);
    test_overlapping_copy(&f);
    test_log_and_halt(&f);
    test_warm_storage(&f);
    puts("jit_test: resume, gas, stack, storage, logs, Keccak, memory, division, jump bitmap and code identity ok");
    return 0;
}
