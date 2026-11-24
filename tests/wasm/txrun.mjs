// The Wasm side of tests/txtest.py: the protocol of tests/c/txdriver.c over a clever_evm Wasm
// module. Reads `ACCOUNTS|TX` lines on stdin, prints `class gas output logs | post` lines.
// Buffers are laid out from __heap_base; 64 canary bytes after each must be unchanged
// after every transaction (a write outside a buffer prints `canary NAME`).
//
//   node --no-maglev tests/wasm/txrun.mjs MODULE.wasm < cases
import { readFileSync } from "node:fs";

const mod = new WebAssembly.Module(readFileSync(process.argv[2]));
const imports = {};
for (const imp of WebAssembly.Module.imports(mod)) {
  imports[imp.module] ??= {};
  imports[imp.module][imp.name] = () => { throw new Error(`import ${imp.name}`); };
}
const ex = new WebAssembly.Instance(mod, imports).exports;
const CANARY = 64;
let top = Math.ceil(Number(ex.__heap_base.value) / 64) * 64;
const bufs = {};
function alloc(name, bytes) {
  const at = top;
  top = Math.ceil((top + bytes + CANARY) / 64) * 64;
  bufs[name] = { at, bytes };
  return at;
}
const W = 8;
const AT_W = 8 + 16 * 1024, ST_W = 8 + 16 * 8192, TT_W = 8 + 16 * 1024, CT_W = 8 + 8 * 4096;
const A = {
  at: alloc("at", AT_W * W), st: alloc("st", ST_W * W), tt: alloc("tt", TT_W * W), ct: alloc("ct", CT_W * W),
  ca: alloc("ca", 1 << 22), ja: alloc("ja", (1 << 17) * W), jr: alloc("jr", (1 << 20) * W),
  fs: alloc("fs", 48 * 1030 * W), ss: alloc("ss", (1 << 20) * W), stk: alloc("stk", 4096 * W),
  mem: alloc("mem", 1 << 24), inb: alloc("inb", 1 << 24), rd: alloc("rd", 1 << 24),
  logs: alloc("logs", 24 * 4096 * W), ldata: alloc("ldata", 1 << 20), env: alloc("env", 4 * 64 * W),
  bh: alloc("bh", 4 * 256 * W), tx: alloc("tx", 32 * W), al: alloc("al", 64), out: alloc("out", 16 * W),
  buf: alloc("buf", 1 << 20), cdata: alloc("cdata", 1 << 20), w1: alloc("w1", 32), w2: alloc("w2", 32),
  w3: alloc("w3", 32),
};
{
  const need = Math.ceil(top / 65536) - ex.memory.buffer.byteLength / 65536;
  if (need > 0) ex.memory.grow(need);
}
const u8 = () => new Uint8Array(ex.memory.buffer);
const u64 = () => new BigUint64Array(ex.memory.buffer);
function canaries() {
  const m = u8();
  for (const b of Object.values(bufs)) m.fill(0xA5, b.at + b.bytes, b.at + b.bytes + CANARY);
}
function checkCanaries() {
  const m = u8();
  for (const [n, b] of Object.entries(bufs)) {
    for (let i = 0; i < CANARY; i++) if (m[b.at + b.bytes + i] !== 0xA5) return n;
  }
  return null;
}
const B = (x) => BigInt(x);
function unhex(s, at) {
  if (s === "-") return 0;
  const m = u8();
  for (let i = 0; i < s.length / 2; i++) m[at + i] = parseInt(s.substr(2 * i, 2), 16);
  return s.length / 2;
}
function wordAt(s, at) {
  // a hex word into 4 little-endian limbs at byte address `at`
  let v = s === "-" ? 0n : BigInt("0x" + (s || "0"));
  const m = u64();
  for (let l = 0; l < 4; l++) { m[at / 8 + l] = v & 0xffffffffffffffffn; v >>= 64n; }
}
function hexWord(limbs) {
  let v = 0n;
  for (let l = 3; l >= 0; l--) v = (v << 64n) | limbs[l];
  return v.toString(16);
}
function hexBytes(at, n) {
  if (n === 0) return "-";
  const m = u8();
  let s = "";
  for (let i = 0; i < n; i++) s += m[at + i].toString(16).padStart(2, "0");
  return s;
}
function initEnv() {
  const e = A.env / 8, m = u64();
  for (let i = 0; i < 4 * 64; i++) m[e + i] = 0n;
  const set = (i, v) => { let x = v; for (let l = 0; l < 4; l++) { m[e + 4 * i + l] = x & 0xffffffffffffffffn; x >>= 64n; } };
  set(5, BigInt("0x" + "30".repeat(20)));
  set(4, 10n); set(6, 1710000000n); set(7, 19000000n);
  set(8, BigInt("0x" + "55".repeat(32))); set(9, 1n << 40n); set(10, 1n); set(11, 7n); set(12, 1n);
}

