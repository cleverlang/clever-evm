/* dist/ on its own: the committed C builds with -Wall -Werror and gives the documented
 * results (tests/run.sh, "dist/ is current"): keccak256(""), the empty trie root, and one
 * transaction (PUSH1 1 PUSH1 2 ADD PUSH1 0 SSTORE: 43112 gas) with its state root. */
#include "clever_evm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define N(x) (sizeof(x) / sizeof((x)[0]))
static uint64_t at[8 + 16 * 64], st[8 + 16 * 64], tt[8 + 16 * 64], ct[8 + 8 * 64], ja[1024], jr[1 << 12],
    fs[48 * 4], ss[1 << 12], logs[24 * 16], stk[4096], env[4 * 32], bh[4 * 256], tx[32], al[1], out[16],
    rec[9 * 64], ko[65], vo[65], fr[4096], root[4];
static uint8_t ca[4096], mem[1 << 16], inb[1 << 12], rd[1 << 12], ldata[1 << 12], kb[32 * 64], vb[140 * 64],
    ws[1 << 18];

static int check(const char *what, const uint64_t h[4], const char *want) {
  char got[65];
  for (int l = 3, o = 0; l >= 0; l--, o += 16) snprintf(got + o, 17, "%016llx", (unsigned long long)h[l]);
  int ok = strcmp(got, want) == 0;
  printf("%s %s: %s\n", ok ? "ok  " : "FAIL", what, got);
  return ok;
}

int main(void) {
  int ok = 1;
  uint64_t h[4];
  clever_evm_keccak256((const uint8_t *)"", 0, h, 4);
  ok &= check("keccak256(\"\")", h, "c5d2460186f7233c927e7db2dcc703c0e500b653ca82273b7bfad8045d85a470");
  uint64_t z = 0;
  clever_evm_mpt_root(NULL, 0, &z, 1, NULL, 0, &z, 1, 0, fr, N(fr), ws, N(ws), h, 4);
  ok &= check("empty trie root", h, "56e81f171bcc55a6ff8345e692c0f86e5b48e01b996cadc001622fb5e363b421");
  clever_evm_table_init(at, N(at));
  clever_evm_table_init(st, N(st));
  clever_evm_table_init(tt, N(tt));
  clever_evm_code_init(ct, N(ct));
  uint64_t c[4] = {0x1010101010101010ull, 0x1010101010101010ull, 0x10101010ull, 0};
  uint64_t s[4] = {0x2020202020202020ull, 0x2020202020202020ull, 0x20202020ull, 0};
  uint64_t zero[4] = {0}, rich[4] = {1000000000000000000ull, 0, 0, 0};
  const uint8_t code[] = {0x60, 0x01, 0x60, 0x02, 0x01, 0x60, 0x00, 0x55};
  ok &= clever_evm_account_put(at, N(at), ct, N(ct), ca, N(ca), ja, N(ja), c, 4, zero, 4, 1, code, sizeof code);
  ok &= clever_evm_account_put(at, N(at), ct, N(ct), ca, N(ca), ja, N(ja), s, 4, rich, 4, 0, code, 0);
  env[4 * 9] = 30000000;   /* GASLIMIT */
  env[4 * 10] = 1;         /* CHAINID */
  env[4 * 11] = 7;         /* BASEFEE */
  env[4 * 12] = 1;         /* BLOBBASEFEE */
  env[4 * 5] = 0x3030303030303030ull; env[4 * 5 + 1] = 0x3030303030303030ull; env[4 * 5 + 2] = 0x30303030ull;
  tx[1] = 100000;          /* gas */
  memcpy(tx + 4, s, 32);   /* sender */
  memcpy(tx + 8, c, 32);   /* to */
  tx[16] = 10;             /* gas price */
  uint64_t r = clever_evm_transact(0, tx, 32, NULL, 0, al, 0, al, 0, env, N(env), bh, N(bh), at, N(at), st, N(st), tt, N(tt),
                                   ct, N(ct), ca, N(ca), ja, N(ja), jr, N(jr), fs, N(fs), ss, N(ss), stk, mem, N(mem),
                                   inb, N(inb), rd, N(rd), logs, N(logs), ldata, N(ldata), out, 16);
  int txok = r == 0 && out[1] == 0 && out[2] == 43112;
  printf("%s transaction: result %llu status %llu gas %llu\n", txok ? "ok  " : "FAIL", (unsigned long long)r,
         (unsigned long long)out[1], (unsigned long long)out[2]);
  ok &= txok;
  ok &= clever_evm_state_root(at, N(at), st, N(st), ct, N(ct), rec, N(rec), kb, N(kb), vb, N(vb), ko, N(ko), vo, N(vo),
                              fr, N(fr), ws, N(ws), root, 4) == 0;
  char rs[65];
  for (int l = 3, o = 0; l >= 0; l--, o += 16) snprintf(rs + o, 17, "%016llx", (unsigned long long)root[l]);
  printf("     state root: %s\n", rs);
  return ok ? 0 : 1;
}
