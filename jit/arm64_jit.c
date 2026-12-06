#define _DARWIN_C_SOURCE
#include "arm64_jit.h"
#include "a64.h"

#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#if !defined(__APPLE__) || !defined(__aarch64__)
#error "The native emitter requires Apple Silicon"
#endif

/* AAPCS64. The EVM cursor and frame state live in callee-saved registers.
 * x18 is reserved by Darwin. x1, x16, x17 and x19 are emitter temporaries.
 * The EVM stack cursor points one word above the top at each block entry. */
enum {
    TARGET = 1, T0 = 16, T1 = 17, ADDR = 19, FRAME = 20, STACK_BASE = 21,
    STACK = 22, GAS = 23, MSIZE = 24, MEMORY = 25, INPUT = 26, INPUT_LEN = 27,
    FRAME_BYTES = 3072, LINK_SAVE = 80, CALL_SAVE = 96, CALL_ARGS = 224,
    CALL_RESULT = CALL_ARGS + 96, SPILLS = CALL_RESULT + 32
};
enum {
    MAX_CODE = 49152, BLOCK_OPS = 64, MAX_VALUES = BLOCK_OPS + 17,
    CACHE_SETS = 16, CACHE_WAYS = 4
};

enum {
    OP_ADD = 0x01, OP_MUL, OP_SUB, OP_DIV, OP_SDIV, OP_MOD, OP_SMOD,
    OP_ADDMOD, OP_MULMOD, OP_SIGNEXTEND = 0x0b,
    OP_LT = 0x10, OP_GT, OP_SLT, OP_SGT, OP_EQ, OP_ISZERO,
    OP_AND, OP_OR, OP_XOR, OP_NOT, OP_BYTE, OP_SHL, OP_SHR, OP_SAR,
    OP_KECCAK256 = 0x20,
    OP_ADDRESS = 0x30, OP_ORIGIN = 0x32, OP_CALLER, OP_CALLVALUE, OP_CALLDATALOAD,
    OP_CALLDATASIZE, OP_CALLDATACOPY, OP_CODESIZE, OP_CODECOPY, OP_GASPRICE,
    OP_COINBASE = 0x41, OP_TIMESTAMP, OP_NUMBER, OP_PREVRANDAO, OP_GASLIMIT,
    OP_CHAINID, OP_BASEFEE = 0x48, OP_BLOBBASEFEE = 0x4a,
    OP_POP = 0x50, OP_MLOAD, OP_MSTORE, OP_MSTORE8, OP_SLOAD, OP_SSTORE, OP_JUMP, OP_JUMPI,
    OP_PC, OP_MSIZE, OP_GAS, OP_JUMPDEST, OP_PUSH0 = 0x5f, OP_PUSH32 = 0x7f,
    OP_DUP1, OP_DUP16 = 0x8f, OP_SWAP1, OP_SWAP16 = 0x9f
};

_Static_assert(SPILLS + MAX_VALUES * 32 <= FRAME_BYTES, "spill frame too small");

typedef void (*NativeEntry)(CleverJitFrame *, const void *);

struct CleverJitProgram {
    uint8_t *code;
    uint8_t *image;
    uint32_t *entries;
    uint32_t *jumps;
    uint64_t *bitmap;
    uint64_t hash;
    uint64_t last_use;
    size_t image_size;
    unsigned len;
    unsigned hits;
};

typedef struct {
    CleverJitProgram slots[CACHE_SETS][CACHE_WAYS];
    CleverJitProgram *last;
    uint64_t tick;
} Cache;

typedef struct {
    uint32_t at;
    unsigned pc;
} Patch;

typedef struct {
    unsigned begin, end, gas;
    int need, growth;
} Block;

/* Each virtual value has immutable backing or a dirty register copy. Values
 * with backing can be evicted without a store. Stack slots are relative to
 * the cursor at block entry and stay readable until the exit flush. */
typedef enum { CONSTANT, STACK_SLOT, SPILL_SLOT, DIRTY } Backing;
typedef struct {
    uint64_t literal[4];
    Backing backing;
    int slot;
    unsigned bits;
    unsigned refs;
    unsigned pins;
    unsigned reg[4];
    bool in_regs;
} Value;

typedef struct {
    A64 a;
    CleverJitProgram *program;
    Patch *patches;
    unsigned npatches;
    uint32_t exit;
    Value values[MAX_VALUES];
    unsigned stack[MAX_VALUES];
    unsigned count;
    unsigned height;
    int need;
    uint32_t used;
    unsigned owner[32];
} Compiler;

static inline void frame_load(A64 *a, unsigned reg, size_t offset) {
    a_load(a, A_LDR, reg, FRAME, (unsigned)offset);
}

#define LOAD(a, reg, field) frame_load(a, reg, offsetof(CleverJitFrame, field))
#define STORE(a, reg, field) a_load(a, A_STR, reg, FRAME, offsetof(CleverJitFrame, field))

static void cursor_delta(A64 *a, int slots) {
    if (slots) a_ri(a, slots < 0 ? A_SUB : A_ADD, STACK, STACK,
                    (unsigned)(slots < 0 ? -slots : slots) * 32);
}

static void compare_imm(A64 *a, unsigned reg, unsigned imm) {
    if (reg == A_ZR) {
        a_imm(a, ADDR, imm);
        a_rr(a, A_SUBS, A_ZR, A_ZR, ADDR);
    } else if (a_small_imm(imm)) {
        a_ri(a, A_SUBS, A_ZR, reg, imm);
    } else {
        a_imm(a, ADDR, imm);
        a_rr(a, A_SUBS, A_ZR, reg, ADDR);
    }
}

static void add_imm(A64 *a, unsigned dest, unsigned reg, unsigned imm) {
    if (a_small_imm(imm)) {
        a_ri(a, A_ADD, dest, reg, imm);
    } else {
        a_imm(a, ADDR, imm);
        a_rr(a, A_ADD, dest, reg, ADDR);
    }
}

static void emit_abi(Compiler *c) {
    A64 *a = &c->a;
    a_ri(a, A_SUB, A_SP, A_SP, FRAME_BYTES);
    for (unsigned reg = 19; reg < 29; reg += 2)
        a_pair(a, A_STP, reg, reg + 1, A_SP, (int)(reg - 19) * 8, ADDR);
    a_load(a, A_STR, 30, A_SP, LINK_SAVE);
    a_mov(a, FRAME, 0);
    LOAD(a, STACK_BASE, stack);
    LOAD(a, T0, sp);
    a_emit(a, A_ADD | (T0 << 16) | (5 << 10) | (STACK_BASE << 5) | STACK);
    LOAD(a, GAS, gas);
    LOAD(a, MSIZE, msize);
    LOAD(a, MEMORY, memory);
    LOAD(a, INPUT, input);
    LOAD(a, INPUT_LEN, input_len);
    a_br(a, TARGET);

    c->exit = a->count;
    STORE(a, TARGET, pc);
    STORE(a, GAS, gas);
    STORE(a, MSIZE, msize);
    a_rr(a, A_SUB, T0, STACK, STACK_BASE);
    a_shift(a, A_LSRV, T0, T0, 5);
    STORE(a, T0, sp);
    for (unsigned reg = 19; reg < 29; reg += 2)
        a_pair(a, A_LDP, reg, reg + 1, A_SP, (int)(reg - 19) * 8, ADDR);
    a_load(a, A_LDR, 30, A_SP, LINK_SAVE);
    a_ri(a, A_ADD, A_SP, A_SP, FRAME_BYTES);
    a_emit(a, A_RET);
}

static void exit_at(Compiler *c, unsigned pc) {
    a_imm(&c->a, TARGET, pc);
    a_patch(&c->a, a_emit(&c->a, A_B), c->exit);
}

static void link_at(Compiler *c, unsigned pc) {
    if (pc < c->program->len && c->program->entries[pc]) {
        c->patches[c->npatches++] = (Patch){a_emit(&c->a, A_B), pc};
    } else {
        exit_at(c, pc);
    }
}

static unsigned limbs(const Value *value) {
    return (value->bits + 63) / 64;
}

static void release(Compiler *c, Value *value) {
    if (!value->in_regs) return;
    for (unsigned i = 0; i < limbs(value); ++i) {
        if (value->reg[i] != A_ZR) c->used &= ~(UINT32_C(1) << value->reg[i]);
    }
    value->in_regs = false;
}

static int spill_offset(unsigned id) {
    return SPILLS + (int)id * 32;
}

static void spill(Compiler *c, unsigned id) {
    Value *value = &c->values[id];
    if (value->backing == DIRTY && value->refs) {
        for (unsigned i = 0; i < limbs(value); ++i)
            a_load(&c->a, A_STR, value->reg[i], A_SP, (unsigned)spill_offset(id) + 8 * i);
        value->backing = SPILL_SLOT;
    }
    release(c, value);
}

