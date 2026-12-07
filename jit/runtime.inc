/* Included in the generated interpreter's C translation unit, after its
 * helper declarations. Values use the interpreter's little-endian limbs. */
/* The hash is maintained by the world code store when a code slot is reused. */
static inline const uint8_t *jit_code_identity(const uint8_t *ct, uint64_t ct_len, uint64_t id) {
    if (!id || ct_len < 8 || id > (ct_len - 8) / 8) return NULL;
    return ct + (id * 8 + 4) * 8;
}

static inline uint64_t jit_publish(const CleverJitFrame *f, uint8_t *res) {
    uint64_t status = f->halt - 1;
    clv_st64(res, status);
    clv_st64(res + 8, f->gas);
    clv_st64(res + 16, clv_ld64(f->context + 32));
    clv_st64(res + 24, clv_ld64(f->context + 40));
    clv_st64(res + 32, clv_ld64(f->context + 48));
    clv_st64(res + 40, clv_ld64(f->context + 56));
    clv_st64(res + 48, clv_ld64(f->context + 64));
    clv_st64(res + 56, f->pc);
    clv_st64(res + 64, f->sp);
    clv_st64(res + 72, f->msize);
    return status;
}

enum { JIT_HOT_SLOTS = 8192 };
static _Thread_local struct {
    uint64_t epoch;
    _Alignas(64) CleverJitHotSlot slots[JIT_HOT_SLOTS];
} jit_hot;

static void jit_start_storage(CleverJitFrame *f) {
    if (++jit_hot.epoch == 0) {
        __builtin_memset(jit_hot.slots, 0, sizeof jit_hot.slots);
        jit_hot.epoch = 1;
    }
    f->hot_slots = jit_hot.slots;
    f->hot_epoch = jit_hot.epoch;
    uint64_t cap = f->storage_len >= 24 ? clv_ld64(f->storage) : 0;
    if (cap && !(cap & (cap - 1)) && cap <= ((f->storage_len - 8) >> 4))
        f->storage_mask = cap - 1;
    f->journal_cap = f->journal_len > 0 ? (f->journal_len - 1) / 3 : 0;
}

/* A frame has one storage account. Epoch and full key authenticate the entry;
 * a cache collision can only discard the local journal shortcut. */
static inline void jit_hot_put(CleverJitHotSlot *hs, uint64_t epoch,
                               uint64_t k0, uint64_t k1, uint64_t k2, uint64_t k3,
                               uint8_t *entry, bool journaled) {
    if (!hs) return;
    hs->epoch = epoch;
    hs->entry = entry;
    hs->journaled = journaled;
    hs->key[0] = k0;
    hs->key[1] = k1;
    hs->key[2] = k2;
    hs->key[3] = k3;
}

/* A top-level call has an empty stack and memory, and borrows its code store's
 * validated native binding. Admission and compilation are still handled by evmResume. */
static const CleverJitProgram *jit_top_program(CleverJitFrame *f, uint64_t id,
        const uint8_t *ct, uint64_t ct_len, const uint8_t *ca, uint64_t ca_len,
        const uint8_t *ja, uint64_t ja_len) {
    const uint8_t *hash = jit_code_identity(ct, ct_len, id);
    if (!hash) return NULL;
    uint64_t offset = clv_ld64(hash - 32);
    uint64_t len = clv_ld64(hash - 24);
    uint64_t jump = clv_ld64(hash - 16);
    if (!len || len > MAX_CODE || offset > ca_len || ca_len - offset < len + 33 ||
        jump > ja_len || ja_len - jump < (len >> 6) + 1) return NULL;
    const CleverJitProgram *p = clever_jit_bound(ca + offset, (unsigned)len, ja + jump * 8, hash);
    if (!p || !p->entries[0]) return NULL;
    f->code = ca + offset;
    f->code_len = len;
    return p;
}

