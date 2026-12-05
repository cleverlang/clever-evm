#ifndef CLEVER_ARM64_JIT_H
#define CLEVER_ARM64_JIT_H

#include <stddef.h>
#include <stdint.h>

typedef struct CleverJitProgram CleverJitProgram;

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
} CleverJitFrame;

const CleverJitProgram *clever_jit_prepare(const uint8_t *code, uint64_t padded_len,
                                          const uint8_t *jd, uint64_t jd_len,
                                          const uint8_t *optable);
void clever_jit_run(const CleverJitProgram *program, CleverJitFrame *frame);

#endif