static unsigned alloc_reg(Compiler *c, unsigned id) {
    const uint32_t pool = UINT32_C(0x1000fffd); /* x28, x0, x2-x15 */
    uint32_t free_regs = pool & ~c->used;
    if (!free_regs) {
        for (uint32_t regs = c->used; regs; regs &= regs - 1) {
            unsigned reg = (unsigned)__builtin_ctz(regs);
            unsigned victim = c->owner[reg];
            if (!c->values[victim].pins) {
                spill(c, victim);
                free_regs = pool & ~c->used;
                break;
            }
        }
        if (!free_regs) {
            c->a.failed = true;
            return 9;
        }
    }
    unsigned reg = free_regs & (UINT32_C(1) << 28) ? 28 : (unsigned)__builtin_ctz(free_regs);
    c->owner[reg] = id;
    c->used |= UINT32_C(1) << reg;
    return reg;
}

static Value *in_regs(Compiler *c, unsigned id) {
    Value *value = &c->values[id];
    if (value->in_regs) return value;
    A64 *a = &c->a;
    unsigned n = limbs(value);
    for (unsigned i = 0; i < n; ++i) {
        value->reg[i] = value->backing == CONSTANT && !value->literal[i]
                            ? A_ZR : alloc_reg(c, id);
    }
    for (unsigned i = n; i < 4; ++i) value->reg[i] = A_ZR;
    value->in_regs = true;
    if (value->backing == CONSTANT) {
        for (unsigned i = 0; i < n; ++i)
            if (value->reg[i] != A_ZR) a_imm(a, value->reg[i], value->literal[i]);
    } else if (value->backing == STACK_SLOT) {
        a_pair(a, A_LDP, value->reg[0], value->reg[1], STACK, value->slot, ADDR);
        a_pair(a, A_LDP, value->reg[2], value->reg[3], STACK, value->slot + 16, ADDR);
    } else if (value->backing == SPILL_SLOT) {
        for (unsigned i = 0; i < n; ++i)
            a_load(a, A_LDR, value->reg[i], A_SP, (unsigned)spill_offset(id) + 8 * i);
    }
    return value;
}

static unsigned new_value(Compiler *c, Backing backing, unsigned bits) {
    unsigned id = c->count++;
    c->values[id] = (Value){.backing = backing, .bits = bits, .pins = 1};
    return id;
}

static void unpin(Compiler *c, unsigned id) {
    Value *value = &c->values[id];
    if (!--value->pins && !value->refs) release(c, value);
}

static void push(Compiler *c, unsigned id) {
    c->stack[c->height++] = id;
    ++c->values[id].refs;
}

static unsigned pop(Compiler *c) {
    unsigned id = c->stack[--c->height];
    --c->values[id].refs;
    ++c->values[id].pins;
    return id;
}

static void push_const(Compiler *c, const uint64_t literal[4]) {
    unsigned bits = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (literal[i]) bits = i * 64 + 64 - (unsigned)__builtin_clzll(literal[i]);
    unsigned id = new_value(c, CONSTANT, bits);
    memcpy(c->values[id].literal, literal, sizeof c->values[id].literal);
    push(c, id);
    unpin(c, id);
}

static void push_small(Compiler *c, uint64_t value) {
    push_const(c, (uint64_t[4]){value, 0, 0, 0});
}

static Value *push_result(Compiler *c, unsigned bits) {
    unsigned id = new_value(c, DIRTY, bits);
    Value *value = in_regs(c, id);
    push(c, id);
    unpin(c, id);
    return value;
}

static void read_pair(Compiler *c, unsigned id, unsigned limb, bool saved) {
    Value *value = &c->values[id];
    A64 *a = &c->a;
    if (value->in_regs) {
        a_mov(a, T0, value->reg[limb]);
        a_mov(a, T1, value->reg[limb + 1]);
    } else if (value->backing == CONSTANT) {
        if (value->literal[limb]) a_imm(a, T0, value->literal[limb]);
        else a_mov(a, T0, A_ZR);
        if (value->literal[limb + 1]) a_imm(a, T1, value->literal[limb + 1]);
        else a_mov(a, T1, A_ZR);
    } else if (value->backing == STACK_SLOT && !saved) {
        a_pair(a, A_LDP, T0, T1, STACK, value->slot + (int)limb * 8, ADDR);
    } else {
        unsigned n = limbs(value);
        int offset = spill_offset(id) + (int)limb * 8;
        if (limb + 1 < n) {
            a_pair(a, A_LDP, T0, T1, A_SP, offset, ADDR);
        } else {
            if (limb < n) a_load(a, A_LDR, T0, A_SP, (unsigned)offset);
            else a_mov(a, T0, A_ZR);
            a_mov(a, T1, A_ZR);
        }
    }
}

static void write_pair(Compiler *c, unsigned id, unsigned limb,
                       unsigned base, int offset, bool saved) {
    const Value *v = &c->values[id];
    A64 *a = &c->a;
    if (v->in_regs) {
        a_pair(a, A_STP, v->reg[limb], v->reg[limb + 1], base, offset, ADDR);
    } else if (limb >= limbs(v)) {
        a_pair(a, A_STP, A_ZR, A_ZR, base, offset, ADDR);
    } else {
        read_pair(c, id, limb, saved);
        a_pair(a, A_STP, T0, T1, base, offset, ADDR);
    }
}

/* Parallel copy into host stack slots. Preserve an entry value if an earlier
 * write will cover its slot before its last use. Native spills are private to
 * this invocation and can be reused by different blocks. */
static void flush(Compiler *c, unsigned height) {
    bool saved[MAX_VALUES] = {false};
    A64 *a = &c->a;
    for (unsigned i = 0; i < height; ++i) {
        unsigned id = c->stack[i];
        if (id == i && i < (unsigned)c->need) continue;
        if (i < (unsigned)c->need && c->values[i].backing == STACK_SLOT &&
            !c->values[i].in_regs && c->values[i].refs) {
            for (unsigned limb = 0; limb < 4; limb += 2) {
                read_pair(c, i, limb, false);
                a_pair(a, A_STP, T0, T1, A_SP, spill_offset(i) + (int)limb * 8, ADDR);
            }
            saved[i] = true;
        }
        int offset = ((int)i - c->need) * 32;
        for (unsigned limb = 0; limb < 4; limb += 2)
            write_pair(c, id, limb, STACK, offset + (int)limb * 8, saved[id]);
    }
    cursor_delta(a, (int)height - c->need);
}

static void fallback(Compiler *c, unsigned pc, unsigned gas_credit) {
    flush(c, c->height);
    if (gas_credit) add_imm(&c->a, GAS, GAS, gas_credit);
    exit_at(c, pc);
}

/* The caller's EVM registers and live volatile values survive the call.
 * Scratch holds three input words (top first) and a separate result word. */
static void call_helper(Compiler *c, unsigned op, unsigned arity) {
    A64 *a = &c->a;
    for (unsigned i = 0; i < arity; ++i) {
        unsigned id = c->stack[c->height - 1 - i];
        for (unsigned limb = 0; limb < 4; limb += 2)
            write_pair(c, id, limb, A_SP, CALL_ARGS + (int)i * 32 + (int)limb * 8, false);
    }
    uint32_t live = c->used & 0xffff;
    for (uint32_t bits = live; bits; bits &= bits - 1) {
        unsigned reg = (unsigned)__builtin_ctz(bits);
        a_load(a, A_STR, reg, A_SP, CALL_SAVE + reg * 8);
    }
    LOAD(a, T0, helper);
    a_mov(a, 0, FRAME);
    a_ri(a, A_ADD, 1, A_SP, CALL_ARGS);
    a_imm(a, 2, op);
    a_mov(a, 3, GAS);
    a_mov(a, 4, MSIZE);
    a_emit(a, 0xd63f0000 | (T0 << 5)); /* blr x16 */
    a_mov(a, T1, 0);
    for (uint32_t bits = live; bits; bits &= bits - 1) {
        unsigned reg = (unsigned)__builtin_ctz(bits);
        a_load(a, A_LDR, reg, A_SP, CALL_SAVE + reg * 8);
    }
}

static void helper_dynamic(Compiler *c, unsigned op, unsigned arity,
                           unsigned pc, unsigned gas_credit, bool updates_memory) {
    A64 *a = &c->a;
    call_helper(c, op, arity);
    /* On success x17 is the additional gas, bounded by the precharged gas. */
    a_ri(a, A_ADDS, A_ZR, T1, 1);
    uint32_t success = a_emit(a, A_BCOND | A_NE);
    fallback(c, pc, gas_credit);
    a_patch(a, success, a->count);
    a_rr(a, A_SUB, GAS, GAS, T1);
    if (updates_memory) LOAD(a, MSIZE, msize);
}

