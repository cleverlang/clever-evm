// clever-evm's runner for execution-spec-tests state tests (tests/eest.py builds the lines).
// One test per line:
//   fork|env|accounts|tx|calldata|accesslist|blobhashes
//     env       coinbase,gaslimit,number,timestamp,prevrandao,basefee,blobbasefee (hex)
//     accounts  `;`-separated addr,balance,nonce,code,storage (storage `k:v.k:v` or `-`)
//     tx        type,gaslimit,create,nonce,sender,to,value,maxfee,prio,maxblobfee (hex)
//     accesslist `;`-separated addr:slot.slot or `-`; blobhashes `.`-separated or `-`
//     auths     `;`-separated chainid,address,nonce,yparity,r,s (hex) or `-` (EIP-7702)
// Prints `TX root logshash` (TX the clever_evm_transact result: 0 executed, 1.. invalid),
// `unsupported` or `host N`.
#include "clever_evm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  AT_W = 8 + 16 * 65536, ST_W = 8 + 16 * (1 << 19), TT_W = 8 + 16 * (1 << 21), CT_W = 8 + 8 * 8192,
  CA_B = 1 << 24, JA_W = 1 << 19, JR_W = 1 << 25, FS_W = 48 * 1030, SS_W = 1 << 22,
  MEM_B = 1 << 30, INB_B = 1 << 30, RD_B = 1 << 27, LOG_W = 24 * (1 << 18), LD_B = 1 << 25,
  REC_W = 9 * 70000, KB_B = 32 * 70000, VB_B = 140 * 70000, KO_W = 70001, FR_W = 4096, WS_B = 1 << 20
};

// authorizations a transaction may carry (EEST's test_many_delegations has 4,798)
#define AUTH_N 16384
static uint64_t *auth, *at, *st, *tt, *ct, *ja, *jr, *fs, *ss, *logs, stk[4096], env[4 * 4200], bh[4 * 256], txw[32],
    *al, out[16], *rec, *ko, *vo, fr[FR_W], root[4];
static uint8_t *ca, *mem, *inb, *rd, *ldata, *buf, *cdata, *kb, *vb, *ws, *lr;

static int hexval(int c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }
static size_t unhex(const char *s, size_t n, uint8_t *o) {
  if (n == 1 && s[0] == '-') return 0;
  for (size_t i = 0; i + 1 < n; i += 2) o[i / 2] = (uint8_t)(hexval(s[i]) << 4 | hexval(s[i + 1]));
  return n / 2;
}
static void word(const char *s, size_t n, uint64_t w[4]) {
  w[0] = w[1] = w[2] = w[3] = 0;
  if (n == 1 && s[0] == '-') return;
  for (size_t i = 0; i < n; i++) {
    uint64_t d = (uint64_t)hexval(s[i]);
    w[3] = (w[3] << 4) | (w[2] >> 60);
    w[2] = (w[2] << 4) | (w[1] >> 60);
    w[1] = (w[1] << 4) | (w[0] >> 60);
    w[0] = (w[0] << 4) | d;
  }
}
static void wordz(const char *s, uint64_t w[4]) { word(s, strlen(s), w); }
static int split(char *s, char sep, char **f, int max) {
  int n = 0;
  while (n < max) {
    f[n++] = s;
    char *c = strchr(s, sep);
    if (!c) break;
    *c = 0;
    s = c + 1;
  }
  return n;
}

// RLP helpers for the logs hash
static size_t rlp_hdr(uint8_t *o, size_t n, int list) {
  uint8_t base = list ? 0xc0 : 0x80;
  if (n < 56) { o[0] = (uint8_t)(base + n); return 1; }
  int ll = 0;
  for (size_t t = n; t; t >>= 8) ll++;
  o[0] = (uint8_t)(base + 55 + ll);
  for (int i = 0; i < ll; i++) o[1 + i] = (uint8_t)(n >> (8 * (ll - 1 - i)));
  return 1 + (size_t)ll;
}
static size_t rlp_str(uint8_t *o, const uint8_t *b, size_t n) {
  if (n == 1 && b[0] < 0x80) { o[0] = b[0]; return 1; }
  size_t h = rlp_hdr(o, n, 0);
  memcpy(o + h, b, n);
  return h + n;
}
static void be32(uint8_t *o, const uint64_t *w) {
  for (int l = 0; l < 4; l++)
    for (int j = 0; j < 8; j++) o[8 * l + j] = (uint8_t)(w[3 - l] >> (56 - 8 * j));
}
// keccak(rlp(logs)), logs = [[address, [topics], data] ...]
// one log's RLP is at most its data (LD_B in all) and 200 bytes; there are at most 2^18 logs
enum { LH_ITEM = LD_B + 256, LH_BODY = LD_B + 256 * (1 << 18) };
static void logs_hash(uint64_t n, uint64_t h[4]) {
  static uint8_t body[LH_BODY];
  size_t bl = 0;
  for (uint64_t i = 0; i < n; i++) {
    const uint64_t *l = logs + 24 * i;
    static uint8_t item[LH_ITEM];
    size_t il = 0;
    uint8_t a32[32];
    // the account: entry base -> address words at +2
    be32(a32, at + l[0] + 2);
    il += rlp_str(item + il, a32 + 12, 20);
    uint8_t tl[4 * 33];
    size_t tn = 0;
    for (uint64_t k = 0; k < l[1]; k++) {
      uint8_t t32[32];
      be32(t32, l + 4 + 4 * k);
      tn += rlp_str(tl + tn, t32, 32);
    }
    il += rlp_hdr(item + il, tn, 1);
    memcpy(item + il, tl, tn);
    il += tn;
    il += rlp_str(item + il, ldata + l[2], l[3]);
    size_t hh = rlp_hdr(body + bl, il, 1);
    bl += hh;
    memcpy(body + bl, item, il);
    bl += il;
  }
  static uint8_t all[LH_BODY + 16];
  size_t ah = rlp_hdr(all, bl, 1);
  memcpy(all + ah, body, bl);
  clever_evm_keccak256(all, ah + bl, h, 4);
}