const ROLLBACK = !!process.env.CLEVER_TX_ROLLBACK;

function runTx(txs, fork) {
  const t = txs.split(",");
  const m = u64(), tw = A.tx / 8;
  for (let i = 0; i < 32; i++) m[tw + i] = 0n;
  m[tw + 1] = BigInt(t[3]);
  m[tw + 2] = t[1] === "-" ? 1n : 0n;
  wordAt(t[0], A.tx + 4 * 8);
  if (t[1] !== "-") wordAt(t[1], A.tx + 8 * 8);
  wordAt(t[2], A.tx + 12 * 8);
  m[tw + 16] = 10n;
  m[tw + 30] = 1n;
  const dl = unhex(t[4], A.cdata);
  u64()[A.jr / 8] = 0n;
  canaries();
  let r = 0n;
  for (let pass = 0; pass < (ROLLBACK ? 2 : 1); pass++) {
  if (pass === 1) ex.clever_evm_rollback(A.at, B(AT_W), A.st, B(ST_W), A.tt, B(TT_W), A.jr, B(1 << 20));
  r = BigInt.asUintN(64, ex.clever_evm_transact(fork, A.tx, 32n, A.cdata, B(dl), A.al, 0n, A.al, 0n, A.env, 256n, A.bh, 1024n,
    A.at, B(AT_W), A.st, B(ST_W), A.tt, B(TT_W), A.ct, B(CT_W), A.ca, B(1 << 22), A.ja, B(1 << 17), A.jr, B(1 << 20),
    A.fs, B(48 * 1030), A.ss, B(1 << 20), A.stk, A.mem, B(1 << 24), A.inb, B(1 << 24), A.rd, B(1 << 24),
    A.logs, B(24 * 4096), A.ldata, B(1 << 20), A.out, 16n));
  }
  const bad = checkCanaries();
  if (bad) return { text: `canary ${bad}`, stop: true };
  const o = u64().subarray(A.out / 8, A.out / 8 + 16);
  if (r === 64n) return { text: o[1] === 68n ? "unsupported" : `host ${o[1]}`, stop: true };
  if (r !== 0n) return { text: `invalid ${r}`, stop: false };
  const s = o[1];
  let head;
  if (s <= 1n) {
    head = `ok ${o[2]} ${hexBytes(A.rd, Number(o[4]))} ${o[5]}`;
    const lg = u64();
    for (let i = 0; i < Number(o[5]); i++) {
      const l = A.logs / 8 + 24 * i;
      const nt = Number(lg[l + 1]);
      const topics = [];
      for (let k = 0; k < nt; k++) {
        let x = "";
        for (let q = 3; q >= 0; q--) x += lg[l + 4 + 4 * k + q].toString(16).padStart(16, "0");
        topics.push(x);
      }
      head += ` ${topics.length ? topics.join(".") : "-"}/${hexBytes(A.ldata + Number(lg[l + 2]), Number(lg[l + 3]))}`;
    }
  } else if (s === 2n) {
    head = `revert ${o[2]} ${hexBytes(A.rd, Number(o[4]))} 0`;
  } else {
    head = `halt ${o[2]} - 0`;
  }
  return { text: head, stop: false };
}

