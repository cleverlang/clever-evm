#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    uint8_t slot[32];
    uint8_t value[32];
} GStorageEntry;

typedef struct {
    uint8_t address[20];
    uint8_t balance[32];
    uint64_t nonce;
    const uint8_t *code_ptr;
    size_t code_len;
    const GStorageEntry *storage_ptr;
    size_t storage_len;
} GAccount;

typedef struct {
    uint64_t number;
    uint64_t timestamp;
    uint64_t gas_limit;
    uint64_t base_fee;
    uint64_t blob_base_fee;
    uint64_t chain_id;
    uint8_t coinbase[20];
    uint8_t prev_randao[32];
    uint8_t difficulty[32];
    uint8_t parent_beacon_root[32];
    uint8_t has_parent_beacon_root;
    uint8_t parent_hash[32];
    uint8_t has_parent_hash;
    uint8_t block_hash[32];
} GBlockEnv;

typedef struct {
    uint8_t address[20];
    const uint8_t (*keys_ptr)[32];
    size_t keys_len;
} GAccessListEntry;

typedef struct {
    uint8_t chain_id[32];
    uint8_t address[20];
    uint64_t nonce;
    uint8_t y_parity;
    uint8_t r[32];
    uint8_t s[32];
} GAuthorization;

typedef struct {
    uint8_t tx_type;
    uint8_t from[20];
    uint8_t to[20];
    uint8_t has_to;
    uint64_t nonce;
    uint8_t has_nonce;
    uint64_t gas_limit;
    uint8_t gas_price[32];
    uint8_t max_fee_per_gas[32];
    uint8_t has_max_fee;
    uint8_t max_priority_fee_per_gas[32];
    uint8_t value[32];
    const uint8_t *input_ptr;
    size_t input_len;
    const GAccessListEntry *access_list_ptr;
    size_t access_list_len;
    const uint8_t (*blob_hashes_ptr)[32];
    size_t blob_hashes_len;
    uint8_t max_fee_per_blob_gas[32];
    uint8_t has_max_fee_per_blob_gas;
    const GAuthorization *auths_ptr;
    size_t auths_len;
} GTx;

typedef struct {
    uint8_t success;
    uint64_t gas_used;
    uint64_t gas_pre_refund;
    const uint8_t *output_ptr;
    size_t output_len;
    uint64_t logs_count;
    uint8_t logs_digest[32];
} GTxOutcome;

typedef struct {
    uint64_t native_frames;
    uint64_t interpreted_frames;
    uint64_t compile_failures;
} GJitStats;

extern void *guillotine_bench_tx_prepared_new(
    uint8_t spec_id, uint8_t enable_jit, const GBlockEnv *env,
    const GAccount *accounts_ptr, size_t accounts_len,
    const GTx *raw_tx, GJitStats *out_jit_stats);
extern void guillotine_bench_tx_prepared_free(void *ptr);
extern void *guillotine_bench_tx_runner_new(void *prepared_ptr);
extern int32_t guillotine_bench_tx_runner_run(void *prepared_ptr, void *runner_ptr, GTxOutcome *out);
extern void guillotine_bench_tx_runner_free(void *runner_ptr);
extern int32_t guillotine_bench_tx_cold_run(void *prepared_ptr, void *runner_ptr, GTxOutcome *out);

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    return (c | 32) - 'a' + 10;
}

static size_t unhex_alloc(const char *s, size_t n, uint8_t **out) {
    if (n == 0 || (n == 1 && s[0] == '-')) { *out = NULL; return 0; }
    size_t len = n / 2;
    uint8_t *b = malloc(len ? len : 1);
    for (size_t i = 0; i < len; i++)
        b[i] = (uint8_t)((hexval(s[2 * i]) << 4) | hexval(s[2 * i + 1]));
    *out = b;
    return len;
}

static void parse_be32(const char *s, size_t n, uint8_t out[32]) {
    memset(out, 0, 32);
    if (n == 0 || (n == 1 && s[0] == '-')) return;
    int byte = 31;
    int pos = (int)n - 1;
    while (pos >= 0 && byte >= 0) {
        uint8_t lo = (uint8_t)hexval(s[pos--]);
        uint8_t hi = (pos >= 0) ? (uint8_t)hexval(s[pos--]) : 0;
        out[byte--] = (uint8_t)((hi << 4) | lo);
    }
}