static void helper_op(Compiler *c, unsigned op, unsigned pc, unsigned gas_credit) {
    unsigned arity = op == OP_SLOAD ? 1 :
        (op == OP_CALLDATACOPY || op == OP_CODECOPY) ? 3 : 2;
    helper_dynamic(c, op, arity, pc, gas_credit,
                   op == OP_KECCAK256 || op == OP_CALLDATACOPY || op == OP_CODECOPY);
    for (unsigned i = 0; i < arity; ++i) unpin(c, pop(c));
    if (op == OP_SLOAD || op == OP_KECCAK256) {
        const Value *out = push_result(c, 256);
        a_pair(&c->a, A_LDP, out->reg[0], out->reg[1], A_SP, CALL_RESULT, ADDR);
        a_pair(&c->a, A_LDP, out->reg[2], out->reg[3], A_SP, CALL_RESULT + 16, ADDR);
    }
}

static unsigned max(unsigned a, unsigned b) { return a > b ? a : b; }
static unsigned min(unsigned a, unsigned b) { return a < b ? a : b; }

static unsigned nonzero(A64 *a, const Value *v, unsigned scratch) {
    unsigned n = limbs(v);
    if (!n) return A_ZR;
    if (n == 1) return v->reg[0];
    a_rr(a, A_ORR, scratch, v->reg[0], v->reg[1]);
    for (unsigned i = 2; i < n; ++i) a_rr(a, A_ORR, scratch, scratch, v->reg[i]);
    return scratch;
}

static unsigned predicate(A64 *a, unsigned op, const Value *x, const Value *y) {
    if (op == OP_ISZERO) {
        a_rr(a, A_SUBS, A_ZR, nonzero(a, x, T0), A_ZR);
        return A_EQ;
    }
    unsigned width = max(x->bits, y->bits);
    unsigned n = max(1, (width + 63) / 64);
    if (op == OP_EQ) {
        if (n == 1) {
            a_rr(a, A_SUBS, A_ZR, x->reg[0], y->reg[0]);
        } else {
            a_rr(a, A_EOR, T0, x->reg[0], y->reg[0]);
            for (unsigned i = 1; i < n; ++i) {
                a_rr(a, A_EOR, T1, x->reg[i], y->reg[i]);
                a_rr(a, A_ORR, T0, T0, T1);
            }
            compare_imm(a, T0, 0);
        }
        return A_EQ;
    }
    bool gt = op == OP_GT || op == OP_SGT;
    const Value *left = gt ? y : x, *right = gt ? x : y;
    for (unsigned i = 0; i < n; ++i)
        a_rr(a, i ? A_SBCS : A_SUBS, A_ZR, left->reg[i], right->reg[i]);
    bool signed_word = (op == OP_SLT || op == OP_SGT) && width == 256;
    return signed_word ? A_LT : A_LO;
}

static bool fold_binary(Compiler *c, unsigned op, const Value *x, const Value *y) {
    if (x->backing != CONSTANT || y->backing != CONSTANT) return false;
    uint64_t out[4], carry = 0;
    if (op >= OP_AND && op <= OP_XOR) {
        for (unsigned i = 0; i < 4; ++i) {
            uint64_t a = x->literal[i], b = y->literal[i];
            out[i] = op == OP_AND ? a & b : op == OP_OR ? a | b : a ^ b;
        }
    } else if (op == OP_ADD || op == OP_SUB) {
        for (unsigned i = 0; i < 4; ++i) {
            uint64_t a = x->literal[i], b = y->literal[i];
            if (op == OP_ADD) {
                uint64_t sum = a + b;
                out[i] = sum + carry;
                carry = sum < a || out[i] < sum;
            } else {
                uint64_t diff = a - b;
                out[i] = diff - carry;
                carry = a < b || diff < carry;
            }
        }
    } else {
        return false;
    }
    push_const(c, out);
    return true;
}

static void mul_limb(A64 *a, const Value *out, unsigned limb, const Value *v) {
    unsigned n = limbs(out);
    if (!n) return;
    a_rr(a, A_MUL, out->reg[0], limb, v->reg[0]);
    if (n == 1) return;
    if (n == 2 && limbs(v) <= 1) {
        a_rr(a, A_UMULH, out->reg[1], limb, v->reg[0]);
        return;
    }
    a_rr(a, A_UMULH, T0, limb, v->reg[0]);
    for (unsigned i = 1; i < n; ++i) {
        a_rr(a, A_MUL, T1, limb, v->reg[i]);
        a_rr(a, i + 1 == n ? A_ADD : A_ADDS, out->reg[i], T0, T1);
        if (i + 1 < n) {
            a_rr(a, A_UMULH, T0, limb, v->reg[i]);
            a_rr(a, A_ADC, T0, T0, A_ZR);
        }
    }
}

static void mul(A64 *a, const Value *out, const Value *x, const Value *y) {
    if (limbs(x) <= 1 || limbs(y) <= 1) {
        const Value *narrow = limbs(x) <= 1 ? x : y;
        const Value *other = narrow == x ? y : x;
        mul_limb(a, out, narrow->reg[0], other);
        return;
    }
    /* Stack values entering a block may still be narrow at runtime. Select
     * the cheaper multiply for either narrow operand. */
    a_rr(a, A_ORR, T0, x->reg[1], x->reg[2]);
    a_rr(a, A_ORR, T0, T0, x->reg[3]);
    a_rr(a, A_ORR, T1, y->reg[1], y->reg[2]);
    a_rr(a, A_ORR, T1, T1, y->reg[3]);
    a_rr(a, A_ORR, ADDR, T0, T1);
    uint32_t wide = a_emit(a, A_CBNZ | ADDR);
    a_rr(a, A_MUL, out->reg[0], x->reg[0], y->reg[0]);
    a_rr(a, A_UMULH, out->reg[1], x->reg[0], y->reg[0]);
    for (unsigned i = 2; i < limbs(out); ++i) a_mov(a, out->reg[i], A_ZR);
    uint32_t done = a_emit(a, A_B);
    a_patch(a, wide, a->count);
    uint32_t wide_x = a_emit(a, A_CBNZ | T0);
    mul_limb(a, out, x->reg[0], y);
    uint32_t done_x = a_emit(a, A_B);
    a_patch(a, wide_x, a->count);
    uint32_t wide_y = a_emit(a, A_CBNZ | T1);
    mul_limb(a, out, y->reg[0], x);
    uint32_t done_y = a_emit(a, A_B);
    a_patch(a, wide_y, a->count);

    unsigned n = limbs(out);
    for (unsigned k = 0; k < n; ++k) a_mov(a, out->reg[k], A_ZR);
    for (unsigned i = 0; i < limbs(x); ++i) {
        if (x->reg[i] == A_ZR) continue;
        for (unsigned j = 0; j < limbs(y) && i + j < n; ++j) {
            if (y->reg[j] == A_ZR) continue;
            unsigned k = i + j;
            a_rr(a, A_MUL, T0, x->reg[i], y->reg[j]);
            a_rr(a, k + 1 == n ? A_ADD : A_ADDS, out->reg[k], out->reg[k], T0);
            if (++k == n) continue;
            a_rr(a, A_UMULH, T1, x->reg[i], y->reg[j]);
            a_rr(a, k + 1 == n ? A_ADC : A_ADCS, out->reg[k], out->reg[k], T1);
            for (++k; k < n; ++k)
                a_rr(a, k + 1 == n ? A_ADC : A_ADCS, out->reg[k], out->reg[k], A_ZR);
        }
    }
    a_patch(a, done_x, a->count);
    a_patch(a, done_y, a->count);
    a_patch(a, done, a->count);
}

static void shift_fixed(A64 *a, const Value *v, const Value *out, unsigned op, unsigned n);

/* Returns the exponent of a constant power of two, or 256. */
static unsigned power_of_two(const Value *v) {
    if (v->backing != CONSTANT || !v->bits) return 256;
    unsigned k = v->bits - 1;
    for (unsigned i = 0; i < limbs(v); ++i) {
        uint64_t expected = i == k / 64 ? UINT64_C(1) << (k % 64) : 0;
        if (v->literal[i] != expected) return 256;
    }
    return k;
}

