#ifndef CLEVER_JIT_A64_H
#define CLEVER_JIT_A64_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t *words;
    uint32_t count;
    uint32_t capacity;
    bool failed;
} A64;

enum {
    A_EQ = 0, A_NE, A_HS, A_LO, A_MI, A_PL, A_VS, A_VC,
    A_HI, A_LS, A_GE, A_LT, A_GT, A_LE
};
#define A_ADD UINT32_C(0x8b000000)
#define A_ADDS UINT32_C(0xab000000)
#define A_ADC UINT32_C(0x9a000000)
#define A_SUB UINT32_C(0xcb000000)
#define A_SUBS UINT32_C(0xeb000000)
#define A_SBC UINT32_C(0xda000000)
#define A_SBCS UINT32_C(0xfa000000)
#define A_ADCS UINT32_C(0xba000000)
#define A_AND UINT32_C(0x8a000000)
#define A_ORR UINT32_C(0xaa000000)
#define A_EOR UINT32_C(0xca000000)
#define A_ORN UINT32_C(0xaa200000)
#define A_MUL UINT32_C(0x9b007c00)
#define A_UMULH UINT32_C(0x9bc07c00)
#define A_UDIV UINT32_C(0x9ac00800)
#define A_SDIV UINT32_C(0x9ac00c00)
#define A_LSLV UINT32_C(0x9ac02000)
#define A_LSRV UINT32_C(0x9ac02400)
#define A_ASRV UINT32_C(0x9ac02800)
#define A_LDR UINT32_C(0xf9400000)
#define A_STR UINT32_C(0xf9000000)
#define A_LDRB UINT32_C(0x39400000)
#define A_STRB UINT32_C(0x39000000)
#define A_LDP UINT32_C(0xa9400000)
#define A_STP UINT32_C(0xa9000000)
#define A_B UINT32_C(0x14000000)
#define A_BCOND UINT32_C(0x54000000)
#define A_CBZ UINT32_C(0xb4000000)
#define A_CBNZ UINT32_C(0xb5000000)
#define A_BTI_J UINT32_C(0xd503249f)
#define A_RET UINT32_C(0xd65f03c0)

enum { A_ZR = 31, A_SP = 31 };

static inline uint32_t a_emit(A64 *a, uint32_t word) {
    uint32_t at = a->count;
    if (at < a->capacity) {
        a->words[at] = word;
        a->count = at + 1;
    } else {
        a->failed = true;
    }
    return at;
}

static inline void a_patch(A64 *a, uint32_t at, uint32_t to) {
    if (a->failed) return;
    uint32_t word = a->words[at];
    int32_t delta = (int32_t)to - (int32_t)at;
    if (word == A_B && delta >= -(1 << 25) && delta < (1 << 25)) {
        a->words[at] = word | ((uint32_t)delta & 0x3ffffff);
    } else if (word != A_B && delta >= -(1 << 18) && delta < (1 << 18)) {
        a->words[at] = word | (((uint32_t)delta & 0x7ffff) << 5);
    } else {
        a->failed = true;
    }
}

static inline void a_rr(A64 *a, uint32_t op, unsigned d, unsigned n, unsigned m) {
    a_emit(a, op | (m << 16) | (n << 5) | d);
}

static inline void a_mov(A64 *a, unsigned d, unsigned n) {
    if (d != n) a_rr(a, A_ORR, d, A_ZR, n);
}

static inline void a_imm(A64 *a, unsigned d, uint64_t value) {
    /* MOVN can save three instructions for masks and negative offsets. */
    unsigned zero = 0, ones = 0;
    for (unsigned shift = 0; shift < 64; shift += 16) {
        unsigned part = (value >> shift) & 0xffff;
        zero += part == 0;
        ones += part == 0xffff;
    }
    bool negate = ones > zero;
    uint64_t bits = negate ? ~value : value;
    uint32_t op = negate ? 0x92800000 : 0xd2800000;
    for (unsigned shift = 0; shift < 64; shift += 16) {
        uint32_t part = (bits >> shift) & 0xffff;
        if (part || (shift == 48 && op != 0xf2800000)) {
            uint32_t operand = negate && op == 0xf2800000 ? part ^ 0xffff : part;
            a_emit(a, op | ((shift / 16) << 21) | (operand << 5) | d);
            op = 0xf2800000;
        }
    }
}

static inline bool a_small_imm(unsigned imm) {
    return imm < 4096 || (!(imm & 4095) && (imm >> 12) < 4096);
}

static inline void a_ri(A64 *a, uint32_t op, unsigned d, unsigned n, unsigned imm) {
    /* ADD, SUB, ADDS and SUBS have corresponding immediate encodings. */
    uint32_t shift = imm >= 4096 ? 1u : 0u;
    a_emit(a, (0x91000000 | (op & 0x60000000)) | (shift << 22) | ((imm >> (shift * 12)) << 10) | (n << 5) | d);
}

static inline void a_shift(A64 *a, uint32_t op, unsigned d, unsigned n, unsigned count) {
    if (!count) {
        a_mov(a, d, n);
        return;
    }
    unsigned immr = op == A_LSLV ? 64 - count : count;
    unsigned imms = op == A_LSLV ? 63 - count : 63;
    a_emit(a, (op == A_ASRV ? 0x93400000 : 0xd3400000) | (immr << 16) | (imms << 10) | (n << 5) | d);
}

static inline void a_bits(A64 *a, bool sign, unsigned d, unsigned n, unsigned lo, unsigned hi) {
    a_emit(a, (sign ? 0x93400000 : 0xd3400000) | (lo << 16) | (hi << 10) | (n << 5) | d);
}

static inline void a_extract(A64 *a, unsigned d, unsigned hi, unsigned lo, unsigned count) {
    a_emit(a, 0x93c00000 | (lo << 16) | (count << 10) | (hi << 5) | d);
}

static inline void a_msub(A64 *a, unsigned d, unsigned n, unsigned m, unsigned minuend) {
    a_emit(a, 0x9b008000 | (m << 16) | (minuend << 10) | (n << 5) | d);
}

static inline void a_load(A64 *a, uint32_t op, unsigned d, unsigned n, unsigned byte_offset) {
    unsigned scale = op == A_LDRB || op == A_STRB ? 1 : 8;
    a_emit(a, op | ((byte_offset / scale) << 10) | (n << 5) | d);
}

static inline void a_pair(A64 *a, uint32_t op, unsigned first, unsigned second,
                          unsigned base, int byte_offset, unsigned scratch) {
    if (byte_offset < -512 || byte_offset > 504) {
        a_ri(a, byte_offset < 0 ? A_SUB : A_ADD, scratch, base,
             (unsigned)(byte_offset < 0 ? -byte_offset : byte_offset));
        base = scratch;
        byte_offset = 0;
    }
    a_emit(a, op | (((uint32_t)(byte_offset / 8) & 127) << 15) | (second << 10) | (base << 5) | first);
}

static inline void a_rev(A64 *a, unsigned d, unsigned n) {
    a_emit(a, 0xdac00c00 | (n << 5) | d);
}

static inline void a_cset(A64 *a, unsigned d, unsigned cond) {
    a_emit(a, 0x9a9f07e0 | ((cond ^ 1) << 12) | d);
}

static inline void a_csel(A64 *a, unsigned d, unsigned n, unsigned m, unsigned cond) {
    a_emit(a, 0x9a800000 | (m << 16) | (cond << 12) | (n << 5) | d);
}

static inline void a_br(A64 *a, unsigned n) {
    a_emit(a, 0xd61f0000 | (n << 5));
}

#endif