static void parse_addr(const char *s, size_t n, uint8_t out[20]) {
    uint8_t tmp[32];
    parse_be32(s, n, tmp);
    memcpy(out, tmp + 12, 20);
}

#include <mach/mach_time.h>

static double now_ns(void) {
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    return (double)mach_absolute_time() * (double)tb.numer / (double)tb.denom;
}

static void init_block_env(GBlockEnv *env) {
    memset(env, 0, sizeof(*env));
    env->number = 19000000ULL;
    env->timestamp = 1710000000ULL;
    env->gas_limit = 1ULL << 40;
    env->base_fee = 7ULL;
    env->blob_base_fee = 1ULL;
    env->chain_id = 1ULL;
    memset(env->coinbase, 0x30, 20);
    memset(env->prev_randao, 0x55, 32);
}

static void parse_case(char *line, uint8_t *spec_id, GAccount **accs_out, size_t *n_accs_out, GTx *tx_out) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
    *spec_id = 2; /* CANCUN */
    if (strncmp(line, "P!", 2) == 0) { *spec_id = 3; line += 2; }
    char *bar = strchr(line, '|');
    if (!bar) { fprintf(stderr, "bad case line\n"); exit(2); }
    *bar = '\0';
    char *accs_str = line;
    char *tx_str = bar + 1;

    size_t cap = 16, n_accs = 0;
    GAccount *accs = calloc(cap, sizeof(GAccount));
    char *p = accs_str;
    while (*p) {
        char *semi = strchr(p, ';');
        if (semi) *semi = '\0';
        if (*p) {
            if (n_accs == cap) { cap *= 2; accs = realloc(accs, cap * sizeof(GAccount)); }
            GAccount *a = &accs[n_accs++];
            memset(a, 0, sizeof(*a));
            char *f[5];
            char *q = p;
            for (int i = 0; i < 4; i++) {
                f[i] = q;
                q = strchr(q, ',');
                if (!q) { fprintf(stderr, "bad account\n"); exit(2); }
                *q++ = '\0';
            }
            f[4] = q;
            parse_addr(f[0], strlen(f[0]), a->address);
            parse_be32(f[1], strlen(f[1]), a->balance);
            a->nonce = strtoull(f[2], NULL, 10);
            uint8_t *code = NULL;
            a->code_len = unhex_alloc(f[3], strlen(f[3]), &code);
            a->code_ptr = code;
            if (!(f[4][0] == '-' && f[4][1] == '\0')) {
                size_t scap = 16, nst = 0;
                GStorageEntry *st = calloc(scap, sizeof(GStorageEntry));
                char *sp = f[4];
                while (*sp) {
                    char *dot = strchr(sp, '.');
                    if (dot) *dot = '\0';
                    char *col = strchr(sp, ':');
                    if (col) {
                        *col = '\0';
                        if (nst == scap) { scap *= 2; st = realloc(st, scap * sizeof(GStorageEntry)); }
                        parse_be32(sp, strlen(sp), st[nst].slot);
                        parse_be32(col + 1, strlen(col + 1), st[nst].value);
                        nst++;
                    }
                    if (!dot) break;
                    sp = dot + 1;
                }
                a->storage_ptr = st;
                a->storage_len = nst;
            }
        }
        if (!semi) break;
        p = semi + 1;
    }

    memset(tx_out, 0, sizeof(*tx_out));
    char *tf[5];
    char *tq = tx_str;
    for (int i = 0; i < 4; i++) {
        tf[i] = tq;
        tq = strchr(tq, ',');
        if (!tq) { fprintf(stderr, "bad tx\n"); exit(2); }
        *tq++ = '\0';
    }
    tf[4] = tq;
    tx_out->tx_type = 0; /* Legacy */
    parse_addr(tf[0], strlen(tf[0]), tx_out->from);
    if (!(tf[1][0] == '-' && tf[1][1] == '\0')) {
        tx_out->has_to = 1;
        parse_addr(tf[1], strlen(tf[1]), tx_out->to);
    }
    tx_out->nonce = 0;
    tx_out->has_nonce = 1;
    tx_out->gas_limit = strtoull(tf[3], NULL, 10);
    tx_out->gas_price[31] = 10;
    parse_be32(tf[2], strlen(tf[2]), tx_out->value);
    uint8_t *inp = NULL;
    tx_out->input_len = unhex_alloc(tf[4], strlen(tf[4]), &inp);
    tx_out->input_ptr = inp;

    *accs_out = accs;
    *n_accs_out = n_accs;
}

