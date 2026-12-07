#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "jit_internal.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    CleverJitProgram slots[CACHE_SETS][CACHE_WAYS];
    CleverJitProgram *last;
    uint64_t tick;
} Cache;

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
    if (op >= 0x04 && op <= 0x07) {
        bool sign = op == 0x05 || op == 0x07;
        x = profile_width(args, sign);
        y = profile_width(args + 32, sign);
    }
    ++helpers[op][x][y];
}
#endif

static void destroy_program(CleverJitProgram *p) {
    clever_jit_image_free(p);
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
    if (!threshold) return;
#if defined(__aarch64__)
    if (!pthread_jit_write_protect_supported_np()) return;
#endif
    cache_ready = pthread_key_create(&cache_key, destroy_cache) == 0;
}

static uint64_t time_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
}

static bool compile(CleverJitProgram *p, const uint8_t *table) {
    uint64_t start = print_stats ? time_ns() : 0;
    for (unsigned pc = 0; pc < p->len; ++pc) {
        unsigned op = p->code[pc];
        if (op == 0x54 || op == 0x55) p->features |= JIT_STORAGE;
        if (op == 0x09) p->features |= JIT_MULMOD;
        if (op >= 0x60 && op <= 0x7f) pc += op - 0x5f;
    }
    unsigned bitmap_words = (p->len + 63) / 64;
    p->entries = calloc(p->len, sizeof(*p->entries));
    p->jumps = calloc(p->len, sizeof(*p->jumps));
    p->bitmap = calloc(bitmap_words, sizeof(*p->bitmap));
    uint32_t *patches = malloc(8 * p->len * sizeof(*patches));
    uint64_t result = 0;
    if (p->entries && p->jumps && p->bitmap && patches)
        result = clever_jit_image_build(p, table, patches);
    free(patches);
    uint32_t bytes = (uint32_t)result;
    unsigned count = (unsigned)(result >> 32);
    bool ok = result != 0;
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

static bool matches_binding(const CleverJitProgram *p, const uint8_t *code, unsigned len,
                           const uint8_t *jd, const uint8_t *hash) {
    return p && p->bound_code == code && p->bound_jd == jd && p->len == len &&
           !memcmp(p->code_hash, hash, 32);
}

static bool matches(const CleverJitProgram *p, const uint8_t *code, unsigned len) {
    return p && p->len == len && p->code && memcmp(p->code, code, len + 33) == 0;
}

const CleverJitProgram *clever_jit_bound(const uint8_t *code, unsigned len,
                                        const uint8_t *jd, const uint8_t *code_hash) {
    Cache *cache = thread_cache;
    CleverJitProgram *bound = cache ? cache->last : NULL;
    return matches_binding(bound, code, len, jd, code_hash) ? bound : NULL;
}

const CleverJitProgram *clever_jit_prepare(const uint8_t *code, uint64_t padded_len,
                                          const uint8_t *jd, uint64_t jd_len,
                                          const uint8_t *optable, const uint8_t *code_hash) {
    if (padded_len <= 33 || padded_len > MAX_CODE + 33) return NULL;
    unsigned len = (unsigned)padded_len - 33;
    unsigned words = (len + 63) / 64;
    if (jd_len < words) return NULL;
    Cache *cache = thread_cache;
    /* A code-store binding is refreshed when codeAdd reuses an arena slot.
     * Caller-supplied frame bytecode takes the exact comparison path below. */
    if (cache && code_hash) {
        CleverJitProgram *bound = cache->last;
        if (matches_binding(bound, code, len, jd, code_hash))
            return bound;
    }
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
    bool hit = matches(p, code, len);
    if (!hit) {
        uint64_t hash = cache_hash(code, len);
        CleverJitProgram *set = cache->slots[hash & (CACHE_SETS - 1)];
        CleverJitProgram *victim = &set[0];
        p = NULL;
        for (unsigned i = 0; i < CACHE_WAYS; ++i) {
            if (set[i].hash == hash &&
                ((code_hash && matches_binding(&set[i], code, len, jd, code_hash)) ||
                 matches(&set[i], code, len))) {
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
    if (code_hash && matches_binding(p, code, len, jd, code_hash)) return p;
    /* Direct and indirect branches use canonical destinations from analysis. */
    if (memcmp(jd, p->bitmap, words * sizeof(*p->bitmap))) return NULL;
    if (code_hash) {
        memcpy(p->code_hash, code_hash, 32);
        p->bound_code = code;
        p->bound_jd = jd;
    }
    return p;
}
