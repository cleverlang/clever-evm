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

static uint64_t run(Frame *f, size_t len, uint64_t gas) {
    uint64_t state[8] = {0}, transient[8] = {0}, journal[8] = {0}, logs[24] = {0};
    uint8_t ldata[32] = {0};
    return clever_evm_run(f->cpad, len + 33, f->jd, 32, f->input, sizeof(f->input),
                          f->env, 64, gas, f->stack, f->memory, sizeof(f->memory),
                          state, 8, transient, 8, logs, 24, ldata, sizeof(ldata), journal, 8,
                          f->res, 16);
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

    puts("jit_test: resume, gas, stack, memory, division, jump bitmap and code identity ok");
    return 0;
}