function runLine(line0) {
  let fork = 0n;
  let line = line0;
  if (line.startsWith("P!")) { fork = 1n; line = line.slice(2); }
  const parts = line.split("|");
  const accs = parts[0];
  ex.clever_evm_table_init(A.at, B(AT_W));
  ex.clever_evm_table_init(A.st, B(ST_W));
  ex.clever_evm_table_init(A.tt, B(TT_W));
  ex.clever_evm_code_init(A.ct, B(CT_W));
  for (const a of accs.split(";")) {
    if (!a) continue;
    const f = a.split(",");
    wordAt(f[0], A.w1);
    wordAt(f[1], A.w2);
    const cl = unhex(f[3], A.buf);
    if (!ex.clever_evm_account_put(A.at, B(AT_W), A.ct, B(CT_W), A.ca, B(1 << 22), A.ja, B(1 << 17), A.w1, 4n, A.w2, 4n,
                                   BigInt(f[2]), A.buf, B(cl))) return "host load";
    if (f[4] !== "-") {
      for (const kv of f[4].split(".")) {
        const [k, v] = kv.split(":");
        wordAt(k, A.w2);
        wordAt(v, A.w3);
        ex.clever_evm_storage_put(A.at, B(AT_W), A.st, B(ST_W), A.w1, 4n, A.w2, 4n, A.w3, 4n);
      }
    }
  }
  const heads = [];
  initEnv();
  for (const txs of parts.slice(1)) {
    const h = runTx(txs, fork);
    heads.push(h.text);
    if (h.stop) return heads.join(" ; ");
  }
  const head = heads.join(" ; ");
  // the post state
  const q = u64();
  const at = A.at / 8, st = A.st / 8, ct = A.ct / 8;
  const ents = [];
  for (let e = 0; e < Number(q[at]); e++) {
    const p = at + 8 + 16 * e;
    if (!(q[p] & 1n) || !(q[p] & 4n)) continue;
    const empty = q[p + 10] === 0n && (q[p + 6] | q[p + 7] | q[p + 8] | q[p + 9]) === 0n && q[p + 11] === 0n;
    if (empty) continue;
    ents.push(p);
  }
  const key = (p) => (q[p + 5] << 192n) | (q[p + 4] << 128n) | (q[p + 3] << 64n) | q[p + 2];
  ents.sort((a, b) => (key(a) < key(b) ? -1 : key(a) > key(b) ? 1 : 0));
  const post = [];
  for (const p of ents) {
    const base = BigInt(p - at);
    const addr = key(p).toString(16).padStart(40, "0");
    const bal = hexWord([q[p + 6], q[p + 7], q[p + 8], q[p + 9]]);
    const id = Number(q[p + 11]);
    let ch = "c5d2460186f7233c927e7db2dcc703c0e500b653ca82273b7bfad8045d85a470";
    if (id) {
      const c = ct + 8 + 8 * (id - 1);
      ch = "";
      for (let w = 7; w >= 4; w--) ch += q[c + w].toString(16).padStart(16, "0");
    }
    const slots = [];
    for (let e = 0; e < Number(q[st]); e++) {
      const s2 = st + 8 + 16 * e;
      if ((q[s2] & 1n) && q[s2 + 1] === base && (q[s2 + 6] | q[s2 + 7] | q[s2 + 8] | q[s2 + 9]) !== 0n) {
        slots.push([(q[s2 + 5] << 192n) | (q[s2 + 4] << 128n) | (q[s2 + 3] << 64n) | q[s2 + 2],
                    hexWord([q[s2 + 6], q[s2 + 7], q[s2 + 8], q[s2 + 9]])]);
      }
    }
    slots.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
    const sl = slots.length ? slots.map(([k, v]) => `${k.toString(16)}=${v}`).join(".") : "-";
    post.push(`${addr}:${bal}:${q[p + 10]}:${ch}:${sl}`);
  }
  return `${head} |${post.map((x) => " " + x).join("")}`;
}

const input = readFileSync(0, "utf8").split("\n");
const lines = [];
for (const l of input) if (l.trim()) lines.push(runLine(l.trim()));
process.stdout.write(lines.join("\n") + "\n");