static uint64_t jit_top_result(const CleverJitFrame *f, uint8_t *res,
        uint8_t *rd, uint64_t rd_len, uint8_t *at, uint64_t at_len,
        uint8_t *tt, uint64_t tt_len, uint64_t mark) {
    uint64_t off = clv_ld64(f->context + 40);
    uint64_t len = clv_ld64(f->context + 48);
    if (len) {
        if (off > f->memory_len || len > f->memory_len - off || len > rd_len) return 65; /* ST_HOST_MEM */
        __builtin_memcpy(rd, f->memory + off, len);
    }
    uint64_t status = jit_publish(f, res);
    if (status == 2) { /* ST_REVERT */
        jit_jRevert(f->storage, f->storage_len, tt, tt_len, at, at_len,
                    f->journal, f->journal_len, mark);
        clv_st64(res + 16, 0); /* R_REFUND */
        clv_st64(res + 40, 0); /* R_LOGS */
        clv_st64(res + 48, 0); /* R_LOGBYTES */
    }
    clv_st64(res + 88, len); /* R_RDLEN */
    return status;
}

static inline void jit_top_continue(const CleverJitFrame *f, uint8_t *fs, uint8_t *res) {
    clv_st64(fs + 28 * 8, f->pc);    /* FR_PC */
    clv_st64(fs + 29 * 8, f->sp);    /* FR_SP */
    clv_st64(fs + 30 * 8, f->gas);   /* FR_GAS */
    clv_st64(fs + 31 * 8, f->msize); /* FR_MSIZE */
    clv_st64(res + 16, clv_ld64(f->context + 32));
    clv_st64(res + 40, clv_ld64(f->context + 56));
    clv_st64(res + 48, clv_ld64(f->context + 64));
}

static bool jit_fits64(const uint8_t *value) {
    return !(clv_ld64(value + 8) | clv_ld64(value + 16) | clv_ld64(value + 24));
}

static void jit_hash(uint8_t *out, const uint8_t *mem, uint64_t size,
                     uint64_t off, uint64_t len) {
    jit_keccak256Of(out, mem, size, off, len);
}

/* Cold fallback for single-block Keccak-256 with len != 32 and len != 64.
 * Writes raw big-endian digest bytes to `out`; JIT reverses into LE U256 limbs. */
static __attribute__((noinline)) void jit_keccak_short_other(const uint8_t *src, uint8_t *out, uint64_t len) {
    uint64_t s[25] = {0};
    if (len) __builtin_memcpy(s, src, len);
    ((uint8_t *)s)[len] ^= 0x01;
    ((uint8_t *)s)[135] ^= 0x80;
    jit_keccakP1600((uint8_t *)s);
    __builtin_memcpy(out, s, 32);
}

/* Direct single-block Keccak-256 fast path (len < 136, caller guarantees in-bounds).
 * Matches jit_keccak256_32/64(src, out) ABI so len==32/64 compile to zero-frame tail calls. */
static void jit_keccak_short(const uint8_t *src, uint8_t *out, uint64_t len) {
    if (len == 32) {
        jit_keccak256_32(src, out);
        return;
    }
    if (len == 64) {
        jit_keccak256_64(src, out);
        return;
    }
    jit_keccak_short_other(src, out, len);
}

static uintptr_t jit_keccak_fast_address(void) {
#if defined(__arm64e__)
    return (uintptr_t)__builtin_ptrauth_strip(&jit_keccak_short, 0);
#else
    return (uintptr_t)&jit_keccak_short;
#endif
}

static void jit_journal(CleverJitFrame *f, uint64_t entry, uint64_t slot, uint64_t value) {
    uint8_t *record = f->journal + 8 + entry * 24;
    uint8_t *old = f->storage + slot * 8;
    clv_st64(record, 0); /* J_ST */
    clv_st64(record + 8, slot);
    clv_st64(record + 16, clv_ld64(old));
    clv_st64(old, value);
}

static inline uint64_t jit_rotl64(uint64_t x, unsigned r) {
    return (x << r) | (x >> (64 - r));
}

