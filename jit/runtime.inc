/* Included in the generated interpreter's C translation unit, after its
 * helper declarations. Values use the interpreter's little-endian limbs. */
static bool jit_fits64(const uint8_t *value) {
    return !(clv_ld64(value + 8) | clv_ld64(value + 16) | clv_ld64(value + 24));
}

typedef struct {
    uint8_t input[64];
    uint8_t digest[32];
    unsigned len;
} JitDigest;

/* Cache only complete 32- and 64-byte preimages. This is independent of
 * account state and safe to reuse across transactions and frames. */
static _Thread_local JitDigest jit_digests[256];

static void jit_hash(uint8_t *out, const uint8_t *mem, uint64_t size,
                     uint64_t off, uint64_t len) {
    if (len != 32 && len != 64) {
        jit_keccak256Of(out, mem, size, off, len);
        return;
    }
    const uint8_t *data = mem + off;
    uint64_t mix = clv_ld64(data) ^ clv_ld64(data + 8) ^ clv_ld64(data + 16) ^ clv_ld64(data + 24);
    if (len == 64)
        mix ^= clv_ld64(data + 32) ^ clv_ld64(data + 40) ^ clv_ld64(data + 48) ^ clv_ld64(data + 56);
    mix = (mix ^ (mix >> 32)) * UINT64_C(0x9e3779b185ebca87);
    JitDigest *entry = &jit_digests[mix >> 56];
    if (entry->len == len && __builtin_memcmp(data, entry->input, len) == 0) {
        __builtin_memcpy(out, entry->digest, 32);
        return;
    }
    jit_keccak256Of(out, mem, size, off, len);
    entry->len = (unsigned)len;
    __builtin_memcpy(entry->input, data, len);
    __builtin_memcpy(entry->digest, out, 32);
}

static void jit_journal(CleverJitFrame *f, uint64_t entry, uint64_t slot, uint64_t value) {
    uint8_t *record = f->journal + 8 + entry * 24;
    uint8_t *old = f->storage + slot * 8;
    clv_st64(record, 0); /* J_ST */
    clv_st64(record + 8, slot);
    clv_st64(record + 16, clv_ld64(old));
    clv_st64(old, value);
}

static uint64_t jit_storage(CleverJitFrame *f, uint8_t *key, uint8_t *value,
                            uint8_t *result, uint64_t gas, bool store) {
    if (store && (gas <= 2300 || clv_ld64(f->context + 13 * 8))) return UINT64_MAX;
    uint64_t slot = jit_tFind(f->storage, f->storage_len, clv_ld64(f->context + 11 * 8),
                              key, false);
    if (!slot || slot == UINT64_MAX) return UINT64_MAX;
    uint64_t flags = clv_ld64(f->storage + slot * 8);
    unsigned cold = !(flags & 2);
    struct clv_ret_u64_u64 cost = { cold ? 2100 : 100, 0 };
    if (store) cost = jit_sstoreCost(f->storage, f->storage_len, slot, value);
    if (gas < cost.r0) return UINT64_MAX;
    unsigned writes = cold + (store ? 4 : 0);
    if (writes) {
        if (!f->journal_len) return UINT64_MAX;
        uint64_t count = clv_ld64(f->journal), capacity = (f->journal_len - 1) / 3;
        if (count > capacity || capacity - count < writes) return UINT64_MAX;
        if (cold) jit_journal(f, count++, slot, flags | 2);
        if (store)
            for (unsigned i = 0; i < 4; ++i)
                jit_journal(f, count++, slot + 6 + i, clv_ld64(value + 8 * i));
        clv_st64(f->journal, count);
    }
    if (store) clv_st64(f->context + 4 * 8, clv_ld64(f->context + 4 * 8) + cost.r1);
    else __builtin_memcpy(result, f->storage + (slot + 6) * 8, 32);
    return cost.r0;
}