static void binary(Compiler *c, unsigned op) {
    unsigned ai = pop(c), bi = pop(c);
    const Value *x = &c->values[ai], *y = &c->values[bi];
    if (fold_binary(c, op, x, y)) {
        unpin(c, ai);
        unpin(c, bi);
        return;
    }
    in_regs(c, ai);
    in_regs(c, bi);
    A64 *a = &c->a;
    unsigned width = max(x->bits, y->bits);
    if (op == OP_ADD || op == OP_SUB) {
        unsigned bits = op == OP_SUB ? 256 : min(width + 1, 256);
        const Value *out = push_result(c, bits);
        unsigned n = limbs(out);
        for (unsigned i = 0; i < n; ++i) {
            uint32_t insn = op == OP_ADD
                ? (i == 0 ? (n == 1 ? A_ADD : A_ADDS) : (i + 1 == n ? A_ADC : A_ADCS))
                : (i == 0 ? A_SUBS : (i + 1 == n ? A_SBC : A_SBCS));
            a_rr(a, insn, out->reg[i], x->reg[i], y->reg[i]);
        }
    } else if (op == OP_MUL) {
        unsigned k = power_of_two(x);
        const Value *v = y;
        if (k == 256) {
            k = power_of_two(y);
            v = x;
        }
        if (k < 256)
            shift_fixed(a, v, push_result(c, min(v->bits + k, 256)), OP_SHL, k);
        else
            mul(a, push_result(c, min(x->bits + y->bits, 256)), x, y);
    } else if (op >= OP_AND && op <= OP_XOR) {
        const Value *out = push_result(c, op == OP_AND ? min(x->bits, y->bits) : width);
        uint32_t insn = op == OP_AND ? A_AND : op == OP_OR ? A_ORR : A_EOR;
        for (unsigned i = 0; i < limbs(out); ++i)
            a_rr(a, insn, out->reg[i], x->reg[i], y->reg[i]);
    } else {
        const Value *out = push_result(c, 1);
        a_cset(a, out->reg[0], predicate(a, op, x, y));
    }
    unpin(c, ai);
    unpin(c, bi);
}

static void unary(Compiler *c, unsigned op) {
    unsigned id = pop(c);
    const Value *v = in_regs(c, id);
    A64 *a = &c->a;
    if (op == OP_NOT) {
        const Value *out = push_result(c, 256);
        for (unsigned i = 0; i < 4; ++i) a_rr(a, A_ORN, out->reg[i], A_ZR, v->reg[i]);
    } else {
        const Value *out = push_result(c, 1);
        a_cset(a, out->reg[0], predicate(a, op, v, NULL));
    }
    unpin(c, id);
}

static unsigned reg_limb(const Value *v, int index, unsigned fill) {
    return index < 0 ? A_ZR : index >= 4 ? fill : v->reg[index];
}

static void shift_fixed(A64 *a, const Value *v, const Value *out, unsigned op, unsigned n) {
    bool left = op == OP_SHL;
    unsigned fill = A_ZR;
    if (op == OP_SAR) {
        a_shift(a, A_ASRV, TARGET, v->reg[3], 63);
        fill = TARGET;
    }
    if (n >= 256) {
        for (unsigned i = 0; i < limbs(out); ++i) a_mov(a, out->reg[i], fill);
        return;
    }
    unsigned whole = n / 64, part = n % 64;
    for (unsigned i = 0; i < limbs(out); ++i) {
        int limb = (int)i + (left ? -(int)whole : (int)whole);
        unsigned low = reg_limb(v, limb, fill);
        unsigned high = reg_limb(v, limb + (left ? -1 : 1), fill);
        unsigned d = out->reg[i];
        if (part && high != A_ZR)
            a_extract(a, d, left ? low : high, left ? high : low, left ? 64 - part : part);
        else
            a_shift(a, left ? A_LSLV : A_LSRV, d, low, part);
    }
}

/* Check that a word is the zero or sign extension of its lowest limb.
 * The slow edge runs before the stack or current opcode's gas is changed. */
static uint32_t guard_word64(A64 *a, const Value *v, bool sign) {
    if (v->bits <= (sign ? 63u : 64u)) return 0;
    if (sign) {
        a_shift(a, A_ASRV, ADDR, v->reg[0], 63);
        a_rr(a, A_EOR, T0, v->reg[1], ADDR);
        a_rr(a, A_EOR, T1, v->reg[2], ADDR);
        a_rr(a, A_ORR, T0, T0, T1);
        a_rr(a, A_EOR, T1, v->reg[3], ADDR);
        a_rr(a, A_ORR, T0, T0, T1);
    } else {
        a_rr(a, A_ORR, T0, v->reg[1], v->reg[2]);
        a_rr(a, A_ORR, T0, T0, v->reg[3]);
    }
    return a_emit(a, A_CBNZ | T0);
}

static void division(Compiler *c, unsigned op) {
    A64 *a = &c->a;
    bool sign = op == OP_SDIV || op == OP_SMOD;
    bool remainder = op == OP_MOD || op == OP_SMOD || op == OP_ADDMOD || op == OP_MULMOD;
    bool modular = op == OP_ADDMOD || op == OP_MULMOD;
    unsigned xi = c->stack[c->height - 1];
    unsigned yi = c->stack[c->height - 2];
    ++c->values[xi].pins;
    ++c->values[yi].pins;
    const Value *x = in_regs(c, xi);
    const Value *y = &c->values[yi];
    unsigned k = !sign && !modular ? power_of_two(y) : 256;
    if (k < 256) {
        unpin(c, pop(c));
        unpin(c, pop(c));
        unsigned bits = remainder ? min(x->bits, k) : x->bits > k ? x->bits - k : 0;
        const Value *out = push_result(c, bits);
        if (!remainder) {
            shift_fixed(a, x, out, OP_SHR, k);
        } else {
            for (unsigned i = 0; i < limbs(out); ++i) {
                if (k < (i + 1) * 64)
                    a_bits(a, false, out->reg[i], x->reg[i], 0, k % 64 - 1);
                else
                    a_mov(a, out->reg[i], x->reg[i]);
            }
        }
    } else {
        in_regs(c, yi);
        unsigned zi = modular ? c->stack[c->height - 3] : yi;
        ++c->values[zi].pins;
        const Value *z = in_regs(c, zi);
        unsigned bits = sign ? 256 : remainder ? max(64, z->bits) : max(64, x->bits);
        unsigned result_id = new_value(c, DIRTY, bits);
        const Value *out = in_regs(c, result_id);
        uint32_t wide_x = guard_word64(a, x, sign);
        uint32_t wide_y = guard_word64(a, y, sign);
        uint32_t wide_z = modular ? guard_word64(a, z, false) : 0;
        uint32_t overflow = 0;
        unsigned numerator = x->reg[0];
        if (op == OP_ADDMOD) {
            a_rr(a, A_ADDS, TARGET, x->reg[0], y->reg[0]);
            overflow = a_emit(a, A_BCOND | A_HS);
            numerator = TARGET;
        } else if (op == OP_MULMOD) {
            a_rr(a, A_UMULH, T0, x->reg[0], y->reg[0]);
            overflow = a_emit(a, A_CBNZ | T0);
            a_rr(a, A_MUL, TARGET, x->reg[0], y->reg[0]);
            numerator = TARGET;
        }
        unsigned result = out->reg[0], denom = z->reg[0];
        a_rr(a, sign ? A_SDIV : A_UDIV, result, numerator, denom);
        if (remainder) {
            a_msub(a, result, result, denom, numerator);
            a_rr(a, A_SUBS, A_ZR, denom, A_ZR);
            a_csel(a, result, A_ZR, result, A_EQ);
        }
        if (sign) {
            a_shift(a, A_ASRV, out->reg[1], result, 63);
            if (!remainder) {
                /* INT64_MIN / -1 is +2^63 at EVM width. */
                a_rr(a, A_EOR, T0, x->reg[0], denom);
                a_rr(a, A_AND, out->reg[1], out->reg[1], T0);
                a_shift(a, A_ASRV, out->reg[1], out->reg[1], 63);
            }
            a_mov(a, out->reg[2], out->reg[1]);
            a_mov(a, out->reg[3], out->reg[1]);
        } else {
            for (unsigned i = 1; i < limbs(out); ++i) a_mov(a, out->reg[i], A_ZR);
        }
        if (wide_x || wide_y || wide_z || overflow) {
            uint32_t done = a_emit(a, A_B);
            if (wide_x) a_patch(a, wide_x, a->count);
            if (wide_y) a_patch(a, wide_y, a->count);
            if (wide_z) a_patch(a, wide_z, a->count);
            if (overflow) a_patch(a, overflow, a->count);
            call_helper(c, op, modular ? 3 : 2);
            for (unsigned i = 0; i < limbs(out); ++i)
                a_load(a, A_LDR, out->reg[i], A_SP, CALL_RESULT + 8 * i);
            a_patch(a, done, a->count);
        }
        unpin(c, pop(c));
        unpin(c, pop(c));
        if (modular) unpin(c, pop(c));
        push(c, result_id);
        unpin(c, result_id);
        unpin(c, zi);
    }
    unpin(c, xi);
    unpin(c, yi);
}