static void puth(const uint64_t *w) { for (int l = 3; l >= 0; l--) printf("%016llx", (unsigned long long)w[l]); }

static void run_line(char *line) {
  line[strcspn(line, "\r\n")] = 0;
  char *part[8];
  if (split(line, '|', part, 8) < 8) { printf("host input\n"); return; }
  uint64_t fork = strtoull(part[0], NULL, 10);
  // tables sized for this test: the prestate plus what the gas can add (a new account
  // costs at least 2600 gas when cold, a new slot 2100, a new transient slot 100), at most
  // half full
  uint64_t gl;
  {
    char tmp[64];
    const char *g = strchr(part[3], ',');
    size_t n = g ? strcspn(g + 1, ",") : 0;
    if (n > 60) n = 60;
    memcpy(tmp, g ? g + 1 : "0", n);
    tmp[n] = 0;
    gl = strtoull(tmp, NULL, 16);
  }
  uint64_t items = 64;
  for (const char *c = part[2]; *c; c++) items += (*c == ';' || *c == '.' || *c == ':');
  uint64_t na = items + gl / 2000, nt = 64 + gl / 90;
  uint64_t ac = 64, sc = 64, tc = 64;
  while (ac < 2 * na && 8 + 16 * ac * 2 <= AT_W) ac *= 2;
  while (sc < 2 * na && 8 + 16 * sc * 2 <= ST_W) sc *= 2;
  while (tc < 2 * nt && 8 + 16 * tc * 2 <= TT_W) tc *= 2;
  uint64_t atw = 8 + 16 * ac, stw = 8 + 16 * sc, ttw = 8 + 16 * tc;
  clever_evm_table_init(at, atw);
  clever_evm_table_init(st, stw);
  clever_evm_table_init(tt, ttw);
  clever_evm_code_init(ct, CT_W);
  // env
  char *e[7];
  split(part[1], ',', e, 7);
  memset(env, 0, sizeof env);
  wordz(e[0], env + 4 * 5);    // COINBASE
  wordz(e[1], env + 4 * 9);    // GASLIMIT
  wordz(e[2], env + 4 * 7);    // NUMBER
  wordz(e[3], env + 4 * 6);    // TIMESTAMP
  wordz(e[4], env + 4 * 8);    // PREVRANDAO
  wordz(e[5], env + 4 * 11);   // BASEFEE
  wordz(e[6], env + 4 * 12);   // BLOBBASEFEE
  env[4 * 10] = 1;             // CHAINID
  // accounts
  for (char *a = strtok(part[2], ";"); a; a = strtok(NULL, ";")) {
    char *f[5];
    if (split(a, ',', f, 5) < 5) continue;
    uint64_t ad[4], bal[4];
    wordz(f[0], ad);
    wordz(f[1], bal);
    size_t cl = unhex(f[3], strlen(f[3]), buf);
    if (!clever_evm_account_put(at, atw, ct, CT_W, ca, CA_B, ja, JA_W, ad, 4, bal, 4, strtoull(f[2], NULL, 16), buf, cl)) {
      printf("host load\n");
      return;
    }
    if (strcmp(f[4], "-") != 0) {
      for (char *kv = f[4]; kv && *kv;) {
        char *dot = strchr(kv, '.');
        if (dot) *dot = 0;
        char *colon = strchr(kv, ':');
        *colon = 0;
        uint64_t k[4], v[4];
        wordz(kv, k);
        wordz(colon + 1, v);
        clever_evm_storage_put(at, atw, st, stw, ad, 4, k, 4, v, 4);
        kv = dot ? dot + 1 : NULL;
      }
    }
  }
  // tx
  char *t[10];
  split(part[3], ',', t, 10);
  memset(txw, 0, sizeof txw);
  txw[0] = strtoull(t[0], NULL, 16);
  txw[1] = strtoull(t[1], NULL, 16);
  txw[2] = strtoull(t[2], NULL, 16);
  txw[3] = strtoull(t[3], NULL, 16);
  wordz(t[4], txw + 4);
  wordz(t[5], txw + 8);
  wordz(t[6], txw + 12);
  wordz(t[7], txw + 16);
  wordz(t[8], txw + 20);
  wordz(t[9], txw + 24);
  size_t dl = unhex(part[4], strlen(part[4]), cdata);
  // access list
  uint64_t nal = 0, ap = 0;
  if (strcmp(part[5], "-") != 0) {
    for (char *a = strtok(part[5], ";"); a; a = strtok(NULL, ";")) {
      char *colon = strchr(a, ':');
      if (colon) *colon = 0;
      wordz(a, al + ap);
      uint64_t ns = 0, sp = ap + 5;
      if (colon && colon[1] && strcmp(colon + 1, "-") != 0) {
        char *s = colon + 1;
        for (;;) {
          char *dot = strchr(s, '.');
          if (dot) *dot = 0;
          wordz(s, al + sp);
          sp += 4;
          ns++;
          if (!dot) break;
          s = dot + 1;
        }
      }
      al[ap + 4] = ns;
      ap = sp;
      nal++;
    }
  }
  txw[29] = nal;
  // blob hashes
  uint64_t nb = 0;
  if (strcmp(part[6], "-") != 0) {
    char *s = part[6];
    for (;;) {
      char *dot = strchr(s, '.');
      if (dot) *dot = 0;
      wordz(s, env + 4 * (16 + nb));
      nb++;
      if (!dot) break;
      s = dot + 1;
    }
  }
  env[4 * 15] = nb;
  txw[28] = nb;
  uint64_t nau = 0;
  if (strcmp(part[7], "-") != 0) {
    for (char *a = strtok(part[7], ";"); a; a = strtok(NULL, ";")) {
      char *f[6];
      if (split(a, ',', f, 6) < 6) continue;
      if (nau >= AUTH_N) { printf("host input\n"); return; }
      for (int i = 0; i < 6; i++) wordz(f[i], auth + 24 * nau + 4 * i);
      nau++;
    }
  }
  txw[31] = nau;
  jr[0] = 0;
  uint64_t r = clever_evm_transact(fork, txw, 32, cdata, dl, al, ap, auth, nau * 24, env, sizeof env / 8, bh, 4 * 256, at, atw,
                                   st, stw, tt, ttw, ct, CT_W, ca, CA_B, ja, JA_W, jr, JR_W, fs, FS_W, ss, SS_W,
                                   stk, mem, MEM_B, inb, INB_B, rd, RD_B, logs, LOG_W, ldata, LD_B, out, 16);
  if (r == 64) {
    if (out[1] == 68) printf("unsupported\n"); else printf("host %llu\n", (unsigned long long)out[1]);
    return;
  }
  uint64_t s = clever_evm_state_root(at, atw, st, stw, ct, CT_W, rec, REC_W, kb, KB_B, vb, VB_B, ko, KO_W, vo,
                                     KO_W, fr, FR_W, ws, WS_B, root, 4);
  if (s != 0) { printf("host root %llu\n", (unsigned long long)s); return; }
  uint64_t lh[4];
  logs_hash(r == 0 ? out[5] : 0, lh);
  printf("%llu ", (unsigned long long)r);
  puth(root);
  printf(" ");
  puth(lh);
  printf("\n");
}

int main(void) {
  at = malloc(AT_W * 8); st = malloc(ST_W * 8); tt = malloc(TT_W * 8); ct = malloc(CT_W * 8);
  ja = malloc(JA_W * 8); jr = malloc(JR_W * 8); fs = malloc(FS_W * 8); ss = malloc(SS_W * 8);
  logs = malloc(LOG_W * 8); ca = malloc(CA_B); mem = malloc(MEM_B); inb = malloc(INB_B); rd = malloc(RD_B);
  ldata = malloc(LD_B); buf = malloc(1 << 24); cdata = malloc(1 << 24); al = malloc(8 << 20);
  rec = malloc(REC_W * 8); ko = malloc(KO_W * 8); vo = malloc(KO_W * 8); kb = malloc(KB_B); vb = malloc(VB_B);
  ws = malloc(WS_B); lr = malloc(1); auth = malloc(24 * 8 * AUTH_N);
  static char line[1 << 26];
  while (fgets(line, sizeof line, stdin)) { run_line(line); fflush(stdout); }
  return 0;
}
