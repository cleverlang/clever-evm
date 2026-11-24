/* clever-evm inside clever-zkvm: runs one transaction (the dist smoke test's: PUSH1 1
 * PUSH1 2 ADD PUSH1 0 SSTORE, 43112 gas) with the engine compiled for RV32IM, then commits
 * the transaction result, the status, the gas used and the state root (8 words, least
 * significant first). The buffers are fixed regions of zero-initialised memory from
 * 0x10000000 (no segment: the zkVM's memory starts as zero). tools/build_rv32.sh builds it,
 * tools/run_rv32.sh runs it in clever-zkvm's RV32IM executor. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "zkvm.h"
#include "evm32.h"

#define R(i) ((void *)(uintptr_t)(0x10000000u + (uint32_t)(i) * 0x00100000u))
#define W(i) ((uint64_t *)R(i))
#define B(i) ((uint8_t *)R(i))
enum { T = 8 + 16 * 64, MB = 0x00100000 };

/* 64-bit division for the engine (RV32IM has 32-bit div only; -nostdlib has no libgcc) */
uint64_t __udivdi3(uint64_t n, uint64_t d) {
  if (d == 0) return ~(uint64_t)0;
  uint64_t q = 0, r = 0;
  for (int i = 63; i >= 0; i--) {
    r = (r << 1) | ((n >> i) & 1);
    if (r >= d) { r -= d; q |= (uint64_t)1 << i; }
  }
  return q;
}
uint64_t __umoddi3(uint64_t n, uint64_t d) { return d == 0 ? n : n - __udivdi3(n, d) * d; }

int main(void) {
  uint64_t *at = W(0), *st = W(1), *tt = W(2), *ct = W(3), *ja = W(4), *jr = W(5), *fs = W(6), *ss = W(7),
           *logs = W(8), *stk = W(9), *env = W(10), *bh = W(11), *tx = W(12), *out = W(13), *rec = W(14),
           *ko = W(15), *vo = W(16), *fr = W(17), *root = W(18), *al = W(19);
  uint8_t *ca = B(20), *mem = B(21), *inb = B(22), *rd = B(23), *ldata = B(24), *kb = B(25), *vb = B(26), *ws = B(27);
  clever_evm_table_init((uint8_t *)at, T);
  clever_evm_table_init((uint8_t *)st, T);
  clever_evm_table_init((uint8_t *)tt, T);
  clever_evm_code_init((uint8_t *)ct, 8 + 8 * 64);
  uint64_t c[4] = {0x1010101010101010ull, 0x1010101010101010ull, 0x10101010ull, 0};
  uint64_t s[4] = {0x2020202020202020ull, 0x2020202020202020ull, 0x20202020ull, 0};
  uint64_t zero[4] = {0}, rich[4] = {1000000000000000000ull, 0, 0, 0};
  static const uint8_t code[] = {0x60, 0x01, 0x60, 0x02, 0x01, 0x60, 0x00, 0x55};
  clever_evm_account_put((uint8_t *)at, T, (uint8_t *)ct, 8 + 8 * 64, ca, MB, (uint8_t *)ja, MB / 8,
                         (const uint8_t *)c, 4, (const uint8_t *)zero, 4, 1, code, sizeof code);
  clever_evm_account_put((uint8_t *)at, T, (uint8_t *)ct, 8 + 8 * 64, ca, MB, (uint8_t *)ja, MB / 8,
                         (const uint8_t *)s, 4, (const uint8_t *)rich, 4, 0, code, 0);
  env[4 * 9] = 30000000; env[4 * 10] = 1; env[4 * 11] = 7; env[4 * 12] = 1;
  env[4 * 5] = 0x3030303030303030ull; env[4 * 5 + 1] = 0x3030303030303030ull; env[4 * 5 + 2] = 0x30303030ull;
  tx[1] = 100000;
  for (int i = 0; i < 4; i++) { tx[4 + i] = s[i]; tx[8 + i] = c[i]; }
  tx[16] = 10;
  uint64_t r = clever_evm_transact(0, (const uint8_t *)tx, 32, inb, 0, (const uint8_t *)al, 0, (const uint8_t *)al, 0,
                                   (uint8_t *)env, 128, (const uint8_t *)bh, 1024, (uint8_t *)at, T, (uint8_t *)st, T,
                                   (uint8_t *)tt, T, (uint8_t *)ct, 8 + 8 * 64, ca, MB, (uint8_t *)ja, MB / 8,
                                   (uint8_t *)jr, MB / 8, (uint8_t *)fs, MB / 8, (uint8_t *)ss, MB / 8, (uint8_t *)stk,
                                   mem, MB, inb, MB, rd, MB, (uint8_t *)logs, MB / 8, ldata, MB, (uint8_t *)out, 16);
  uint64_t sr = clever_evm_state_root((uint8_t *)at, T, (const uint8_t *)st, T, (const uint8_t *)ct, 8 + 8 * 64,
                                      (uint8_t *)rec, MB / 8, kb, MB, vb, MB, (uint8_t *)ko, MB / 8, (uint8_t *)vo, MB / 8,
                                      (uint8_t *)fr, MB / 8, ws, MB, (uint8_t *)root, 4);
  zkvm_commit((uint32_t)r);
  zkvm_commit((uint32_t)out[1]);
  zkvm_commit((uint32_t)out[2]);
  zkvm_commit((uint32_t)sr);
  for (int i = 0; i < 4; i++) {
    zkvm_commit((uint32_t)root[i]);
    zkvm_commit((uint32_t)(root[i] >> 32));
  }
  return 0;
}