static void shift_variable(Compiler *c, const Value *index, const Value *v,
                           const Value *out, unsigned op) {
    A64 *a = &c->a;
    bool left = op == OP_SHL;
    unsigned fill = A_ZR, count = index->reg[0];
    if (op == OP_SAR) {
        a_shift(a, A_ASRV, TARGET, v->reg[3], 63);
        fill = TARGET;
    }
    uint32_t wide = 0;
    if (index->bits > 64) {
        a_rr(a, A_ORR, T0, index->reg[1], index->reg[2]);
        a_rr(a, A_ORR, T0, T0, index->reg[3]);
        wide = a_emit(a, A_CBNZ | T0);
    }
    a_shift(a, A_LSRV, ADDR, count, 6);
    a_rr(a, A_ORN, T1, A_ZR, count);
    unsigned cases = index->bits <= 6 ? 1 : index->bits == 7 ? 2 : 4;
    uint32_t finish[4];
    for (unsigned whole = 0; whole < cases; ++whole) {
        uint32_t next = 0;
        if (index->bits > 6) {
            compare_imm(a, ADDR, whole);
            next = a_emit(a, A_BCOND | A_NE);
        }
        for (unsigned i = 0; i < limbs(out); ++i) {
            int limb = (int)i + (left ? -(int)whole : (int)whole);
            unsigned low = reg_limb(v, limb, fill);
            unsigned high = reg_limb(v, limb + (left ? -1 : 1), fill);
            unsigned d = out->reg[i];
            a_rr(a, left ? A_LSLV : A_LSRV, d, low, count);
            if (high != A_ZR) {
                /* Split the complementary shift into 1 and (63 - count).
                 * ARM masks variable shifts to six bits. This gives zero
                 * for the cross-limb term at a multiple of 64. */
                a_shift(a, left ? A_LSRV : A_LSLV, T0, high, 1);
                a_rr(a, left ? A_LSRV : A_LSLV, T0, T0, T1);
                a_rr(a, A_ORR, d, d, T0);
            }
        }
        finish[whole] = a_emit(a, A_B);
        if (next) a_patch(a, next, a->count);
    }
    if (wide) a_patch(a, wide, a->count);
    if (index->bits > 8)
        for (unsigned i = 0; i < limbs(out); ++i) a_mov(a, out->reg[i], fill);
    for (unsigned i = 0; i < cases; ++i) a_patch(a, finish[i], a->count);
}

static void signextend(A64 *a, const Value *v, const Value *out, unsigned index,
                       unsigned variable_count) {
    for (unsigned i = 0; i < 4; ++i) {
        if (i < index / 8) {
            a_mov(a, out->reg[i], v->reg[i]);
        } else if (i == index / 8) {
            if (variable_count == A_ZR) {
                a_bits(a, true, out->reg[i], v->reg[i], 0, (index % 8) * 8 + 7);
            } else {
                a_rr(a, A_LSLV, T0, v->reg[i], variable_count);
                a_rr(a, A_ASRV, out->reg[i], T0, variable_count);
            }
        } else {
            a_shift(a, A_ASRV, out->reg[i], out->reg[index / 8], 63);
        }
    }
}

static void shift_op(Compiler *c, unsigned op) {
    unsigned ai = pop(c), bi = pop(c);
    const Value *index = in_regs(c, ai), *v = in_regs(c, bi);
    A64 *a = &c->a;
    bool fixed = index->backing == CONSTANT;
    uint64_t limit = op == OP_BYTE || op == OP_SIGNEXTEND ? 32 : 256;
    unsigned n = index->bits > 64 || index->literal[0] >= limit
                     ? (unsigned)limit : (unsigned)index->literal[0];
    if (op == OP_BYTE && fixed) {
        if (n >= 32) {
            push_small(c, 0);
        } else {
            unsigned lo = ((31 - n) % 8) * 8;
            a_bits(a, false, push_result(c, 8)->reg[0], v->reg[(31 - n) / 8], lo, lo + 7);
        }
    } else if (op == OP_BYTE) {
        const Value *out = push_result(c, 8);
        uint32_t invalid_high = 0;
        if (index->bits > 64) {
            a_rr(a, A_ORR, T0, index->reg[1], index->reg[2]);
            a_rr(a, A_ORR, T0, T0, index->reg[3]);
            invalid_high = a_emit(a, A_CBNZ | T0);
        }
        compare_imm(a, index->reg[0], 32);
        uint32_t invalid_low = a_emit(a, A_BCOND | A_HS);
        a_imm(a, T1, 31);
        a_rr(a, A_EOR, T0, index->reg[0], T1);
        a_shift(a, A_LSLV, T1, T0, 3);
        compare_imm(a, T0, 8);
        a_csel(a, out->reg[0], v->reg[0], v->reg[1], A_LO);
        compare_imm(a, T0, 16);
        a_csel(a, TARGET, out->reg[0], v->reg[2], A_LO);
        compare_imm(a, T0, 24);
        a_csel(a, out->reg[0], TARGET, v->reg[3], A_LO);
        a_rr(a, A_LSRV, out->reg[0], out->reg[0], T1);
        a_bits(a, false, out->reg[0], out->reg[0], 0, 7);
        uint32_t done = a_emit(a, A_B);
        if (invalid_high) a_patch(a, invalid_high, a->count);
        a_patch(a, invalid_low, a->count);
        a_mov(a, out->reg[0], A_ZR);
        a_patch(a, done, a->count);
    } else if (op == OP_SIGNEXTEND && fixed) {
        if (n >= 31) push(c, bi);
        else signextend(a, v, push_result(c, 256), n, A_ZR);
    } else if (op == OP_SIGNEXTEND) {
        const Value *out = push_result(c, 256);
        uint32_t wide = 0;
        if (index->bits > 64) {
            a_rr(a, A_ORR, T0, index->reg[1], index->reg[2]);
            a_rr(a, A_ORR, T0, T0, index->reg[3]);
            wide = a_emit(a, A_CBNZ | T0);
        }
        a_shift(a, A_LSRV, ADDR, index->reg[0], 3);
        a_rr(a, A_ORN, T1, A_ZR, index->reg[0]);
        a_shift(a, A_LSLV, T1, T1, 3);
        uint32_t finish[4];
        for (unsigned i = 0; i < 4; ++i) {
            compare_imm(a, ADDR, i);
            uint32_t next = a_emit(a, A_BCOND | A_NE);
            signextend(a, v, out, i * 8, T1);
            finish[i] = a_emit(a, A_B);
            a_patch(a, next, a->count);
        }
        if (wide) a_patch(a, wide, a->count);
        for (unsigned i = 0; i < 4; ++i) a_mov(a, out->reg[i], v->reg[i]);
        for (unsigned i = 0; i < 4; ++i) a_patch(a, finish[i], a->count);
    } else {
        if (op == OP_SAR && v->bits < 256) op = OP_SHR;
        unsigned bits = v->bits;
        if (op == OP_SHL) bits = fixed ? (n >= 256 ? 0 : min(bits + n, 256)) : 256;
        else if (op == OP_SAR) bits = 256;
        else if (fixed) bits = n >= bits ? 0 : bits - n;
        const Value *out = push_result(c, bits);
        if (fixed) shift_fixed(a, v, out, op, n);
        else shift_variable(c, index, v, out, op);
    }
    unpin(c, ai);
    unpin(c, bi);
}

static int env_index(unsigned op) {
    switch (op) {
    case OP_ADDRESS: return 0;
    case OP_CALLER: return 1;
    case OP_CALLVALUE: return 2;
    case OP_ORIGIN: return 3;
    case OP_GASPRICE: return 4;
    case OP_COINBASE: return 5;
    case OP_TIMESTAMP: return 6;
    case OP_NUMBER: return 7;
    case OP_PREVRANDAO: return 8;
    case OP_GASLIMIT: return 9;
    case OP_CHAINID: return 10;
    case OP_BASEFEE: return 11;
    case OP_BLOBBASEFEE: return 12;
    default: return -1;
    }
}

static void env_word(Compiler *c, unsigned index) {
    const Value *out = push_result(c, 256);
    LOAD(&c->a, T0, env);
    a_pair(&c->a, A_LDP, out->reg[0], out->reg[1], T0, (int)index * 32, ADDR);
    a_pair(&c->a, A_LDP, out->reg[2], out->reg[3], T0, (int)index * 32 + 16, ADDR);
}

static bool memory_op(unsigned op) {
    return op == OP_MLOAD || op == OP_MSTORE || op == OP_MSTORE8 || op == OP_CALLDATALOAD;
}

/* A single new memory word is common for sequential MSTORE. The old size
 * is word-aligned and x16 holds the first out-of-bounds end offset. */