/* Inline open-addressing probe matching src/vm/state.clvr:tFind (no insert, prevalidated mask). */
static inline uint64_t jit_tfind_fast(const uint8_t *st, uint64_t mask, uint64_t acct,
                                      uint64_t k0, uint64_t k1, uint64_t k2, uint64_t k3) {
    uint64_t x = (k0 ^ jit_rotl64(k2, 32) ^ (acct * UINT64_C(0x9E3779B97F4A7C15))) * UINT64_C(0xff51afd7ed558ccd);
    uint64_t y = (k1 ^ jit_rotl64(k3, 32)) * UINT64_C(0xc4ceb9fe1a85ec53);
    uint64_t h = x ^ jit_rotl64(y, 32);
    uint64_t i = (h ^ (h >> 32)) & mask;
    uint64_t cap = mask + 1;
    for (uint64_t probe = 0; probe < cap; ++probe) {
        uint64_t b = 8 + (i << 4);
        const uint8_t *e = st + (b << 3);
        uint64_t fl = clv_ld64(e);
        if (!(fl & 1)) return 0;
        if (clv_ld64(e + 8) == acct && clv_ld64(e + 16) == k0 && clv_ld64(e + 24) == k1 &&
            clv_ld64(e + 32) == k2 && clv_ld64(e + 40) == k3) {
            return b;
        }
        i = (i + 1) & mask;
    }
    return UINT64_MAX;
}

static uint64_t jit_storage(CleverJitFrame *f, uint8_t *key, uint8_t *value,
                            uint8_t *result, uint64_t gas, bool store) {
    if (store && (gas <= 2300 || clv_ld64(f->context + 13 * 8))) return UINT64_MAX;
    uint64_t acct = clv_ld64(f->context + 11 * 8);
    uint64_t k0 = clv_ld64(key), k1 = clv_ld64(key + 8), k2 = clv_ld64(key + 16), k3 = clv_ld64(key + 24);
    CleverJitHotSlot *hs = f->hot_slots ? &f->hot_slots[k0 & (JIT_HOT_SLOTS - 1)] : NULL;
    uint8_t *e;
    uint64_t slot;
    if (hs && hs->epoch == f->hot_epoch && hs->key[0] == k0 && hs->key[1] == k1 &&
        hs->key[2] == k2 && hs->key[3] == k3) {
        e = hs->entry;
        slot = ((uintptr_t)e - (uintptr_t)f->storage) >> 3;
    } else {
        if (f->storage_mask) {
            slot = jit_tfind_fast(f->storage, f->storage_mask, acct, k0, k1, k2, k3);
        } else {
            slot = jit_tFind(f->storage, f->storage_len, acct, key, false);
        }
        if (!slot || slot == UINT64_MAX) return UINT64_MAX;
        e = f->storage + (slot << 3);
    }
    bool journaled = hs && hs->epoch == f->hot_epoch && hs->entry == e && hs->journaled;
    uint64_t flags = clv_ld64(e);
    unsigned cold = !(flags & 2);
    if (!store) {
        uint64_t cost = cold ? 2100 : 100;
        if (gas < cost) return UINT64_MAX;
        if (cold) {
            if (!f->journal_len) return UINT64_MAX;
            uint64_t count = clv_ld64(f->journal);
            if (count >= f->journal_cap) return UINT64_MAX;
            jit_journal(f, count, slot, flags | 2);
            clv_st64(f->journal, count + 1);
        }
        jit_hot_put(hs, f->hot_epoch, k0, k1, k2, k3, e, journaled);
        __builtin_memcpy(result, e + 48, 32);
        return cost;
    }
    const uint8_t *cur = e + 48;
    const uint8_t *orig = e + 80;
    uint64_t c0 = clv_ld64(cur), c1 = clv_ld64(cur + 8), c2 = clv_ld64(cur + 16), c3 = clv_ld64(cur + 24);
    uint64_t o0 = clv_ld64(orig), o1 = clv_ld64(orig + 8), o2 = clv_ld64(orig + 16), o3 = clv_ld64(orig + 24);
    uint64_t n0 = clv_ld64(value), n1 = clv_ld64(value + 8), n2 = clv_ld64(value + 16), n3 = clv_ld64(value + 24);
    bool cEqN = ((c0 ^ n0) | (c1 ^ n1) | (c2 ^ n2) | (c3 ^ n3)) == 0;
    if (cEqN && !cold) {
        if (gas < 100) return UINT64_MAX;
        jit_hot_put(hs, f->hot_epoch, k0, k1, k2, k3, e, journaled);
        return 100;
    }
    uint64_t cost = cold ? 2100 : 0;
    int64_t refund = 0;
    if (cEqN) {
        cost += 100;
    } else {
        bool oEqC = ((o0 ^ c0) | (o1 ^ c1) | (o2 ^ c2) | (o3 ^ c3)) == 0;
        bool oZero = (o0 | o1 | o2 | o3) == 0;
        bool nZero = (n0 | n1 | n2 | n3) == 0;
        if (oEqC) {
            cost += oZero ? 20000 : 2900;
            if (!oZero && nZero) refund = 4800;
        } else {
            bool cZero = (c0 | c1 | c2 | c3) == 0;
            bool oEqN = ((o0 ^ n0) | (o1 ^ n1) | (o2 ^ n2) | (o3 ^ n3)) == 0;
            cost += 100;
            if (!oZero) {
                if (cZero) refund -= 4800;
                else if (nZero) refund += 4800;
            }
            if (oEqN) refund += oZero ? 19900 : 2800;
        }
    }
    if (gas < cost) return UINT64_MAX;
    if (cold || !journaled) {
        unsigned writes = cold + (cEqN ? 0 : 4);
        if (writes) {
            if (!f->journal_len) return UINT64_MAX;
            uint64_t count = clv_ld64(f->journal);
            if (count > f->journal_cap || f->journal_cap - count < writes) return UINT64_MAX;
            uint8_t *rec = f->journal + 8 + count * 24;
            if (cold) {
                clv_st64(rec, 0);
                clv_st64(rec + 8, slot);
                clv_st64(rec + 16, flags);
                clv_st64(e, flags | 2);
                rec += 24;
            }
            if (!cEqN) {
                clv_st64(rec, 0);      clv_st64(rec + 8, slot + 6); clv_st64(rec + 16, c0);
                clv_st64(rec + 24, 0); clv_st64(rec + 32, slot + 7); clv_st64(rec + 40, c1);
                clv_st64(rec + 48, 0); clv_st64(rec + 56, slot + 8); clv_st64(rec + 64, c2);
                clv_st64(rec + 72, 0); clv_st64(rec + 80, slot + 9); clv_st64(rec + 88, c3);
                journaled = true;
            }
            clv_st64(f->journal, count + writes);
        }
    }
    if (!cEqN) {
        clv_st64(e + 48, n0);
        clv_st64(e + 56, n1);
        clv_st64(e + 64, n2);
        clv_st64(e + 72, n3);
    }
    if (refund) clv_st64(f->context + 4 * 8, clv_ld64(f->context + 4 * 8) + (uint64_t)refund);
    jit_hot_put(hs, f->hot_epoch, k0, k1, k2, k3, e, journaled);
    return cost;
}

