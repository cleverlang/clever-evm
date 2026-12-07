// clever-evm's side of the transaction-level differential test (tests/txtest.py; the format
// of ref/revm's `tx` mode): one `ACCOUNTS|TX` line in, one
// `class gas_used output logs | post` line out, post being the nonempty accounts sorted by
// address as `addr:balance:nonce:codehash:k=v.k=v`. `unsupported` when the engine reports
// ST_UNSUPPORTED (a precompile other than identity), `host N` / `invalid N` otherwise.
#include "clever_evm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  AT_W = 8 + 16 * 1024, ST_W = 8 + 16 * 8192, TT_W = 8 + 16 * 1024, CT_W = 8 + 8 * 4096,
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
static void putword(const uint64_t w[4]) {
  int started = 0;
  for (int l = 3; l >= 0; l--) {
    if (!started) {
      if (w[l] == 0 && l > 0) continue;
      printf("%llx", (unsigned long long)w[l]);
      started = 1;
    } else printf("%016llx", (unsigned long long)w[l]);
  }
}
static void puthex(const uint8_t *b, uint64_t n) {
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
static int cmp_addr(const void *x, const void *y) {
  const Ent *a = x, *b = y;
  for (int l = 3; l >= 0; l--) if (a->a[l] != b->a[l]) return a->a[l] < b->a[l] ? -1 : 1;
  return 0;
}
static int cmp_slot(const void *x, const void *y) {
  const uint64_t *a = *(const uint64_t *const *)x, *b = *(const uint64_t *const *)y;
  for (int l = 5; l >= 2; l--) if (a[l] != b[l]) return a[l] < b[l] ? -1 : 1;
  return 0;
}

static int rollback_mode;

// one transaction (`sender,to,value,gas,data`) on the loaded state; prints its head
static int run_tx(char *txs, uint64_t fork) {
  char *t[5];
  int n = 0;
  for (char *p = txs; n < 5; n++) {
    t[n] = p;
    char *c = strchr(p, ',');
    if (!c) { n++; break; }
    *c = 0;
    p = c + 1;
  }
  if (n < 5) { printf("invalid transaction fields"); return 1; }
  memset(txw, 0, sizeof txw);
  txw[0] = 0;
  txw[1] = strtoull(t[3], NULL, 10);
  txw[2] = strcmp(t[1], "-") == 0;
  word(t[0], strlen(t[0]), txw + 4);
  if (!txw[2]) word(t[1], strlen(t[1]), txw + 8);
  word(t[2], strlen(t[2]), txw + 12);
  txw[16] = 10;              // gas price
  txw[30] = 1;               // the oracle disables the nonce check
  size_t dl = unhex(t[4], strlen(t[4]), cdata);
  uint64_t r = 0;
  for (int pass = 0; pass < (rollback_mode ? 2 : 1); pass++) {
    if (pass == 1) clever_evm_rollback(at, AT_W, st, ST_W, tt, TT_W, jr, JR_W);
    r = clever_evm_transact(fork, txw, 32, cdata, dl, al, 0, al, 0, env, 4 * 64, bh, 4 * 256, at, AT_W, st, ST_W, tt, TT_W,
                            ct, CT_W, ca, CA_B, ja, JA_W, jr, JR_W, fs, FS_W, ss, SS_W, stk, mem, MEM_B,
                            inb, INB_B, rd, RD_B, logs, LOG_W, ldata, LD_B, out, 16);
  }
  if (r == 64) {
    if (out[1] == 68) printf("unsupported"); else printf("host %llu", (unsigned long long)out[1]);
    return 1;
  }
  if (r != 0) { printf("invalid %llu", (unsigned long long)r); return 0; }
  uint64_t s = out[1];
  if (s <= 1) {
    printf("ok %llu ", (unsigned long long)out[2]);
    puthex(rd, out[4]);
    printf(" %llu", (unsigned long long)out[5]);
    for (uint64_t i = 0; i < out[5]; i++) {
      const uint64_t *l = logs + 24 * i;
      printf(" ");
      if (l[1] == 0) printf("-");
      for (uint64_t k = 0; k < l[1]; k++) {
        if (k) printf(".");
        for (int q = 3; q >= 0; q--) printf("%016llx", (unsigned long long)l[4 + 4 * k + q]);
      }
      printf("/");
      puthex(ldata + l[2], l[3]);
    }
  } else if (s == 2) {
    printf("revert %llu ", (unsigned long long)out[2]);
    puthex(rd, out[4]);
    printf(" 0");
  } else {
    printf("halt %llu - 0", (unsigned long long)out[2]);
  }
  return 0;
}

static void run_line(char *line) {
  uint64_t fork = 0;
  if (line[0] == 'P' && line[1] == '!') { fork = 1; line += 2; }
  else if (line[0] == 'Q' && line[1] == '!') { fork = 2; line += 2; }
  char *bar = strchr(line, '|');
  if (!bar) return;
  *bar = 0;
  char *txs = bar + 1;
  txs[strcspn(txs, "\r\n")] = 0;
  clever_evm_table_init(at, AT_W);
  clever_evm_table_init(st, ST_W);
  clever_evm_table_init(tt, TT_W);
  clever_evm_code_init(ct, CT_W);
  for (char *a = strtok(line, ";"); a; a = strtok(NULL, ";")) {
    char *f[5];
    int n = 0;
    for (char *p = a; n < 5; n++) {
      f[n] = p;
      char *c = strchr(p, ',');
      if (!c) { n++; break; }
      *c = 0;
      p = c + 1;
    }
    if (n < 5) continue;
    uint64_t ad[4], bal[4];
    word(f[0], strlen(f[0]), ad);
    word(f[1], strlen(f[1]), bal);
    size_t cl = unhex(f[3], strlen(f[3]), buf);
    if (!clever_evm_account_put(at, AT_W, ct, CT_W, ca, CA_B, ja, JA_W, ad, 4, bal, 4, strtoull(f[2], NULL, 10), buf, cl)) {
      printf("host load\n");
      return;
    }
    if (strcmp(f[4], "-") != 0) {
      for (char *kv = f[4]; kv && *kv;) {
        char *dot = strchr(kv, '.');
        char *colon = strchr(kv, ':');
        size_t vn = dot ? (size_t)(dot - colon - 1) : strlen(colon + 1);
        uint64_t k[4], v[4];
        word(kv, (size_t)(colon - kv), k);
        word(colon + 1, vn, v);
        clever_evm_storage_put(at, AT_W, st, ST_W, ad, 4, k, 4, v, 4);
        kv = dot ? dot + 1 : NULL;
      }
    }
  }
  // the transactions, in order, on the same state
  int first = 1;
  for (char *tx = txs; tx;) {
    char *nb = strchr(tx, '|');
    if (nb) *nb = 0;
    if (!first) printf(" ; ");
    first = 0;
    if (run_tx(tx, fork)) { printf("\n"); return; }
    tx = nb ? nb + 1 : NULL;
  }
  printf(" |");
  // post state: existing nonempty accounts, sorted
  static Ent ents[1024];
  size_t ne = 0;
  for (uint64_t e = 0; e < at[0]; e++) {
    const uint64_t *p = at + 8 + 16 * e;
    if (!(p[0] & 1) || !(p[0] & 4)) continue;
    int empty = p[10] == 0 && !(p[6] | p[7] | p[8] | p[9]) && p[11] == 0;
    if (empty) continue;
    memcpy(ents[ne].a, p + 2, 32);
    ents[ne].e = p;
    ne++;
  }
  qsort(ents, ne, sizeof ents[0], cmp_addr);
  static const uint64_t *slots[8192];
  for (size_t i = 0; i < ne; i++) {
    const uint64_t *p = ents[i].e;
    uint64_t base = (uint64_t)(p - at);
    printf(" ");
    // the address: 20 bytes
    printf("%08llx%016llx%016llx:", (unsigned long long)p[4], (unsigned long long)p[3], (unsigned long long)p[2]);
    putword(p + 6);
    printf(":%llu:", (unsigned long long)p[10]);
    uint64_t id = p[11];
    if (id == 0) {
      printf("c5d2460186f7233c927e7db2dcc703c0e500b653ca82273b7bfad8045d85a470");
    } else {
      const uint64_t *c = ct + 8 + 8 * (id - 1);
      for (int q = 7; q >= 4; q--) printf("%016llx", (unsigned long long)c[q]);
    }
    printf(":");
    size_t ns = 0;
    for (uint64_t e = 0; e < st[0]; e++) {
      const uint64_t *q = st + 8 + 16 * e;
      if ((q[0] & 1) && q[1] == base && (q[6] | q[7] | q[8] | q[9])) slots[ns++] = q;
    }
    qsort(slots, ns, sizeof slots[0], cmp_slot);
    if (ns == 0) printf("-");
    for (size_t k = 0; k < ns; k++) {
      if (k) printf(".");
      putword(slots[k] + 2);
      printf("=");
      putword(slots[k] + 6);
    }
  }
  printf("\n");
}

int main(void) {
  at = malloc(AT_W * 8); st = malloc(ST_W * 8); tt = malloc(TT_W * 8); ct = malloc(CT_W * 8);
  ja = malloc(JA_W * 8); jr = malloc(JR_W * 8); fs = malloc(FS_W * 8); ss = malloc(SS_W * 8);
  logs = malloc(LOG_W * 8); ca = malloc(CA_B); mem = malloc(MEM_B); inb = malloc(INB_B); rd = malloc(RD_B);
  ldata = malloc(LD_B); buf = malloc(1 << 22); cdata = malloc(1 << 22);
  init_env();
  rollback_mode = getenv("CLEVER_TX_ROLLBACK") != NULL;
  static char line[1 << 23];
  while (fgets(line, sizeof line, stdin)) run_line(line);
  return 0;
}