static uint64_t jit_memory(CleverJitFrame *f, uint8_t *args, unsigned op,
                           uint64_t gas, uint64_t msize) {
    uint8_t *off = args, *src = args + 32;
    bool copy = op == 0x37 || op == 0x39, hash = op == 0x20;
    uint8_t *len = args + (copy ? 64 : 32);
    uint64_t width[4] = { op == 0x53 ? 1 : 32 };
    if (!copy && !hash) len = (uint8_t *)width;
    if (!jit_fits64(len)) return UINT64_MAX;
    uint64_t n = clv_ld64(len);
    if (n > UINT32_MAX) return UINT64_MAX;
    uint64_t words = (n + 31) >> 5;
    uint64_t extra = words * (copy ? 3 : hash ? 6 : 0);
    if (gas < extra) return UINT64_MAX;
    if (n && (!jit_fits64(off) || clv_ld64(off) > UINT32_MAX)) return UINT64_MAX;
    uint64_t offset = n ? clv_ld64(off) : 0;
    uint64_t left = gas - extra;
    if (n && offset + n > msize) {
        struct clv_ret_u64_u64_u64 grown =
            jit_memExpand(f->memory, f->memory_len, msize, left, off, len);
        if (grown.r0) return UINT64_MAX;
        msize = grown.r2;
        left = grown.r1;
    }
    f->msize = msize;
    if (hash) {
        jit_hash(args + 96, f->memory, f->memory_len, offset, n);
    } else if (copy && n) {
        jit_copyPadded(f->memory, f->memory_len, offset,
                       op == 0x37 ? f->input : f->code,
                       op == 0x37 ? f->input_len : f->code_len, src, n);
    }
    return gas - left;
}

static bool jit_div128(uint8_t *out, const uint8_t *x, const uint8_t *y, bool sign) {
    uint64_t x1 = clv_ld64(x + 8), y1 = clv_ld64(y + 8);
    bool xn = sign && (x1 >> 63), yn = sign && (y1 >> 63);
    uint64_t xext = 0 - (uint64_t)xn, yext = 0 - (uint64_t)yn;
    if (clv_ld64(x + 16) != xext || clv_ld64(x + 24) != xext ||
        clv_ld64(y + 16) != yext || clv_ld64(y + 24) != yext)
        return false;
    __uint128_t a = ((__uint128_t)x1 << 64) | clv_ld64(x);
    __uint128_t b = ((__uint128_t)y1 << 64) | clv_ld64(y);
    if (xn) a = 0 - a;
    if (yn) b = 0 - b;
    if (b > UINT64_MAX) return false;
    uint64_t d = (uint64_t)b;
    __uint128_t quotient = 0;
    if (d) {
        if ((d & (d - 1)) == 0) quotient = a >> __builtin_ctzll(d);
        else quotient = a / d;
    }
    uint64_t extension = 0;
    if (xn != yn && quotient) {
        quotient = 0 - quotient;
        extension = UINT64_MAX;
    }
    clv_st64(out, (uint64_t)quotient);
    clv_st64(out + 8, (uint64_t)(quotient >> 64));
    clv_st64(out + 16, extension);
    clv_st64(out + 24, extension);
    return true;
}

static uint64_t jit_helper(CleverJitFrame *f, uint8_t *args, unsigned op,
                           uint64_t gas, uint64_t msize) {
#ifdef CLEVER_JIT_PROFILE
    clever_jit_profile_helper(op, args);
#endif
    uint8_t *x = args, *y = args + 32, *z = args + 64, *out = args + 96;
    switch (op) {
    case 0x04:
        if (!jit_div128(out, x, y, false)) jit_div256(out, x, y);
        return 0;
    case 0x05:
        if (!jit_div128(out, x, y, true)) jit_sdiv256(out, x, y);
        return 0;
    case 0x06: jit_mod256(out, x, y); return 0;
    case 0x07: jit_smod256(out, x, y); return 0;
    case 0x08: jit_addmod256(out, x, y, z); return 0;
    case 0x09: jit_mulmod256Cached(out, x, y, z, f->modulus_cache); return 0;
    case 0x54:
    case 0x55: return jit_storage(f, x, y, out, gas, op == 0x55);
    default: return jit_memory(f, args, op, gas, msize);
    }
}

static uintptr_t jit_helper_address(void) {
#if defined(__arm64e__)
    return (uintptr_t)__builtin_ptrauth_strip(&jit_helper, 0);
#else
    return (uintptr_t)&jit_helper;
#endif
}