static uint64_t jit_log(CleverJitFrame *f, uint8_t *args, unsigned nt,
                        uint64_t gas, uint64_t msize) {
    if (clv_ld64(f->context + 13 * 8)) return UINT64_MAX; /* static call */
    uint8_t *off = args, *len = args + 32;
    if (!jit_fits64(len)) return UINT64_MAX;
    uint64_t dl = clv_ld64(len);
    if (dl > UINT32_MAX) return UINT64_MAX;
    if (dl && (!jit_fits64(off) || clv_ld64(off) > UINT32_MAX)) return UINT64_MAX;
    uint64_t offset = dl ? clv_ld64(off) : 0;
    uint64_t left = gas;
    if (dl && offset + dl > msize) {
        struct clv_ret_u64_u64_u64 grown =
            jit_memExpand(f->memory, f->memory_len, msize, left, off, len);
        if (grown.r0) return UINT64_MAX;
        msize = grown.r2;
        left = grown.r1;
    }
    uint64_t dg = dl * 8;
    if (left < dg) return UINT64_MAX;
    left -= dg;
    uint64_t nlogs = clv_ld64(f->context + 7 * 8);
    uint64_t lbytes = clv_ld64(f->context + 8 * 8);
    uint64_t lb = nlogs * 24;
    if (nlogs >= f->log_cap ||
        lbytes > f->ldata_len || f->ldata_len - lbytes < dl) {
        return UINT64_MAX;
    }
    uint8_t *le = f->logs + (lb << 3);
    clv_st64(le, clv_ld64(f->context + 11 * 8));
    clv_st64(le + 8, nt);
    clv_st64(le + 16, lbytes);
    clv_st64(le + 24, dl);
    for (unsigned t = 0; t < 4; ++t) {
        if (t < nt) {
            __builtin_memcpy(le + 32 + t * 32, args + (2 + t) * 32, 32);
        } else {
            __builtin_memset(le + 32 + t * 32, 0, 32);
        }
    }
    if (dl) __builtin_memcpy(f->ldata + lbytes, f->memory + offset, dl);
    clv_st64(f->context + 7 * 8, nlogs + 1);
    clv_st64(f->context + 8 * 8, lbytes + dl);
    f->msize = msize;
    return gas - left;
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
    if (copy && n == 32 && offset == msize && msize + 32 <= f->memory_len) {
        uint64_t w = msize >> 5;
        uint64_t grow = 3 + (((w * w & 511) + 2 * w + 1) >> 9); /* jitGrow1Gas */
        if (left >= grow) {
            const uint8_t *input = op == 0x37 ? f->input : f->code;
            uint64_t input_len = op == 0x37 ? f->input_len : f->code_len;
            uint64_t start = clv_ld64(src);
            // The copy writes the entire newly allocated word, including any
            // zero padding at EOF, so it can also initialize the word.
            if (!jit_fits64(src) || start >= input_len) {
                __builtin_memset(f->memory + offset, 0, 32);
            } else if (input_len - start >= 32) {
                __builtin_memcpy(f->memory + offset, input + start, 32);
            } else {
                jit_copyPadded(f->memory, f->memory_len, offset, input, input_len, src, 32);
            }
            f->msize = msize + 32;
            return extra + grow;
        }
    }
    if (n && offset + n > msize) {
        struct clv_ret_u64_u64_u64 grown =
            jit_memExpand(f->memory, f->memory_len, msize, left, off, len);
        if (grown.r0) return UINT64_MAX;
        msize = grown.r2;
        left = grown.r1;
    }
    f->msize = msize;
    if (hash) {
        jit_hash(args + 192, f->memory, f->memory_len, offset, n);
    } else if (copy && n) {
        jit_copyPadded(f->memory, f->memory_len, offset,
                       op == 0x37 ? f->input : f->code,
                       op == 0x37 ? f->input_len : f->code_len, src, n);
    }
    return gas - left;
}

