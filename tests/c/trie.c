// clever-evm's side of the RLP / trie differential test and benchmark (the formats of
// ref/trie): `trie rlp`, `trie mpt` read lines on stdin; `trie mptbench N ITERS` times the
// root of N pairs keccak256(be64(i)) -> rlp(i + 1), sorted by key.
#define _POSIX_C_SOURCE 200809L
#include "clever_evm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int hexval(int c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }
static size_t unhex(const char *s, size_t n, uint8_t *out) {
  if (n == 1 && s[0] == '-') return 0;
  for (size_t i = 0; i + 1 < n; i += 2) out[i / 2] = (uint8_t)(hexval(s[i]) << 4 | hexval(s[i + 1]));
  return n / 2;
}

enum { FR = 4096, WS = 1 << 20 };
static uint64_t fr[FR];
static uint8_t ws[WS];

static void put_root(uint64_t s, const uint64_t r[4]) {
  if (s != 0) { printf("error %llu\n", (unsigned long long)s); return; }
  for (int l = 3; l >= 0; l--) printf("%016llx", (unsigned long long)r[l]);
  printf("\n");
}

static int cmp32(const void *a, const void *b) { return memcmp(a, b, 32); }

int main(int argc, char **argv) {
  if (argc < 2) return 2;
  static char line[1 << 22];
  static uint8_t buf[1 << 21], keys[1 << 21], vals[1 << 21];
  static uint64_t koff[1 << 16], voff[1 << 16];
  if (!strcmp(argv[1], "rlp")) {
    while (fgets(line, sizeof line, stdin)) {
      size_t n = strcspn(line, "\r\n");
      size_t len = unhex(line, n, buf);
      puts(clever_evm_rlp_validate(buf, len) == 0 ? "ok" : "bad");
    }
  } else if (!strcmp(argv[1], "mpt")) {
    while (fgets(line, sizeof line, stdin)) {
      size_t n = strcspn(line, "\r\n");
      line[n] = 0;
      uint64_t np = 0, kl = 0, vl = 0;
      koff[0] = voff[0] = 0;
      if (strcmp(line, "-") != 0) {
        for (char *kv = line; kv && *kv;) {
          char *comma = strchr(kv, ',');
          char *colon = strchr(kv, ':');
          size_t vn = comma ? (size_t)(comma - colon - 1) : strlen(colon + 1);
          kl += unhex(kv, (size_t)(colon - kv), keys + kl);
          vl += unhex(colon + 1, vn, vals + vl);
          np++;
          koff[np] = kl;
          voff[np] = vl;
          kv = comma ? comma + 1 : NULL;
        }
      }
      uint64_t r[4];
      uint64_t s = clever_evm_mpt_root(keys, kl, koff, np + 1, vals, vl, voff, np + 1, np, fr, FR, ws, WS, r, 4);
      put_root(s, r);
    }
  } else if (!strcmp(argv[1], "mptbench") && argc >= 4) {
    uint64_t n = strtoull(argv[2], NULL, 10);
    long iters = atol(argv[3]);
    uint8_t *kk = malloc(n * 32);
    for (uint64_t i = 0; i < n; i++) {
      uint8_t be[8];
      for (int j = 0; j < 8; j++) be[j] = (uint8_t)(i >> (56 - 8 * j));
      uint64_t h[4];
      clever_evm_keccak256(be, 8, h, 4);
      for (int l = 0; l < 4; l++)
        for (int j = 0; j < 8; j++) kk[32 * i + 8 * l + j] = (uint8_t)(h[3 - l] >> (56 - 8 * j));
    }
    // sort by key, carrying i in a side table: keys are hashes of i, recompute values after
    uint8_t *rec = malloc(n * 40);
    for (uint64_t i = 0; i < n; i++) { memcpy(rec + 40 * i, kk + 32 * i, 32); memcpy(rec + 40 * i + 32, &i, 8); }
    qsort(rec, n, 40, cmp32);
    uint64_t vl = 0;
    koff[0] = voff[0] = 0;
    for (uint64_t i = 0; i < n; i++) {
      memcpy(keys + 32 * i, rec + 40 * i, 32);
      uint64_t x;
      memcpy(&x, rec + 40 * i + 32, 8);
      x += 1;
      uint8_t be[8];
      int bl = 0;
      for (int j = 7; j >= 0; j--) if ((x >> (8 * j)) || bl) be[bl++] = (uint8_t)(x >> (8 * j));
      vl += clever_evm_rlp_encode_string(be, (uint64_t)bl, vals + vl, sizeof vals - vl);
      koff[i + 1] = 32 * (i + 1);
      voff[i + 1] = vl;
    }
    uint64_t r[4], s = 0;
    struct timespec t0, t1;
    s = clever_evm_mpt_root(keys, 32 * n, koff, n + 1, vals, vl, voff, n + 1, n, fr, FR, ws, WS, r, 4);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (long it = 0; it < iters; it++)
      s |= clever_evm_mpt_root(keys, 32 * n, koff, n + 1, vals, vl, voff, n + 1, n, fr, FR, ws, WS, r, 4);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ns = ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / iters;
    printf("%.1f ", ns);
    put_root(s, r);
  }
  return 0;
}
