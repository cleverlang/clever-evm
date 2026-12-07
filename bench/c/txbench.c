// (helpers shared with tests/c/txdriver.c) clever-evm's side of the transaction-level differential test (tests/txtest.py; the format
// of ref/revm's `tx` mode): one `ACCOUNTS|TX` line in, one
// `class gas_used output logs | post` line out, post being the nonempty accounts sorted by
// address as `addr:balance:nonce:codehash:k=v.k=v`. `unsupported` when the engine reports
// ST_UNSUPPORTED (a precompile other than identity), `host N` / `invalid N` otherwise.
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE   // libproc.h (the counters) needs the BSD types
#endif
#include "clever_evm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
  AT_W = 8 + 16 * 8192, ST_W = 8 + 16 * 8192, TT_W = 8 + 16 * 8192, CT_W = 8 + 8 * 4096,
  CA_B = 1 << 22, JA_W = 1 << 17, JR_W = 1 << 22, FS_W = 48 * 1030, SS_W = 1 << 22,
  MEM_B = 1 << 26, INB_B = 1 << 24, RD_B = 1 << 24, LOG_W = 24 * (1 << 16), LD_B = 1 << 22
};

static uint64_t *at, *st, *tt, *ct, *ja, *jr, *fs, *ss, *logs, stk[4096], env[4 * 64], bh[4 * 256], txw[32], al[8], out[16];
static uint8_t *ca, *mem, *inb, *rd, *ldata, *buf, *cdata;

static int hexval(int c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }
static size_t unhex(const char *s, size_t n, uint8_t *o) {
  if (n == 1 && s[0] == '-') return 0;
  for (size_t i = 0; i + 1 < n; i += 2) o[i / 2] = (uint8_t)(hexval(s[i]) << 4 | hexval(s[i + 1]));
  return n / 2;
}
static void word(const char *s, size_t n, uint64_t w[4]) {
  w[0] = w[1] = w[2] = w[3] = 0;
  for (size_t i = 0; i < n; i++) {
    uint64_t d = (uint64_t)hexval(s[i]);
    w[3] = (w[3] << 4) | (w[2] >> 60);
    w[2] = (w[2] << 4) | (w[1] >> 60);
    w[1] = (w[1] << 4) | (w[0] >> 60);
    w[0] = (w[0] << 4) | d;
  }
}
static __attribute__((unused)) void putword(const uint64_t w[4]) {
  int started = 0;
  for (int l = 3; l >= 0; l--) {
    if (!started) {
      if (w[l] == 0 && l > 0) continue;
      printf("%llx", (unsigned long long)w[l]);
      started = 1;
    } else printf("%016llx", (unsigned long long)w[l]);
  }
}
static __attribute__((unused)) void puthex(const uint8_t *b, uint64_t n) {
  if (n == 0) { printf("-"); return; }
  for (uint64_t i = 0; i < n; i++) printf("%02x", b[i]);
}
static void setw(uint64_t *e, int i, const uint64_t w[4]) { memcpy(e + 4 * i, w, 32); }
static void addr_word(uint64_t *e, int i, uint8_t b) {
  uint64_t f = 0x0101010101010101ull * b, w[4] = {f, f, f & 0xffffffffull, 0};
  setw(e, i, w);
}
static void init_env(void) {
  memset(env, 0, sizeof env);
  addr_word(env, 5, 0x30);   // COINBASE
  uint64_t w[4] = {10, 0, 0, 0};
  setw(env, 4, w);           // GASPRICE (unused by the engine: it computes the effective price)
  w[0] = 1710000000ull; setw(env, 6, w);
  w[0] = 19000000ull; setw(env, 7, w);
  uint64_t r[4] = {0x5555555555555555ull, 0x5555555555555555ull, 0x5555555555555555ull, 0x5555555555555555ull};
  setw(env, 8, r);
  w[0] = 1ull << 40; setw(env, 9, w);
  w[0] = 1; setw(env, 10, w);
  w[0] = 7; setw(env, 11, w);
  w[0] = 1; setw(env, 12, w);
}