static uint32_t grow_one_word(A64 *a, bool fixed, bool full_store) {
    a_rr(a, A_SUB, T1, T0, MSIZE);
    compare_imm(a, T1, 32);
    uint32_t gap = a_emit(a, A_BCOND | A_HI);
    uint32_t too_large = 0;
    if (!fixed) {
        a_shift(a, A_LSRV, T1, T0, 32);
        too_large = a_emit(a, A_CBNZ | T1);
    }
    a_ri(a, A_ADD, T0, MSIZE, 32);
    LOAD(a, T1, memory_len);
    a_rr(a, A_SUBS, A_ZR, T0, T1);
    uint32_t capacity = a_emit(a, A_BCOND | A_HI);
    /* (w + 1)^2 - w^2 = 2w + 1. Keep w^2 modulo 512 to
     * compute the change in the rounded quadratic memory charge. */
    a_shift(a, A_LSRV, T1, MSIZE, 5);
    a_rr(a, A_MUL, ADDR, T1, T1);
    a_bits(a, false, ADDR, ADDR, 0, 8);
    a_emit(a, A_ADD | (T1 << 16) | (1 << 10) | (ADDR << 5) | ADDR);
    a_ri(a, A_ADD, ADDR, ADDR, 1);
    a_shift(a, A_LSRV, ADDR, ADDR, 9);
    a_ri(a, A_ADD, ADDR, ADDR, 3);
    a_rr(a, A_SUBS, A_ZR, GAS, ADDR);
    uint32_t balance = a_emit(a, A_BCOND | A_LO);
    a_rr(a, A_SUB, GAS, GAS, ADDR);
    if (!full_store) {
        a_rr(a, A_ADD, TARGET, MEMORY, MSIZE);
        a_pair(a, A_STP, A_ZR, A_ZR, TARGET, 0, ADDR);
        a_pair(a, A_STP, A_ZR, A_ZR, TARGET, 16, ADDR);
    }
    a_mov(a, MSIZE, T0);
    uint32_t done = a_emit(a, A_B);
    a_patch(a, gap, a->count);
    if (too_large) a_patch(a, too_large, a->count);
    a_patch(a, capacity, a->count);
    a_patch(a, balance, a->count);
    return done;
}

static void memory(Compiler *c, unsigned op, unsigned pc, unsigned remaining) {
    A64 *a = &c->a;
    unsigned id = c->stack[c->height - 1];
    Value *offset = &c->values[id];
    ++offset->pins;
    bool calldata = op == OP_CALLDATALOAD, byte_store = op == OP_MSTORE8;
    unsigned access_size = byte_store ? 1 : 32;
    unsigned size_reg = calldata ? INPUT_LEN : MSIZE;
    unsigned base = calldata ? INPUT : MEMORY;
    unsigned displacement = 0;
    uint32_t wide = 0, wrap = 0, too_far = 0, fits;
    bool fixed = offset->backing == CONSTANT && offset->literal[0] <= 4095 && offset->bits <= 12;
    if (fixed) {
        displacement = (unsigned)offset->literal[0];
        compare_imm(a, size_reg, displacement + access_size);
        fits = a_emit(a, A_BCOND | A_HS);
    } else {
        in_regs(c, id);
        if (offset->bits > 64) {
            a_rr(a, A_ORR, T0, offset->reg[1], offset->reg[2]);
            a_rr(a, A_ORR, T0, T0, offset->reg[3]);
            wide = a_emit(a, A_CBNZ | T0);
        }
        if (offset->reg[0] == A_ZR) {
            a_imm(a, T0, access_size);
        } else if (byte_store) {
            /* MSTORE8 always goes through memExpand in the interpreter. */
            a_shift(a, A_LSRV, T0, offset->reg[0], 32);
            too_far = a_emit(a, A_CBNZ | T0);
            a_ri(a, A_ADD, T0, offset->reg[0], 1);
        } else {
            a_ri(a, A_ADDS, T0, offset->reg[0], 32);
            wrap = a_emit(a, A_BCOND | A_HS);
        }
        a_rr(a, A_SUBS, A_ZR, T0, size_reg);
        fits = a_emit(a, A_BCOND | A_LS);
    }
    uint32_t grown = 0;
    if (!calldata) {
        if (fixed) a_imm(a, T0, displacement + access_size);
        grown = grow_one_word(a, fixed, op == OP_MSTORE && fixed && displacement % 32 == 0);
    }
    if (wide) a_patch(a, wide, a->count);
    if (wrap) a_patch(a, wrap, a->count);
    if (too_far) a_patch(a, too_far, a->count);
    if (calldata) fallback(c, pc, remaining);
    else helper_dynamic(c, op, 1, pc, remaining, true);
    a_patch(a, fits, a->count);
    if (grown) a_patch(a, grown, a->count);

    if (!fixed) {
        a_rr(a, A_ADD, TARGET, base, offset->reg[0]);
        base = TARGET;
    } else if (!byte_store && (displacement > 480 || displacement % 8)) {
        add_imm(a, TARGET, base, displacement);
        base = TARGET;
        displacement = 0;
    }
    unpin(c, id);
    unpin(c, pop(c));
    if (byte_store) {
        unsigned val = pop(c);
        a_load(a, A_STRB, in_regs(c, val)->reg[0], base, displacement);
        unpin(c, val);
    } else if (op == OP_MSTORE) {
        unsigned val = pop(c);
        const Value *v = in_regs(c, val);
        for (unsigned i = 0; i < 4; i += 2) {
            unsigned first = v->reg[3 - i], second = v->reg[2 - i];
            if (first != A_ZR) a_rev(a, T0, first);
            if (second != A_ZR) a_rev(a, T1, second);
            a_pair(a, A_STP, first == A_ZR ? A_ZR : T0, second == A_ZR ? A_ZR : T1,
                   base, (int)(displacement + i * 8), ADDR);
        }
        unpin(c, val);
    } else {
        const Value *out = push_result(c, 256);
        a_pair(a, A_LDP, out->reg[3], out->reg[2], base, (int)displacement, ADDR);
        a_pair(a, A_LDP, out->reg[1], out->reg[0], base, (int)displacement + 16, ADDR);
        for (unsigned limb = 0; limb < 4; ++limb) a_rev(a, out->reg[limb], out->reg[limb]);
    }
}

static bool jumpdest(const CleverJitProgram *program, unsigned pc) {
    return pc < program->len && (program->bitmap[pc / 64] >> (pc % 64) & 1);
}

static void jump(Compiler *c, unsigned op, unsigned pc, unsigned available_gas) {
    A64 *a = &c->a;
    unsigned arity = op == OP_JUMPI ? 2 : 1;
    unsigned id = c->stack[c->height - 1];
    Value *dest = &c->values[id];
    unsigned next_height = c->height - arity;
    bool dynamic = dest->backing != CONSTANT;
    if (dynamic) {
        ++dest->pins;
        in_regs(c, id);
    }
    uint32_t not_taken = 0;
    if (op == OP_JUMPI) {
        unsigned ci = c->stack[c->height - 2];
        ++c->values[ci].pins;
        not_taken = a_emit(a, A_CBZ | nonzero(a, in_regs(c, ci), T0));
        unpin(c, ci);
    }

    uint32_t bad_high = 0, bad_range = 0, bad_dest = 0;
    if (!dynamic) {
        if (dest->bits <= 64 && dest->literal[0] < c->program->len &&
            jumpdest(c->program, (unsigned)dest->literal[0])) {
            flush(c, next_height);
            link_at(c, (unsigned)dest->literal[0]);
        } else {
            fallback(c, pc, available_gas);
        }
    } else {
        if (dest->bits > 64) {
            a_rr(a, A_ORR, T0, dest->reg[1], dest->reg[2]);
            a_rr(a, A_ORR, T0, T0, dest->reg[3]);
            bad_high = a_emit(a, A_CBNZ | T0);
        }
        compare_imm(a, dest->reg[0], c->program->len);
        bad_range = a_emit(a, A_BCOND | A_HS);
        LOAD(a, T1, jumps);
        /* ldr w1, [x17, xDest, lsl #2] */
        a_emit(a, 0xb8607800 | (dest->reg[0] << 16) | (T1 << 5) | TARGET);
        bad_dest = a_emit(a, A_CBZ | TARGET);
        unpin(c, id);
        flush(c, next_height);
        LOAD(a, ADDR, image);
        a_rr(a, A_ADD, TARGET, ADDR, TARGET);
        a_br(a, TARGET);
    }
    if (not_taken) {
        a_patch(a, not_taken, a->count);
        flush(c, next_height);
        link_at(c, pc + 1);
    }
    if (bad_range) {
        if (bad_high) a_patch(a, bad_high, a->count);
        a_patch(a, bad_range, a->count);
        a_patch(a, bad_dest, a->count);
        fallback(c, pc, available_gas);
    }
}

static bool supported(unsigned op) {
    return (op >= OP_ADD && op <= OP_MULMOD) || op == OP_SIGNEXTEND ||
           (op >= OP_LT && op <= OP_SAR) ||
           (op >= OP_PUSH0 && op <= OP_SWAP16) ||
           op == OP_POP || op == OP_CALLDATASIZE || op == OP_CODESIZE ||
           op == OP_CALLDATACOPY || op == OP_CODECOPY || op == OP_KECCAK256 ||
           op == OP_SLOAD || op == OP_SSTORE ||
           memory_op(op) ||
           (op >= OP_JUMP && op <= OP_JUMPDEST) || env_index(op) >= 0;
}

static unsigned immediate_size(unsigned op) {
    return op > OP_PUSH0 && op <= OP_PUSH32 ? op - OP_PUSH0 : 0;
}