static inline __uint128_t jit_udiv128_by_32(uint64_t hi, uint64_t lo, uint64_t d) {
    uint64_t w3 = hi >> 32;
    uint64_t q3 = w3 / d, r = w3 - q3 * d;
    uint64_t t2 = (r << 32) | (uint32_t)hi;
    uint64_t q2 = t2 / d; r = t2 - q2 * d;
    uint64_t t1 = (r << 32) | (lo >> 32);
    uint64_t q1 = t1 / d; r = t1 - q1 * d;
    uint64_t t0 = (r << 32) | (uint32_t)lo;
    uint64_t q0 = t0 / d;
    return ((__uint128_t)((q3 << 32) | q2) << 64) | ((q1 << 32) | q0);
}

/* Fast normalized Knuth 2-step 32-bit UDIV for 128-by-64 division (no ___udivti3). */
static inline uint64_t jit_udiv_2by1_norm(uint64_t u1, uint64_t u0, uint64_t d) {
    uint64_t d1 = d >> 32, d0 = (uint32_t)d;
    uint64_t qh = u1 / d1;
    uint64_t rh = u1 - qh * d1;
    while (qh >= (UINT64_C(1) << 32) || qh * d0 > ((rh << 32) | (u0 >> 32))) {
        --qh;
        rh += d1;
        if (rh >= (UINT64_C(1) << 32)) break;
    }
    uint64_t rem = ((u1 << 32) | (u0 >> 32)) - qh * d;
    uint64_t ql = rem / d1;
    uint64_t rl = rem - ql * d1;
    while (ql >= (UINT64_C(1) << 32) || ql * d0 > ((rl << 32) | (uint32_t)u0)) {
        --ql;
        rl += d1;
        if (rl >= (UINT64_C(1) << 32)) break;
    }
    return (qh << 32) | ql;
}

static inline __uint128_t jit_udiv128_by_64(uint64_t a1, uint64_t a0, uint64_t d) {
    uint64_t q1 = 0, r = a1;
    if (a1 >= d) {
        q1 = a1 / d;
        r = a1 - q1 * d;
    }
    unsigned s = (unsigned)__builtin_clzll(d);
    uint64_t dn = d << s;
    uint64_t rn = (r << s) | (s ? (a0 >> (64 - s)) : 0);
    uint64_t a0n = a0 << s;
    uint64_t q0 = jit_udiv_2by1_norm(rn, a0n, dn);
    return ((__uint128_t)q1 << 64) | q0;
}

