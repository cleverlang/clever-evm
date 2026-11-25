// clever-evm benchmark driver: times ITERS transactions of the code (the same transaction
// ref/revm's `bench` mode runs: a call with 30M gas, fixed block). The code is analyzed
// once (as revm analyzes it once when the account is loaded into the CacheDB); per
// transaction the storage and transient tables are reset to the prestate.
//   bench CODE_HEX CALLDATA_HEX ITERS [STORAGE]   prints `ns_per_tx gas_used status`
#define _POSIX_C_SOURCE 200809L
#include "clever_evm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { JR_WORDS = 1 << 22, MEM_CAP = 1 << 25, TBL_WORDS = 8 + 16 * 256, LOG_CAP = 1 << 17, LDATA_CAP = 1 << 22 };

static int hexval(int c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }
static size_t unhex(const char *s, uint8_t *out) {
  size_t n = strlen(s);
  if (n == 1 && s[0] == '-') return 0;
  for (size_t i = 0; i + 1 < n; i += 2) out[i / 2] = (uint8_t)(hexval(s[i]) << 4 | hexval(s[i + 1]));
  return n / 2;
}
static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e9 + t.tv_nsec;
}

static uint64_t stk[4096], env[4 * 40], res[16];

int main(int argc, char **argv) {
  if (argc < 4) { fprintf(stderr, "usage: bench CODE DATA ITERS [STORAGE]\n"); return 2; }
  uint8_t *code = malloc(strlen(argv[1]) / 2 + 1), *input = malloc(strlen(argv[2]) / 2 + 1);
  size_t clen = unhex(argv[1], code), dlen = unhex(argv[2], input);
  long iters = atol(argv[3]);
  uint64_t cpad_len = clen + 33, jd_len = (clen >> 6) + 1;
  uint8_t *cpad = malloc(cpad_len), *mem = malloc(MEM_CAP), *ldata = malloc(LDATA_CAP);
  uint64_t *jd = malloc(jd_len * 8), *st0 = malloc(TBL_WORDS * 8), *st = malloc(TBL_WORDS * 8),
           *tt = malloc(TBL_WORDS * 8), *logs = malloc(LOG_CAP * 24 * 8), *jr = malloc(JR_WORDS * 8);
  clever_evm_analyze(code, clen, cpad, cpad_len, jd, jd_len);
  clever_evm_table_init(st0, TBL_WORDS);
  // env: as tests/c/driver.c
  memset(env, 0, sizeof env);
  uint64_t f10 = 0x1010101010101010ull, f20 = 0x2020202020202020ull;
  env[0] = f10; env[1] = f10; env[2] = f10 & 0xffffffffull;
  env[4] = f20; env[5] = f20; env[6] = f20 & 0xffffffffull;
  env[16] = 10; env[24] = 1710000000ull; env[28] = 19000000ull; env[40] = 1; env[44] = 7;
  env[48] = 1; env[52] = 1234;
  uint64_t intrinsic = 21000;
  for (size_t i = 0; i < dlen; i++) intrinsic += input[i] ? 16 : 4;
  uint64_t gas = 30000000ull - intrinsic, s = 0;
  long warm = iters / 10 > 0 ? iters / 10 : 1;
  double t0 = 0;
  for (long i = 0; i < warm + iters; i++) {
    if (i == warm) t0 = now();
    memcpy(st, st0, TBL_WORDS * 8);
    memcpy(tt, st0, TBL_WORDS * 8);
    jr[0] = 0;
    s = clever_evm_run(cpad, cpad_len, jd, jd_len, input, dlen, env, sizeof env / 8, gas, stk, mem,
                       MEM_CAP, st, TBL_WORDS, tt, TBL_WORDS, logs, LOG_CAP * 24, ldata, LDATA_CAP,
                       jr, JR_WORDS, res, 16);
  }
  double ns = (now() - t0) / iters;
  uint64_t used = intrinsic + (gas - res[1]);
  int64_t refund = (int64_t)res[2];
  if (refund < 0) refund = 0;
  if ((uint64_t)refund > used / 5) refund = (int64_t)(used / 5);
  if (s <= 1) used -= (uint64_t)refund;
  printf("%.1f %llu %s\n", ns, (unsigned long long)used, s <= 1 ? "ok" : s == 2 ? "revert" : "halt");
  return 0;
}
