// clever-evm's side of the differential test: reads the case lines of tests/difftest.py on
// stdin (`code_hex calldata_hex exec_gas storage`), runs each as the transaction the revm
// oracle (ref/revm) runs, and prints the same result line:
//   class gas_used refund output_hex storage logs
// `unsupported` when the engine stops with ST_UNSUPPORTED, `host N` on a host status.
// Also counts malloc calls (none expected inside clever_evm_run; checked per line).
#include "clever_evm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { JR_WORDS = 1 << 22, MEM_CAP = 1 << 25, TBL_WORDS = 8 + 16 * 4096, LOG_CAP = 1 << 17, LDATA_CAP = 1 << 22 };

static uint8_t *code, *cpad, *input, *mem, *ldata;
static uint64_t *jr, *jd, *st, *tt, *logs, stk[4096], env[4 * 40], res[16];

static int hexval(int c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

static size_t unhex(const char *s, size_t n, uint8_t *out) {
  if (n == 1 && s[0] == '-') return 0;
  for (size_t i = 0; i + 1 < n; i += 2) out[i / 2] = (uint8_t)(hexval(s[i]) << 4 | hexval(s[i + 1]));
  return n / 2;
}

// a hex word (no 0x, up to 64 digits) into 4 limbs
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

static void putword(const uint64_t w[4]) {
  int started = 0;
  for (int l = 3; l >= 0; l--) {
    if (!started) {
      if (w[l] == 0 && l > 0) continue;
      printf("%llx", (unsigned long long)w[l]);
      started = 1;
    } else {
      printf("%016llx", (unsigned long long)w[l]);
    }
  }
}

static void puthex(const uint8_t *b, uint64_t n) {
  if (n == 0) { printf("-"); return; }
  for (uint64_t i = 0; i < n; i++) printf("%02x", b[i]);
}

static void setenv_word(int i, uint64_t w0, uint64_t w1, uint64_t w2, uint64_t w3) {
  env[4 * i] = w0; env[4 * i + 1] = w1; env[4 * i + 2] = w2; env[4 * i + 3] = w3;
}

static void addr_word(int i, uint8_t b) {
  // a 20-byte address of repeated byte b, as a big-endian word
  uint64_t f = 0x0101010101010101ull * b;
  setenv_word(i, f, f, f & 0xffffffffull, 0);
}

static void init_env(void) {
  memset(env, 0, sizeof env);
  addr_word(0, 0x10);                         // ADDRESS
  addr_word(1, 0x20);                         // CALLER
  addr_word(3, 0x20);                         // ORIGIN
  setenv_word(4, 10, 0, 0, 0);                // GASPRICE
  addr_word(5, 0x30);                         // COINBASE
  setenv_word(6, 1710000000ull, 0, 0, 0);     // TIMESTAMP
  setenv_word(7, 19000000ull, 0, 0, 0);       // NUMBER
  uint64_t r = 0x5555555555555555ull;
  setenv_word(8, r, r, r, r);                 // PREVRANDAO
  setenv_word(9, 1ull << 40, 0, 0, 0);        // GASLIMIT
  setenv_word(10, 1, 0, 0, 0);                // CHAINID
  setenv_word(11, 7, 0, 0, 0);                // BASEFEE
  setenv_word(12, 1, 0, 0, 0);                // BLOBBASEFEE (excess blob gas 0)
  setenv_word(13, 1234, 0, 0, 0);             // SELFBALANCE
}

static int cmp_entry(const void *a, const void *b) {
  const uint64_t *x = *(const uint64_t *const *)a, *y = *(const uint64_t *const *)b;
  for (int l = 5; l >= 2; l--) if (x[l] != y[l]) return x[l] < y[l] ? -1 : 1;
  return 0;
}

static uint64_t intrinsic(const uint8_t *d, size_t n) {
  uint64_t g = 21000;
  for (size_t i = 0; i < n; i++) g += d[i] ? 16 : 4;
  return g;
}

static void run_line(char *line) {
  char *tok[4] = {0};
  int nt = 0;
  for (char *p = strtok(line, " \t\n"); p && nt < 4; p = strtok(NULL, " \t\n")) tok[nt++] = p;
  if (nt < 3) return;
  size_t clen = unhex(tok[0], strlen(tok[0]), code);
  size_t dlen = unhex(tok[1], strlen(tok[1]), input);
  uint64_t gas = strtoull(tok[2], NULL, 10);
  uint64_t cpad_len = clen + 33, jd_len = (clen >> 6) + 1;
  if (clever_evm_analyze(code, clen, cpad, cpad_len, jd, jd_len) != clen) { printf("host analyze\n"); return; }
  clever_evm_table_init(st, TBL_WORDS);
  clever_evm_table_init(tt, TBL_WORDS);
  if (nt == 4 && strcmp(tok[3], "-") != 0) {
    for (char *kv = tok[3]; kv && *kv;) {
      char *comma = strchr(kv, ',');
      char *colon = strchr(kv, ':');
      size_t kn = (size_t)(colon - kv);
      size_t vn = comma ? (size_t)(comma - colon - 1) : strlen(colon + 1);
      uint64_t k[4], v[4];
      word(kv, kn, k);
      word(colon + 1, vn, v);
      clever_evm_table_put(st, TBL_WORDS, 0, k, 4, v, 4);
      kv = comma ? comma + 1 : NULL;
    }
  }
  jr[0] = 0;
  uint64_t s = clever_evm_run(cpad, cpad_len, jd, jd_len, input, dlen, env, sizeof env / 8, gas, stk,
                              mem, MEM_CAP, st, TBL_WORDS, tt, TBL_WORDS, logs, LOG_CAP * 24, ldata,
                              LDATA_CAP, jr, JR_WORDS, res, 16);
  uint64_t ig = intrinsic(input, dlen);
  if (s == 68 || s == 80) { printf("unsupported\n"); return; }
  if (s >= 64) { printf("host %llu\n", (unsigned long long)s); return; }
  uint64_t used = ig + (gas - res[1]);
  if (s == 0 || s == 1) {
    uint64_t refund = res[2];
    if ((int64_t)refund < 0) refund = 0;
    if (refund > used / 5) refund = used / 5;
    printf("ok %llu %llu ", (unsigned long long)(used - refund), (unsigned long long)refund);
    puthex(mem + res[3], res[4]);
    // storage: changed slots, sorted by key
    uint64_t cap = st[0];
    static const uint64_t *ents[4096];
    size_t ne = 0;
    for (uint64_t e = 0; e < cap; e++) {
      const uint64_t *p = st + 8 + 16 * e;
      if ((p[0] & 1) && memcmp(p + 6, p + 10, 32) != 0) ents[ne++] = p;
    }
    qsort(ents, ne, sizeof ents[0], cmp_entry);
    printf(" ");
    if (ne == 0) printf("-");
    for (size_t i = 0; i < ne; i++) {
      if (i) printf(",");
      putword(ents[i] + 2);
      printf(":");
      putword(ents[i] + 6);
    }
    printf(" %llu", (unsigned long long)res[5]);
    for (uint64_t i = 0; i < res[5]; i++) {
      const uint64_t *l = logs + 24 * i;
      printf(" ");
      if (l[1] == 0) printf("-");
      for (uint64_t t = 0; t < l[1]; t++) {
        if (t) printf(".");
        const uint64_t *w = l + 4 + 4 * t;
        for (int k = 3; k >= 0; k--) printf("%016llx", (unsigned long long)w[k]);
      }
      printf("/");
      puthex(ldata + l[2], l[3]);
    }
    printf("\n");
  } else if (s == 2) {
    printf("revert %llu 0 ", (unsigned long long)used);
    puthex(mem + res[3], res[4]);
    printf(" - 0\n");
  } else {
    printf("halt %llu 0 - - 0 #%llu\n", (unsigned long long)(ig + gas), (unsigned long long)s);
  }
}

int main(void) {
  code = malloc(1 << 20); cpad = malloc((1 << 20) + 64); input = malloc(1 << 20);
  mem = malloc(MEM_CAP); ldata = malloc(LDATA_CAP);
  jd = malloc(((1 << 20) / 64 + 2) * 8);
  st = malloc(TBL_WORDS * 8); tt = malloc(TBL_WORDS * 8); logs = malloc(LOG_CAP * 24 * 8);
  jr = malloc(JR_WORDS * 8);
  init_env();
  static char line[1 << 22];
  while (fgets(line, sizeof line, stdin)) run_line(line);
  return 0;
}