static inline uint64_t jit_udiv_3by2_step(uint64_t x2, uint64_t x1, uint64_t x0,
                                          uint64_t y1, uint64_t y0, unsigned s, uint64_t vn1) {
    uint64_t un2 = (x2 << s) | (s ? (x1 >> (64 - s)) : 0);
    uint64_t un1 = (x1 << s) | (s ? (x0 >> (64 - s)) : 0);
    uint64_t qhat = (un2 >= vn1) ? UINT64_MAX : jit_udiv_2by1_norm(un2, un1, vn1);
    for (;;) {
        __uint128_t p01 = (__uint128_t)qhat * y0;
        __uint128_t p12 = (__uint128_t)qhat * y1 + (p01 >> 64);
        uint64_t p0 = (uint64_t)p01;
        uint64_t p1 = (uint64_t)p12;
        uint64_t p2 = (uint64_t)(p12 >> 64);
        if (p2 < x2 || (p2 == x2 && (p1 < x1 || (p1 == x1 && p0 <= x0)))) break;
        --qhat;
    }
    return qhat;
}

static bool jit_div192(uint8_t *out, const uint8_t *x, const uint8_t *y) {
    if (clv_ld64(x + 24) | clv_ld64(y + 16) | clv_ld64(y + 24)) return false;
    uint64_t y1 = clv_ld64(y + 8);
    if (!y1) return false;
    uint64_t x0 = clv_ld64(x), x1 = clv_ld64(x + 8), x2 = clv_ld64(x + 16);
    uint64_t y0 = clv_ld64(y);
    __uint128_t uhi = ((__uint128_t)x2 << 64) | x1;
    __uint128_t v = ((__uint128_t)y1 << 64) | y0;
    unsigned s = (unsigned)__builtin_clzll(y1);
    uint64_t vn1 = (y1 << s) | (s ? (y0 >> (64 - s)) : 0);
    uint64_t q1 = 0;
    if (uhi >= v) {
        q1 = jit_udiv_3by2_step(0, x2, x1, y1, y0, s, vn1);
        uhi -= (__uint128_t)q1 * v;
        x2 = (uint64_t)(uhi >> 64);
        x1 = (uint64_t)uhi;
    }
    uint64_t q0 = jit_udiv_3by2_step(x2, x1, x0, y1, y0, s, vn1);
    clv_st64(out, q0);
    clv_st64(out + 8, q1);
    clv_st64(out + 16, 0);
    clv_st64(out + 24, 0);
    return true;
}