typedef struct { uint64_t a[4]; const uint64_t *e; } Ent;
static __attribute__((unused)) int cmp_addr(const void *x, const void *y) {
  const Ent *a = x, *b = y;
  for (int l = 3; l >= 0; l--) if (a->a[l] != b->a[l]) return a->a[l] < b->a[l] ? -1 : 1;
  return 0;
}
static __attribute__((unused)) int cmp_slot(const void *x, const void *y) {
  const uint64_t *a = *(const uint64_t *const *)x, *b = *(const uint64_t *const *)y;
  for (int l = 5; l >= 2; l--) if (a[l] != b[l]) return a[l] < b[l] ? -1 : 1;
  return 0;
}


#if defined(__APPLE__)
#include <libproc.h>
#include <unistd.h>
// retired instructions and cycles of this process so far (TXBENCH_COUNTERS=1 prints them per tx)
static void counters(unsigned long long *ins, unsigned long long *cyc) {
  struct rusage_info_v4 r;
  if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&r) == 0) { *ins = r.ri_instructions; *cyc = r.ri_cycles; }
  else { *ins = 0; *cyc = 0; }
}
#else
static void counters(unsigned long long *ins, unsigned long long *cyc) { *ins = 0; *cyc = 0; }
#endif

static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e9 + t.tv_nsec;
}