int main(int argc, char **argv) {
    /* Usage: guillotineref [interp|jit|cold] CASE_FILE ITERS */
    if (argc < 4) {
        fprintf(stderr, "usage: guillotineref [interp|jit|cold] CASE_FILE ITERS\n");
        return 2;
    }
    int mode = 0; /* 0=interp, 1=jit, 2=cold */
    if (strcmp(argv[1], "jit") == 0) mode = 1;
    else if (strcmp(argv[1], "cold") == 0) mode = 2;

    static char line[1 << 23];
    FILE *f = fopen(argv[2], "r");
    if (!f || !fgets(line, sizeof(line), f)) { perror("fopen"); return 2; }
    fclose(f);
    long iters = atol(argv[3]);

    GBlockEnv env;
    init_block_env(&env);
    uint8_t spec_id = 2;
    GAccount *accs = NULL;
    size_t n_accs = 0;
    GTx tx;
    parse_case(line, &spec_id, &accs, &n_accs, &tx);

    GJitStats stats;
    memset(&stats, 0, sizeof(stats));
    void *prepared = guillotine_bench_tx_prepared_new(
        spec_id, mode == 1 ? 1 : 0, &env, accs, n_accs, &tx, &stats);
    if (!prepared) { fprintf(stderr, "prepared_new failed\n"); return 1; }

    /* Verify once and extract gas + status */
    void *r0 = guillotine_bench_tx_runner_new(prepared);
    GTxOutcome out0;
    memset(&out0, 0, sizeof(out0));
    int rc = (mode == 2)
        ? guillotine_bench_tx_cold_run(prepared, r0, &out0)
        : guillotine_bench_tx_runner_run(prepared, r0, &out0);
    if (rc != 0) { fprintf(stderr, "run failed rc=%d\n", rc); return 1; }
    uint64_t gas_used = out0.gas_used;
    const char *status = out0.success ? "ok" : "revert";
    guillotine_bench_tx_runner_free(r0);

    /* Warmup */
    long warm = iters / 10;
    if (warm < 1) warm = 1;
    for (long i = 0; i < warm; i++) {
        void *r = guillotine_bench_tx_runner_new(prepared);
        if (mode == 2) guillotine_bench_tx_cold_run(prepared, r, NULL);
        else guillotine_bench_tx_runner_run(prepared, r, NULL);
        guillotine_bench_tx_runner_free(r);
    }

    /* Timed loop (DB clone & free OUTSIDE timer, matching Guillotine's iter_batched!) */
    double total_ns = 0.0;
    for (long i = 0; i < iters; i++) {
        void *r = guillotine_bench_tx_runner_new(prepared);
        double t0 = now_ns();
        int res = (mode == 2)
            ? guillotine_bench_tx_cold_run(prepared, r, NULL)
            : guillotine_bench_tx_runner_run(prepared, r, NULL);
        double t1 = now_ns();
        if (res != 0) { fprintf(stderr, "timed run failed rc=%d\n", res); return 1; }
        total_ns += (t1 - t0);
        guillotine_bench_tx_runner_free(r);
    }

    printf("%.1f %llu %s (native=%llu interp=%llu fail=%llu)\n",
           total_ns / (double)iters,
           (unsigned long long)gas_used,
           status,
           (unsigned long long)stats.native_frames,
           (unsigned long long)stats.interpreted_frames,
           (unsigned long long)stats.compile_failures);
    guillotine_bench_tx_prepared_free(prepared);
    return 0;
}