static bool jit_div128(uint8_t *out, const uint8_t *x, const uint8_t *y, bool sign) {
    uint64_t x0 = clv_ld64(x), x1 = clv_ld64(x + 8);
    uint64_t y0 = clv_ld64(y), y1 = clv_ld64(y + 8);
    bool xn = sign && (x1 >> 63), yn = sign && (y1 >> 63);
    uint64_t xext = 0 - (uint64_t)xn, yext = 0 - (uint64_t)yn;
    if (clv_ld64(x + 16) != xext || clv_ld64(x + 24) != xext ||
        clv_ld64(y + 16) != yext || clv_ld64(y + 24) != yext)
        return false;
    __uint128_t a = ((__uint128_t)x1 << 64) | x0;
    __uint128_t b = ((__uint128_t)y1 << 64) | y0;
    if (xn) a = 0 - a;
    if (yn) b = 0 - b;
    __uint128_t quotient = 0;
    if (b) {
        if ((b >> 64) == 0) {
            uint64_t b0 = (uint64_t)b;
            uint64_t a1 = (uint64_t)(a >> 64), a0 = (uint64_t)a;
            if (a1 == 0) quotient = a0 / b0;
            else if (b0 <= UINT32_MAX) quotient = jit_udiv128_by_32(a1, a0, b0);
            else quotient = jit_udiv128_by_64(a1, a0, b0);
        } else {
            if (a < b) {
                quotient = 0;
            } else {
                uint64_t a1 = (uint64_t)(a >> 64), a0 = (uint64_t)a;
                uint64_t b1 = (uint64_t)(b >> 64), b0 = (uint64_t)b;
                unsigned s = (unsigned)__builtin_clzll(b1);
                uint64_t bn1 = (b1 << s) | (s ? (b0 >> (64 - s)) : 0);
                uint64_t an2 = s ? (a1 >> (64 - s)) : 0;
                uint64_t an1 = (a1 << s) | (s ? (a0 >> (64 - s)) : 0);
                uint64_t qhat = (an2 >= bn1) ? UINT64_MAX : jit_udiv_2by1_norm(an2, an1, bn1);
                for (;;) {
                    __uint128_t p01 = (__uint128_t)qhat * b0;
                    __uint128_t p12 = (__uint128_t)qhat * b1 + (p01 >> 64);
                    if (!(p12 >> 64) && ((uint64_t)p12 < a1 || ((uint64_t)p12 == a1 && (uint64_t)p01 <= a0))) break;
                    --qhat;
                }
                quotient = qhat;
            }
        }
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
    uint8_t *x = args, *y = args + 32, *z = args + 64, *out = args + 192;
    switch (op) {
    case 0x04:
        if (!jit_div128(out, x, y, false) && !jit_div192(out, x, y)) jit_div256(out, x, y);
        return 0;
    case 0x05:
        if (!jit_div128(out, x, y, true)) jit_sdiv256(out, x, y);
        return 0;
    case 0x06: jit_mod256(out, x, y); return 0;
    case 0x07: jit_smod256(out, x, y); return 0;
    case 0x08: jit_addmod256(out, x, y, z); return 0;
    case 0x09: jit_mulmod256Cached(out, x, y, z, f->modulus_cache); return 0;
    case 0x20: {
        if (jit_fits64(y)) {
            uint64_t n = clv_ld64(y);
            if (n <= UINT32_MAX) {
                uint64_t extra = ((n + 31) >> 5) * 6;
                if (gas >= extra) {
                    if (!n) {
                        f->msize = msize;
                        jit_keccak256Of(out, f->memory, f->memory_len, 0, 0);
                        return 0;
                    }
                    if (jit_fits64(x)) {
                        uint64_t off = clv_ld64(x);
                        if (off <= msize && n <= msize - off) {
                            f->msize = msize;
                            jit_keccak256Of(out, f->memory, f->memory_len, off, n);
                            return extra;
                        }
                    }
                }
            }
        }
        return jit_memory(f, args, op, gas, msize);
    }
    case 0x54:
    case 0x55: return jit_storage(f, x, y, out, gas, op == 0x55);
    case 0xa0:
    case 0xa1:
    case 0xa2:
    case 0xa3:
    case 0xa4: return jit_log(f, args, op - 0xa0, gas, msize);
    default: return jit_memory(f, args, op, gas, msize);
    }
}

#if defined(__x86_64__)
static uint64_t jit_mcopy_x86(CleverJitFrame *f, uint8_t *dst, uint8_t *src,
                              uint8_t *len, uint64_t gas, uint64_t msize) {
    if (!jit_fits64(len)) return UINT64_MAX;
    uint64_t n = clv_ld64(len);
    if (!n) return 0;
    if (n > UINT32_MAX) return UINT64_MAX;
    uint64_t copy_gas = ((n + 31) >> 5) * 3;
    if (gas < copy_gas) return UINT64_MAX;
    struct clv_ret_u64_u64_u64 source =
        jit_memExpand(f->memory, f->memory_len, msize, gas - copy_gas, src, len);
    if (source.r0) return UINT64_MAX;
    struct clv_ret_u64_u64_u64 dest =
        jit_memExpand(f->memory, f->memory_len, source.r2, source.r1, dst, len);
    if (dest.r0) return UINT64_MAX;
    __builtin_memmove(f->memory + clv_ld64(dst), f->memory + clv_ld64(src), n);
    f->msize = dest.r2;
    return gas - dest.r1;
}

/* The native stack points above the operands, with the first operand at -32.
 * Adapt it to the buffer convention shared by the two backends' helpers. */
static uint64_t jit_helper_x86(CleverJitFrame *f, uint8_t *top, unsigned instruction,
                               uint64_t gas, uint64_t msize) {
    unsigned op = instruction & 255, pops = (instruction >> 8) & 255;
    bool result = (instruction >> 16) != 0;
    uint8_t *dest = top - 32 * pops;
    if (op == 0x54 || op == 0x55)
        return jit_storage(f, top - 32, top - 64, dest, gas, op == 0x55);
    if (op == 0x5e)
        return jit_mcopy_x86(f, top - 32, top - 64, top - 96, gas, msize);
    uint8_t args[224];
    for (unsigned i = 0; i < pops; ++i)
        __builtin_memcpy(args + 32 * i, top - 32 * (i + 1), 32);
    uint8_t *out = args + 192;
    switch (op) {
    case 0x0b: jit_signextend256(out, args, args + 32); break;
    case 0x1a: {
        uint64_t index = clv_ld64(args);
        uint64_t value = jit_fits64(args) && index < 32 ? args[63 - index] : 0;
        clv_st64(dest, value);
        __builtin_memset(dest + 8, 0, 24);
        return 0;
    }
    case 0x1b:
    case 0x1c: {
        uint64_t count = clv_ld64(args);
        if (!jit_fits64(args) || count >= 256) {
            __builtin_memset(dest, 0, 32);
            return 0;
        }
        unsigned whole = (unsigned)count >> 6, bits = (unsigned)count & 63;
        bool left = op == 0x1b;
        for (unsigned i = 0; i < 4; ++i) {
            unsigned j = left ? i - whole : i + whole;
            uint64_t value = 0;
            if (j < 4) {
                uint64_t limb = clv_ld64(args + 32 + 8 * j);
                value = left ? limb << bits : limb >> bits;
                unsigned adjacent = left ? j - 1 : j + 1;
                if (bits && adjacent < 4) {
                    limb = clv_ld64(args + 32 + 8 * adjacent);
                    value |= left ? limb >> (64 - bits) : limb << (64 - bits);
                }
            }
            clv_st64(dest + 8 * i, value);
        }
        return 0;
    }
    case 0x1d: jit_sar256(out, args + 32, args); break;
    case 0x35: {
        uint8_t input[32] = {0};
        uint64_t off = clv_ld64(args);
        if (jit_fits64(args) && off < f->input_len) {
            uint64_t n = f->input_len - off;
            __builtin_memcpy(input, f->input + off, n < 32 ? n : 32);
        }
        for (unsigned i = 0; i < 4; ++i)
            clv_st64(dest + 8 * i, __builtin_bswap64(clv_ld64(input + 24 - 8 * i)));
        return 0;
    }
    case 0x51:
    case 0x52:
    case 0x53: {
        uint64_t cost = jit_memory(f, args, op, gas, msize);
        if (cost == UINT64_MAX) return cost;
        uint8_t *memory = f->memory + clv_ld64(args);
        if (op == 0x53) *memory = args[32];
        else for (unsigned i = 0; i < 4; ++i) {
            if (op == 0x51) clv_st64(dest + 8 * i, __builtin_bswap64(clv_ld64(memory + 24 - 8 * i)));
            else clv_st64(memory + 24 - 8 * i, __builtin_bswap64(clv_ld64(args + 32 + 8 * i)));
        }
        return cost;
    }
    case 0xf3:
    case 0xfd: {
        struct clv_ret_u64_u64_u64 grown =
            jit_memExpand(f->memory, f->memory_len, msize, gas, args, args + 32);
        if (grown.r0) return UINT64_MAX;
        uint64_t len = clv_ld64(args + 32);
        clv_st64(f->context + 40, len ? clv_ld64(args) : 0);
        clv_st64(f->context + 48, len);
        f->msize = grown.r2;
        f->halt = op == 0xf3 ? 2 : 3;
        return gas - grown.r1;
    }
    default: {
        uint64_t cost = jit_helper(f, args, op, gas, msize);
        if (cost != UINT64_MAX && result) __builtin_memcpy(dest, out, 32);
        return cost;
    }
    }
    __builtin_memcpy(dest, out, 32);
    return 0;
}
#endif

static uintptr_t jit_helper_address(void) {
#if defined(__arm64e__)
    return (uintptr_t)__builtin_ptrauth_strip(&jit_helper, 0);
#elif defined(__x86_64__)
    return (uintptr_t)&jit_helper_x86;
#else
    return (uintptr_t)&jit_helper;
#endif
}