static uint64_t op_info(const uint8_t *table, unsigned op) {
    uint64_t info;
    memcpy(&info, table + op * sizeof(info), sizeof(info));
    return info;
}

static unsigned analyze(CleverJitProgram *p, const uint8_t *table, Block *blocks) {
    unsigned pc = 0, count = 0;
    while (pc < p->len) {
        unsigned op = p->code[pc];
        if (!supported(op)) {
            ++pc;
            continue;
        }
        Block b = {.begin = pc};
        p->entries[pc] = 1;
        int delta = 0;
        for (unsigned n = 0; n < BLOCK_OPS && pc < p->len; ++n) {
            op = p->code[pc];
            if (!supported(op) || (n && op == OP_JUMPDEST)) break;
            uint64_t info = op_info(table, op);
            int pops = (int)((info >> 16) & 255), pushes = (int)((info >> 44) & 31);
            int need = pops - delta;
            if (need > 17) break;
            if (op == OP_JUMPDEST) p->bitmap[pc / 64] |= UINT64_C(1) << (pc % 64);
            if (need > b.need) b.need = need;
            delta += pushes - pops;
            if (delta > b.growth) b.growth = delta;
            b.gas += (unsigned)(info & 65535);
            pc += 1 + immediate_size(op);
            if (op == OP_JUMP || op == OP_JUMPI) break;
        }
        b.end = pc;
        blocks[count++] = b;
    }
    return count;
}

/* A comparison followed by PUSH target and JUMPI consumes its result
 * entirely inside this block. Branch on NZCV without materializing the
 * Boolean or the target. An invalid target keeps the normal slow edge. */
static bool fused_branch(Compiler *c, const Block *b, unsigned pc, unsigned op) {
    if (op < OP_LT || op > OP_ISZERO || pc + 2 >= b->end) return false;
    const uint8_t *code = c->program->code;
    unsigned next = pc + 1;
    unsigned invert = 0;
    while (next < b->end && code[next] == OP_ISZERO) {
        invert ^= 1;
        ++next;
    }
    if (next >= b->end) return false;
    unsigned push_op = code[next];
    if (push_op < OP_PUSH0 || push_op > OP_PUSH32) return false;
    unsigned n = immediate_size(push_op);
    if (next + n + 2 != b->end || code[b->end - 1] != OP_JUMPI) return false;
    unsigned target = 0;
    for (unsigned i = 0; i < n; ++i) {
        target = target * 256 + code[next + 1 + i];
        if (target >= c->program->len) return false;
    }
    if (!jumpdest(c->program, target)) return false;

    unsigned id = pop(c);
    unsigned other = op == OP_ISZERO ? id : pop(c);
    const Value *x = in_regs(c, id), *y = in_regs(c, other);
    unsigned condition = predicate(&c->a, op, x, y);
    unpin(c, id);
    if (op != OP_ISZERO) unpin(c, other);
    flush(c, c->height);
    uint32_t not_taken = a_emit(&c->a, A_BCOND | (condition ^ invert ^ 1));
    link_at(c, target);
    a_patch(&c->a, not_taken, c->a.count);
    link_at(c, b->end);
    return true;
}

static void emit_block(Compiler *c, const Block *b, const uint8_t *table) {
    A64 *a = &c->a;
    c->program->entries[b->begin] = a->count * 4;
    a_emit(a, A_BTI_J);
    c->height = 0;
    c->count = 0;
    c->need = b->need;
    c->used = 0;
    for (int i = 0; i < b->need; ++i) {
        unsigned id = new_value(c, STACK_SLOT, 256);
        c->values[id].slot = (i - b->need) * 32;
        push(c, id);
        unpin(c, id);
    }

    uint32_t bad_gas = 0;
    a_rr(a, A_SUB, T0, STACK, STACK_BASE);
    if (b->need) a_ri(a, A_SUB, T0, T0, (unsigned)b->need * 32);
    compare_imm(a, T0, (unsigned)(1024 - b->need - b->growth) * 32);
    uint32_t bad_stack = a_emit(a, A_BCOND | A_HI);
    if (b->gas) {
        if (a_small_imm(b->gas)) {
            a_ri(a, A_SUBS, GAS, GAS, b->gas);
        } else {
            a_imm(a, T1, b->gas);
            a_rr(a, A_SUBS, GAS, GAS, T1);
        }
        bad_gas = a_emit(a, A_BCOND | A_LO);
    }

    bool terminal = false;
    unsigned remaining = b->gas;
    for (unsigned pc = b->begin; pc < b->end;) {
        unsigned op = c->program->code[pc];
        unsigned cost = (unsigned)(op_info(table, op) & 65535);
        unsigned n = immediate_size(op);
        remaining -= cost;
        if (fused_branch(c, b, pc, op)) {
            terminal = true;
            break;
        }
        if (op >= OP_PUSH0 && op <= OP_PUSH32) {
            uint64_t literal[4] = {0};
            for (unsigned i = 0; i < n; ++i)
                literal[(n - 1 - i) / 8] |= (uint64_t)c->program->code[pc + 1 + i] << ((n - 1 - i) % 8 * 8);
            push_const(c, literal);
        } else if (op >= OP_DUP1 && op <= OP_DUP16) {
            push(c, c->stack[c->height - (op - OP_DUP1 + 1)]);
        } else if (op >= OP_SWAP1 && op <= OP_SWAP16) {
            unsigned top = c->height - 1, other = top - (op - OP_SWAP1 + 1);
            unsigned id = c->stack[top];
            c->stack[top] = c->stack[other];
            c->stack[other] = id;
        } else if (op == OP_POP) {
            unpin(c, pop(c));
        } else if (op == OP_JUMP || op == OP_JUMPI) {
            jump(c, op, pc, remaining + cost);
            terminal = true;
        } else if (op == OP_PC || op == OP_CODESIZE) {
            push_small(c, op == OP_PC ? pc : c->program->len);
        } else if (op == OP_MSIZE || op == OP_CALLDATASIZE || op == OP_GAS) {
            unsigned reg = push_result(c, 64)->reg[0];
            if (op == OP_GAS && remaining) add_imm(a, reg, GAS, remaining);
            else a_mov(a, reg, op == OP_GAS ? GAS : op == OP_MSIZE ? MSIZE : INPUT_LEN);
        } else if (memory_op(op)) {
            memory(c, op, pc, remaining + cost);
        } else if (op >= OP_DIV && op <= OP_MULMOD) {
            division(c, op);
        } else if (op == OP_KECCAK256 || op == OP_CALLDATACOPY || op == OP_CODECOPY ||
                   op == OP_SLOAD || op == OP_SSTORE) {
            helper_op(c, op, pc, remaining + cost);
        } else if (op == OP_SIGNEXTEND || (op >= OP_BYTE && op <= OP_SAR)) {
            shift_op(c, op);
        } else if (op == OP_NOT || op == OP_ISZERO) {
            unary(c, op);
        } else if (op != OP_JUMPDEST) {
            int env = env_index(op);
            if (env >= 0) env_word(c, (unsigned)env);
            else binary(c, op);
        }
        pc += 1 + n;
    }
    if (!terminal) {
        flush(c, c->height);
        link_at(c, b->end);
    }
    if (bad_gas) {
        a_patch(a, bad_gas, a->count);
        add_imm(a, GAS, GAS, b->gas);
    }
    a_patch(a, bad_stack, a->count);
    exit_at(c, b->begin);
}

static _Thread_local Cache *thread_cache;
static pthread_once_t initialize = PTHREAD_ONCE_INIT;
static pthread_key_t cache_key;
static bool cache_ready;
static bool print_stats;
static unsigned threshold = 2;
/* Admission may use a fingerprint. Execution still checks the complete
 * padded bytecode and canonical jump bitmap before using a cached image. */
static _Atomic uint64_t probation[CACHE_SETS];

#ifdef CLEVER_JIT_PROFILE
static _Thread_local uint64_t interpreted[256][2];
static _Thread_local uint64_t helpers[256][3][3];

static unsigned profile_width(const uint8_t *bytes, bool sign) {
    uint64_t word[4];
    memcpy(word, bytes, sizeof word);
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t extension = sign ? 0 - (word[i] >> 63) : 0;
        if (word[i + 1] == extension && word[2] == extension && word[3] == extension)
            return i;
    }
    return 2;
}

static void print_profile(void) {
    for (unsigned op = 0; op < 256; ++op) {
        if (interpreted[op][0] || interpreted[op][1])
            fprintf(stderr, "interpreted %02x narrow=%llu other=%llu\n", op,
                    (unsigned long long)interpreted[op][1],
                    (unsigned long long)interpreted[op][0]);
        for (unsigned x = 0; x < 3; ++x)
            for (unsigned y = 0; y < 3; ++y)
                if (helpers[op][x][y])
                    fprintf(stderr, "helper %02x x=%u y=%u calls=%llu\n", op,
                            (x + 1) * 64, (y + 1) * 64,
                            (unsigned long long)helpers[op][x][y]);
    }
}