// txbench CASE_FILE ITERS: loads the prestate once, then times ITERS transactions, each
// from a copy of the loaded tables (account, storage, transient; the code store's
// allocation words). Prints `ns_per_tx gas_used status`.
int main(int argc, char **argv) {
  if (argc < 3) { fprintf(stderr, "usage: txbench CASE_FILE ITERS\n"); return 2; }
  at = malloc(AT_W * 8); st = malloc(ST_W * 8); tt = malloc(TT_W * 8); ct = malloc(CT_W * 8);
  ja = malloc(JA_W * 8); jr = malloc(JR_W * 8); fs = malloc(FS_W * 8); ss = malloc(SS_W * 8);
  logs = malloc(LOG_W * 8); ca = malloc(CA_B); mem = malloc(MEM_B); inb = malloc(INB_B); rd = malloc(RD_B);
  ldata = malloc(LD_B); buf = malloc(1 << 22); cdata = malloc(1 << 22);
  init_env();
  static char line[1 << 23];
  FILE *f = fopen(argv[1], "r");
  if (!f || !fgets(line, sizeof line, f)) return 2;
  fclose(f);
  long iters = atol(argv[2]);
  char *accounts = line;
  uint64_t fork = 0;
  if (line[0] == 'P' && line[1] == '!') { fork = 1; accounts += 2; }
  else if (line[0] == 'Q' && line[1] == '!') { fork = 2; accounts += 2; }
  char *bar = strchr(accounts, '|');
  if (!bar || iters <= 0) return 2;
  *bar = 0;
  char *txs = bar + 1;
  txs[strcspn(txs, "\r\n")] = 0;
  // tables: at most half full for the prestate plus what the gas can add (a cold slot or
  // account costs at least 2100 gas, a transient slot 100); nothing is copied per
  // transaction (clever_evm_rollback undoes each one), so their size costs nothing
  uint64_t items = 0;
  for (const char *c = accounts; *c; c++) items += (*c == ';' || *c == '.');
  uint64_t gl0 = 0;
  { const char *g = txs; for (int f = 0; f < 3 && g; f++) g = strchr(g, ',') ? strchr(g, ',') + 1 : NULL; if (g) gl0 = strtoull(g, NULL, 10); }
  uint64_t cap = 64, tcap = 64;
  while (cap < 2 * (items + gl0 / 2100) && 8 + 16 * cap * 2 <= ST_W) cap *= 2;
  while (tcap < 2 * (gl0 / 100) && 8 + 16 * tcap * 2 <= TT_W) tcap *= 2;
  uint64_t atw = 8 + 16 * cap, stw = 8 + 16 * cap, ttw = 8 + 16 * tcap;
  clever_evm_table_init(at, atw);
  clever_evm_table_init(st, stw);
  clever_evm_table_init(tt, ttw);
  clever_evm_code_init(ct, CT_W);
  for (char *a = strtok(accounts, ";"); a; a = strtok(NULL, ";")) {
    char *fld[5];
    int n = 0;
    for (char *p = a; n < 5; n++) {
      fld[n] = p;
      char *c = strchr(p, ',');
      if (!c) { n++; break; }
      *c = 0;
      p = c + 1;
    }
    if (n < 5) { fputs("invalid account fields\n", stderr); return 2; }
    uint64_t ad[4], bal[4];
    word(fld[0], strlen(fld[0]), ad);
    word(fld[1], strlen(fld[1]), bal);
    size_t cl = unhex(fld[3], strlen(fld[3]), buf);
    clever_evm_account_put(at, atw, ct, CT_W, ca, CA_B, ja, JA_W, ad, 4, bal, 4, strtoull(fld[2], NULL, 10), buf, cl);
    if (strcmp(fld[4], "-") != 0) {
      for (char *kv = fld[4]; kv && *kv;) {
        char *dot = strchr(kv, '.');
        char *colon = strchr(kv, ':');
        size_t vn = dot ? (size_t)(dot - colon - 1) : strlen(colon + 1);
        uint64_t k[4], v[4];
        word(kv, (size_t)(colon - kv), k);
        word(colon + 1, vn, v);
        clever_evm_storage_put(at, atw, st, stw, ad, 4, k, 4, v, 4);
        kv = dot ? dot + 1 : NULL;
      }
    }
  }
  char *t[5];
  int n = 0;
  for (char *p = txs; n < 5; n++) {
    t[n] = p;
    char *c = strchr(p, ',');
    if (!c) { n++; break; }
    *c = 0;
    p = c + 1;
  }
  if (n < 5) { fputs("invalid transaction fields\n", stderr); return 2; }
  memset(txw, 0, sizeof txw);
  txw[1] = strtoull(t[3], NULL, 10);
  txw[2] = strcmp(t[1], "-") == 0;
  word(t[0], strlen(t[0]), txw + 4);
  if (!txw[2]) word(t[1], strlen(t[1]), txw + 8);
  word(t[2], strlen(t[2]), txw + 12);
  txw[16] = 10;
  txw[30] = 1;
  size_t dl = unhex(t[4], strlen(t[4]), cdata);
  uint64_t ct0[8];
  memcpy(ct0, ct, 64);
  uint64_t r = 0, gas_first = 0, st_first = 0;
  long warm = iters / 10 > 0 ? iters / 10 : 1;
#ifdef CLEVER_EVM_JIT
  // Time the first transaction in a fresh process. Force compilation by default
  // for this mode, unless the caller selected an admission threshold.
  const char *cold = getenv("CLEVER_JIT_COLD");
  if (cold && strcmp(cold, "1") == 0) {
    if (iters != 1 || setenv("CLEVER_JIT_THRESHOLD", "1", 0) != 0) {
      fprintf(stderr, "txbench: cold JIT timing requires ITERS=1\n");
      return 2;
    }
    warm = 0;
  }
#endif
  unsigned long long i0 = 0, k0 = 0, i1 = 0, k1 = 0;
  double t0 = 0;
  for (long i = 0; i < warm + iters; i++) {
    if (i == warm) { counters(&i0, &k0); t0 = now(); }
    r = clever_evm_transact(fork, txw, 32, cdata, dl, al, 0, al, 0, env, 4 * 64, bh, 4 * 256, at, atw, st, stw, tt, ttw,
                            ct, CT_W, ca, CA_B, ja, JA_W, jr, JR_W, fs, FS_W, ss, SS_W, stk, mem, MEM_B,
                            inb, INB_B, rd, RD_B, logs, LOG_W, ldata, LD_B, out, 16);
    // back to the prestate: the journal undoes the transaction, the code store forgets
    // what it created
    clever_evm_rollback(at, atw, st, stw, tt, ttw, jr, JR_W);
    memcpy(ct, ct0, 64);
    if (i == 0) { gas_first = out[2]; st_first = out[1]; }
    else if (out[2] != gas_first || out[1] != st_first) {
      fprintf(stderr, "txbench: run %ld differs from the first (gas %llu vs %llu): rollback broken\n", i,
              (unsigned long long)out[2], (unsigned long long)gas_first);
      return 1;
    }
  }
  double ns = (now() - t0) / iters;
  counters(&i1, &k1);
  if (getenv("TXBENCH_COUNTERS") && i1)
    fprintf(stderr, "per tx: %.0f instructions, %.0f cycles\n", (double)(i1 - i0) / iters, (double)(k1 - k0) / iters);
  if (r == 64) fprintf(stderr, "txbench: host status %llu\n", (unsigned long long)out[1]);
  printf("%.1f %llu %s\n", ns, (unsigned long long)out[2],
         r != 0 ? "invalid" : out[1] <= 1 ? "ok" : out[1] == 2 ? "revert" : "halt");
  return 0;
}