void clever_jit_profile(unsigned op, uint64_t sp, const uint8_t *stack) {
    unsigned n = op >= 0x08 && op <= 0x09 ? 3 : op >= 0x04 && op <= 0x07 ? 2 : 0;
    bool narrow = n && sp >= n && sp <= 1024;
    for (unsigned i = 0; narrow && i < n; ++i) {
        uint64_t high[3];
        memcpy(high, stack + (sp - 1 - i) * 32 + 8, sizeof high);
        narrow = (high[0] | high[1] | high[2]) == 0;
    }
    ++interpreted[op][narrow];
}

void clever_jit_profile_helper(unsigned op, const uint8_t *args) {
    unsigned x = 0, y = 0;
    if (op >= OP_DIV && op <= OP_SMOD) {
        bool sign = op == OP_SDIV || op == OP_SMOD;
        x = profile_width(args, sign);
        y = profile_width(args + 32, sign);
    }
    ++helpers[op][x][y];
}
#endif

static void destroy_program(CleverJitProgram *p) {
    if (p->image) munmap(p->image, p->image_size);
    free(p->entries);
    free(p->jumps);
    free(p->bitmap);
    free(p->code);
    *p = (CleverJitProgram){0};
}

static void destroy_cache(void *value) {
    Cache *cache = value;
    thread_cache = NULL;
    for (unsigned set = 0; set < CACHE_SETS; ++set)
        for (unsigned way = 0; way < CACHE_WAYS; ++way)
            destroy_program(&cache->slots[set][way]);
    free(cache);
}

static unsigned visit_threshold(void) {
    const char *setting = getenv("CLEVER_JIT_THRESHOLD");
    if (setting && *setting) {
        char *end;
        unsigned long value = strtoul(setting, &end, 10);
        if (!*end && value <= 1000000) return (unsigned)value;
    }
    return 2;
}

static void init_cache(void) {
#ifdef CLEVER_JIT_PROFILE
    atexit(print_profile);
#endif
    threshold = visit_threshold();
    const char *stats = getenv("CLEVER_JIT_STATS");
    print_stats = stats && !strcmp(stats, "1");
    cache_ready = threshold && pthread_jit_write_protect_supported_np() &&
                  pthread_key_create(&cache_key, destroy_cache) == 0;
}

static uint64_t time_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
}

static bool compile(CleverJitProgram *p, const uint8_t *table) {
    uint64_t start = print_stats ? time_ns() : 0;
    unsigned bitmap_words = (p->len + 63) / 64;
    p->entries = calloc(p->len, sizeof(*p->entries));
    p->jumps = calloc(p->len, sizeof(*p->jumps));
    p->bitmap = calloc(bitmap_words, sizeof(*p->bitmap));
    Block *blocks = malloc(p->len * sizeof(*blocks));
    Patch *patches = malloc(2 * p->len * sizeof(*patches));
    if (!p->entries || !p->jumps || !p->bitmap || !blocks || !patches) {
        free(blocks);
        free(patches);
        return false;
    }
    unsigned count = analyze(p, table, blocks);
    bool ok = false;
    uint32_t bytes = 0;
    if (count) {
        p->image_size = p->len * 512u + 4096;
        void *map = mmap(NULL, p->image_size, PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        if (map != MAP_FAILED) {
            p->image = map;
            Compiler c = {
                .a = {.words = map, .capacity = (uint32_t)(p->image_size / 4)},
                .program = p, .patches = patches
            };
            pthread_jit_write_protect_np(0);
            emit_abi(&c);
            for (unsigned i = 0; i < count && !c.a.failed; ++i)
                emit_block(&c, &blocks[i], table);
            for (unsigned i = 0; i < c.npatches; ++i)
                a_patch(&c.a, patches[i].at, p->entries[patches[i].pc] / 4);
            pthread_jit_write_protect_np(1);
            bytes = c.a.count * 4;
            if (!c.a.failed) {
                sys_icache_invalidate(map, bytes);
                for (unsigned i = 0; i < count; ++i) {
                    unsigned pc = blocks[i].begin;
                    if (jumpdest(p, pc)) p->jumps[pc] = p->entries[pc];
                }
                ok = true;
            } else {
                munmap(p->image, p->image_size);
                p->image = NULL;
            }
        }
    }
    free(blocks);
    free(patches);
    if (ok && print_stats) {
        uint64_t ns = time_ns() - start;
        uint64_t fingerprint = UINT64_C(14695981039346656037);
        for (unsigned i = 0; i < p->len; ++i)
            fingerprint = (fingerprint ^ p->code[i]) * UINT64_C(1099511628211);
        fprintf(stderr, "clever-jit code=%016llx bytes=%u blocks=%u native=%u compile_ns=%llu\n",
                (unsigned long long)fingerprint, p->len, count, bytes, (unsigned long long)ns);
    }
    return ok;
}

static uint64_t cache_hash(const uint8_t *code, unsigned len) {
    uint64_t first, middle, last;
    /* All three loads are inside the padded code slice, even for short code. */
    memcpy(&first, code, 8);
    memcpy(&middle, code + len / 2, 8);
    memcpy(&last, code + (len > 8 ? len - 8 : 0), 8);
    uint64_t hash = (first ^ len) * UINT64_C(0x9e3779b185ebca87);
    hash = (hash ^ middle) * UINT64_C(0xc2b2ae3d27d4eb4f);
    hash = (hash ^ last) * UINT64_C(0x165667b19e3779f9);
    return hash ^ (hash >> 32);
}

static bool matches(const CleverJitProgram *p, const uint8_t *code, unsigned len) {
    return p && p->len == len && p->code && memcmp(p->code, code, len + 33) == 0;
}

const CleverJitProgram *clever_jit_prepare(const uint8_t *code, uint64_t padded_len,
                                          const uint8_t *jd, uint64_t jd_len,
                                          const uint8_t *optable) {
    if (padded_len <= 33 || padded_len > MAX_CODE + 33) return NULL;
    unsigned len = (unsigned)padded_len - 33;
    unsigned words = (len + 63) / 64;
    if (jd_len < words) return NULL;
    Cache *cache = thread_cache;
    bool admitted = false;
    if (!cache) {
        unsigned admission = visit_threshold();
        if (!admission) return NULL;
        if (admission == 2) {
            uint64_t hash = cache_hash(code, len);
            uint64_t candidate = hash | 1;
            if (atomic_exchange_explicit(&probation[hash & (CACHE_SETS - 1)], candidate,
                                         memory_order_relaxed) != candidate)
                return NULL;
            admitted = true;
        }
        pthread_once(&initialize, init_cache);
        if (!cache_ready) return NULL;
        cache = calloc(1, sizeof(*cache));
        if (!cache) return NULL;
        if (pthread_setspecific(cache_key, cache)) {
            free(cache);
            return NULL;
        }
        thread_cache = cache;
    }
    CleverJitProgram *p = cache->last;
    if (!matches(p, code, len)) {
        uint64_t hash = cache_hash(code, len);
        CleverJitProgram *set = cache->slots[hash & (CACHE_SETS - 1)];
        CleverJitProgram *victim = &set[0];
        p = NULL;
        for (unsigned i = 0; i < CACHE_WAYS; ++i) {
            if (set[i].hash == hash && matches(&set[i], code, len)) {
                p = &set[i];
                break;
            }
            if (set[i].last_use < victim->last_use) victim = &set[i];
        }
        if (!p) {
            uint8_t *copy = malloc((size_t)padded_len);
            if (!copy) return NULL;
            memcpy(copy, code, (size_t)padded_len);
            destroy_program(victim);
            p = victim;
            p->hash = hash;
            p->len = len;
            p->code = copy;
            p->hits = admitted ? 1 : 0;
        }
        cache->last = p;
    }
    p->last_use = ++cache->tick;
    if (p->hits < threshold && ++p->hits == threshold && !compile(p, optable)) {
        free(p->entries);
        free(p->jumps);
        free(p->bitmap);
        p->entries = NULL;
        p->jumps = NULL;
        p->bitmap = NULL;
    }
    if (!p->image) return NULL;
    /* Direct and indirect branches use canonical destinations from analysis.
     * The public frame ABI may supply a different bitmap, so verify it. */
    if (memcmp(jd, p->bitmap, words * sizeof(*p->bitmap))) return NULL;
    return p;
}

void clever_jit_run(const CleverJitProgram *program, CleverJitFrame *frame) {
    if (frame->pc >= program->len) return;
    uint32_t offset = program->entries[frame->pc];
    if (!offset) return;
    frame->jumps = program->jumps;
    frame->image = program->image;
    NativeEntry entry = (NativeEntry)(void *)program->image;
#if defined(__arm64e__)
    entry = __builtin_ptrauth_sign_unauthenticated(entry, 0, 0);
#endif
    entry(frame, program->image + offset);
}
