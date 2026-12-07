//! evm2's LLVM JIT (crates/jit) as a benchmark baseline for clever-evm, in the protocol of
//! ref/evm2-nocache (evm2ref-nocache) and ref/revm (revmref):
//!
//!   evm2ref-jit-nocache tx < lines           one `class gas_used output logs` line per line
//!   evm2ref-jit-nocache txbench FILE ITERS   times ITERS transactions of the case in FILE;
//!                                            prints `ns_per_tx gas_used status`
//!
//! The block, the transaction (legacy, gas price 10, chain 1), the prestate and the timed scope
//! are ref/evm2-nocache's (src/main.rs there), line for line. The only difference is the
//! interpreter runner: every account's code is JIT-compiled with evm2's LLVM backend before
//! the warm-up (as evm2's own JIT bench, crates/cli/benches/evm/jit.rs, does: one function per
//! code hash, default compiler settings, gas metering on), and the EVM runs them through the
//! same `FixedJitRunner` as that bench: a frame whose code hash has a compiled function runs
//! it, any other frame falls back to the interpreter.
//!
//! Timed scope, as evm2ref-nocache's: one `Evm` over the prestate, ITERS/10 warm-up
//! transactions, then per timed iteration `transact` then `discard`. Compilation is outside it.
//!
//! Keccak: built WITHOUT alloy-primitives/keccak-cache-global (see Cargo.toml), as
//! ref/evm2-nocache.
//!
//! Environment:
//!   EVM2JIT_INTERP=1     no runner: evm2's interpreter, same binary and build flags
//!   EVM2JIT_COMPILE=executed   compile only the code hashes one interpreter dry run executes
//!                        (default `all`: every account with code, as evm2's bench;
//!                        `all+executed`: both, as bench/sota_bench.py's evm2-jit column)
//!   EVM2JIT_STATS=1      stderr: compile time, and after timing one more (untimed) transaction
//!                        with a counting runner: frames run compiled vs on the interpreter

use alloy_consensus::{TxLegacy, transaction::Recovered};
use alloy_primitives::{Address, B256, Bytes, TxKind, U256, map::B256Map};
use evm2::{
    BaseEvmTypes, Evm, InterpreterRunner, Precompiles, SpecId,
    bytecode::Bytecode,
    env::{BlockEnv, BlockEnvExt},
    ethereum::{RecoveredTxEnvelope, TxEnvelope, ethereum_tx_registry},
    evm::{AccountInfo, InMemoryDB},
    interpreter::{InstrStop, Interpreter},
};
use evm2_jit_context::{EvmCompilerFn, can_run_compiled};
use evm2_jit_llvm::EvmLlvmBackend;
use evm2_jit_runtime::EvmCompiler;
use std::io::{BufRead, Write};
use std::sync::{
    Arc, Mutex,
    atomic::{AtomicU64, Ordering::Relaxed},
};
use std::time::Instant;

const COINBASE: Address = Address::new([0x30; 20]);

fn hexd(s: &str) -> Vec<u8> {
    if s == "-" {
        return vec![];
    }
    (0..s.len() / 2).map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap()).collect()
}

fn hexe(b: &[u8]) -> String {
    if b.is_empty() {
        return "-".into();
    }
    b.iter().map(|x| format!("{:02x}", x)).collect()
}

fn word(s: &str) -> U256 {
    U256::from_str_radix(s, 16).unwrap()
}

fn addr(s: &str) -> Address {
    let b = hexd(s);
    let mut a = [0u8; 20];
    a[20 - b.len()..].copy_from_slice(&b);
    Address::new(a)
}

fn block() -> BlockEnv {
    BlockEnvExt {
        number: U256::from(19_000_000u64),
        beneficiary: COINBASE,
        timestamp: U256::from(1_710_000_000u64),
        gas_limit: U256::from(1u64 << 40),
        basefee: U256::from(7u64),
        difficulty: U256::ZERO,
        prevrandao: U256::from_be_bytes([0x55; 32]),
        blob_basefee: U256::from(1u64),
        ..BlockEnvExt::default()
    }
}

/// The prestate, and every account's code (hash cached) for the compiler.
fn db_of(accs: &str) -> (InMemoryDB, Vec<Bytecode>) {
    let mut db = InMemoryDB::default();
    let mut codes = vec![];
    for a in accs.split(';').filter(|a| !a.is_empty()) {
        let f: Vec<&str> = a.split(',').collect();
        let bytecode = Bytecode::from_stored(Bytes::from(hexd(f[3])));
        let _ = bytecode.legacy_jump_table();
        if !bytecode.is_empty() {
            let _ = bytecode.hash_slow();
            codes.push(bytecode.clone());
        }
        let mut info = AccountInfo::default().with_code(bytecode);
        info.balance = word(f[1]);
        info.nonce = f[2].parse().unwrap();
        db.insert_account_info(&addr(f[0]), info);
        if f[4] != "-" {
            for kv in f[4].split('.') {
                let (k, v) = kv.split_once(':').unwrap();
                db.insert_account_storage(&addr(f[0]), &word(k), &word(v));
            }
        }
    }
    (db, codes)
}

fn tx_of(t: &str) -> RecoveredTxEnvelope {
    let t: Vec<&str> = t.split(',').collect();
    let tx = TxLegacy {
        chain_id: Some(1),
        nonce: 0,
        gas_price: 10,
        gas_limit: t[3].parse().unwrap(),
        to: if t[1] == "-" { TxKind::Create } else { TxKind::Call(addr(t[1])) },
        value: word(t[2]),
        input: Bytes::from(hexd(t[4])),
    };
    Recovered::new_unchecked(TxEnvelope::Legacy(tx), addr(t[0]))
}

fn split(line: &str) -> (SpecId, &str, &str) {
    let (spec, line) = match line.strip_prefix("P!") {
        Some(rest) => (SpecId::PRAGUE, rest),
        None => (SpecId::CANCUN, line),
    };
    let (accs, txs) = line.split_once('|').unwrap();
    (spec, accs, txs)
}

type E = Evm<'static, BaseEvmTypes>;

fn new_evm(spec: SpecId, db: InMemoryDB) -> E {
    Evm::new(spec, block(), ethereum_tx_registry(spec), db, Precompiles::base(spec))
}

fn env_is(k: &str, v: &str) -> bool {
    std::env::var(k).is_ok_and(|x| x == v)
}

// ---------------------------------------------------------------------------------------------
// Runners

/// evm2's own benchmark runner (crates/cli/benches/evm/jit.rs, `FixedJitRunner`), verbatim.
#[derive(Clone, Debug)]
struct FixedJitRunner {
    functions: Arc<B256Map<EvmCompilerFn>>,
}

impl InterpreterRunner<BaseEvmTypes> for FixedJitRunner {
    fn run<'frame, 'host>(
        &self,
        interpreter: &mut Interpreter<'frame, 'host, BaseEvmTypes>,
        host: &mut Evm<'host, BaseEvmTypes>,
    ) -> Option<InstrStop> {
        if !can_run_compiled(interpreter) {
            return None;
        }
        let func = *self.functions.get(&interpreter.original_bytecode_hash())?;
        interpreter.prepare_run(host);
        Some(unsafe { func.call_with_interpreter(interpreter) })
    }
}

/// Frames by how they ran: compiled, or on the interpreter (empty code, no function for the
/// code hash, or more gas than compiled code takes).
#[derive(Debug, Default)]
struct Counts {
    jit: AtomicU64,
    interp_empty: AtomicU64,
    interp_missing: AtomicU64,
    interp_gas: AtomicU64,
}

impl Counts {
    fn line(&self) -> String {
        format!(
            "frames: {} compiled, {} interpreted (missing fn {}, gas > i64::MAX {}, empty code {})",
            self.jit.load(Relaxed),
            self.interp_missing.load(Relaxed) + self.interp_gas.load(Relaxed) + self.interp_empty.load(Relaxed),
            self.interp_missing.load(Relaxed),
            self.interp_gas.load(Relaxed),
            self.interp_empty.load(Relaxed),
        )
    }
}

/// `FixedJitRunner` plus counters; only for untimed verification transactions.
#[derive(Debug)]
struct CountingJitRunner {
    functions: Arc<B256Map<EvmCompilerFn>>,
    counts: Arc<Counts>,
}

impl InterpreterRunner<BaseEvmTypes> for CountingJitRunner {
    fn run<'frame, 'host>(
        &self,
        interpreter: &mut Interpreter<'frame, 'host, BaseEvmTypes>,
        host: &mut Evm<'host, BaseEvmTypes>,
    ) -> Option<InstrStop> {
        if !can_run_compiled(interpreter) {
            self.counts.interp_gas.fetch_add(1, Relaxed);
            return None;
        }
        if interpreter.original_bytecode_slice().is_empty() {
            self.counts.interp_empty.fetch_add(1, Relaxed);
            return None;
        }
        let Some(func) = self.functions.get(&interpreter.original_bytecode_hash()).copied() else {
            self.counts.interp_missing.fetch_add(1, Relaxed);
            return None;
        };
        self.counts.jit.fetch_add(1, Relaxed);
        interpreter.prepare_run(host);
        Some(unsafe { func.call_with_interpreter(interpreter) })
    }
}

/// Records the codes a transaction executes (prestate, init code and code it creates), by
/// hash; runs everything on the interpreter.
#[derive(Debug, Default)]
struct RecordingRunner {
    seen: Arc<Mutex<B256Map<Bytes>>>,
}

impl InterpreterRunner<BaseEvmTypes> for RecordingRunner {
    fn run<'frame, 'host>(
        &self,
        interpreter: &mut Interpreter<'frame, 'host, BaseEvmTypes>,
        _host: &mut Evm<'host, BaseEvmTypes>,
    ) -> Option<InstrStop> {
        if !interpreter.original_bytecode_slice().is_empty() {
            self.seen.lock().unwrap().insert(interpreter.original_bytecode_hash(), interpreter.original_bytecode());
        }
        None
    }
}

// ---------------------------------------------------------------------------------------------
// Compilation

/// One LLVM JIT compiler for the process (dropping it would free the compiled code) and the
/// functions compiled so far, by (code hash, spec).
struct Jit {
    compiler: EvmCompiler<EvmLlvmBackend>,
    by_spec: std::collections::HashMap<(B256, SpecId), EvmCompilerFn>,
}

impl Jit {
    fn new() -> Self {
        Self {
            compiler: EvmCompiler::new_llvm(false).expect("LLVM JIT compiler must initialize"),
            by_spec: Default::default(),
        }
    }

    /// Compiles, per EVM2JIT_COMPILE: `all` (default, as evm2's bench) every prestate code;
    /// `executed` only the codes a dry run of `tx` on the interpreter executes, created code
    /// and init code included; `all+executed` both. Returns the code-hash map for a runner.
    fn prepare(
        &mut self,
        spec: SpecId,
        db: &InMemoryDB,
        codes: &[Bytecode],
        tx: &RecoveredTxEnvelope,
    ) -> Arc<B256Map<EvmCompilerFn>> {
        let t0 = Instant::now();
        let mode = std::env::var("EVM2JIT_COMPILE").unwrap_or_else(|_| "all".into());
        assert!(["all", "executed", "all+executed"].contains(&mode.as_str()), "EVM2JIT_COMPILE={mode}?");
        let mut list: Vec<(B256, Bytes)> = vec![];
        if mode != "executed" {
            list.extend(codes.iter().map(|c| (c.hash_slow(), c.original_bytes())));
        }
        if mode != "all" {
            let rec = RecordingRunner::default();
            let seen = Arc::clone(&rec.seen);
            let mut evm = new_evm(spec, db.clone());
            evm.set_interpreter_runner(rec);
            let _ = evm.transact(tx).map(|x| x.discard());
            let mut s: Vec<(B256, Bytes)> = seen.lock().unwrap().iter().map(|(h, b)| (*h, b.clone())).collect();
            s.sort_by_key(|(h, _)| *h);
            list.extend(s);
        }
        let mut functions = B256Map::default();
        let (mut n, mut bytes) = (0usize, 0usize);
        for (hash, code) in &list {
            let hash = *hash;
            if functions.contains_key(&hash) {
                continue;
            }
            let func = match self.by_spec.get(&(hash, spec)) {
                Some(f) => *f,
                None => {
                    let name = format!("contract_{hash:x}_{spec:?}");
                    let f = unsafe { self.compiler.jit(&name, code, spec) }
                        .unwrap_or_else(|e| {
                            eprintln!("evm2-jit: compiling code {hash} ({} bytes) failed: {e:?}", code.len());
                            std::process::exit(1);
                        });
                    self.compiler.clear_ir().expect("JIT compiler IR must clear");
                    self.by_spec.insert((hash, spec), f);
                    n += 1;
                    bytes += code.len();
                    f
                }
            };
            functions.insert(hash, func);
        }
        if env_is("EVM2JIT_STATS", "1") {
            eprintln!(
                "evm2-jit: compiled {n} codes ({bytes} bytes) in {:.1} ms; {} functions mapped ({} prestate codes), EVM2JIT_COMPILE={mode}",
                t0.elapsed().as_secs_f64() * 1e3,
                functions.len(),
                codes.len(),
            );
        }
        Arc::new(functions)
    }
}

// ---------------------------------------------------------------------------------------------
// Modes

/// `class gas_used output logs`, as revmref's `tx` mode prints the head of a transaction.
fn run_tx(jit: &mut Jit, line: &str) -> String {
    let (spec, accs, txs) = split(line);
    let (db, codes) = db_of(accs);
    let interp = env_is("EVM2JIT_INTERP", "1");
    let counts = Arc::new(Counts::default());
    let mut evm = if interp {
        new_evm(spec, db)
    } else {
        // compile for the first transaction of the line (the chart lines hold one)
        let first = tx_of(txs.split('|').next().unwrap());
        let functions = jit.prepare(spec, &db, &codes, &first);
        let mut evm = new_evm(spec, db);
        evm.set_interpreter_runner(CountingJitRunner { functions, counts: Arc::clone(&counts) });
        evm
    };
    let mut heads = vec![];
    for t in txs.split('|') {
        let r = match evm.transact(&tx_of(t)) {
            Ok(x) => x.commit(),
            Err(e) => {
                heads.push(format!("invalid {:?}", e).replace(' ', "_"));
                continue;
            }
        };
        let gas = r.tx_gas_used();
        heads.push(if r.stop.is_success() {
            let mut ls = format!("{}", r.logs.len());
            for l in r.logs.iter() {
                let t: Vec<String> = l.data.topics().iter().map(|t| hexe(t.as_slice())).collect();
                ls += &format!(" {}/{}", if t.is_empty() { "-".into() } else { t.join(".") }, hexe(&l.data.data));
            }
            format!("ok {} {} {}", gas, hexe(&r.output), ls)
        } else if r.stop.is_revert() {
            format!("revert {} {} 0", gas, hexe(&r.output))
        } else {
            format!("halt {} - 0", gas)
        });
    }
    if env_is("EVM2JIT_STATS", "1") && !interp {
        eprintln!("evm2-jit: tx {}", counts.line());
    }
    heads.join(" ; ")
}

/// Retired instructions and cycles of this process so far (macOS proc_pid_rusage,
/// RUSAGE_INFO_V4: ri_instructions at byte 248, ri_cycles at 256), or None elsewhere.
#[cfg(target_os = "macos")]
fn counters() -> Option<(u64, u64)> {
    unsafe extern "C" {
        fn proc_pid_rusage(pid: i32, flavor: i32, buffer: *mut u64) -> i32;
        fn getpid() -> i32;
    }
    let mut b = [0u64; 37];
    (unsafe { proc_pid_rusage(getpid(), 4, b.as_mut_ptr()) } == 0).then(|| (b[31], b[32]))
}
#[cfg(not(target_os = "macos"))]
fn counters() -> Option<(u64, u64)> {
    None
}

fn txbench(path: &str, iters: u64) {
    let line = std::fs::read_to_string(path).unwrap();
    let (spec, accs, txs) = split(line.trim());
    let tx = tx_of(txs);
    let (db, codes) = db_of(accs);
    let interp = env_is("EVM2JIT_INTERP", "1");
    // compile before the warm-up and the timed loop (kept alive until the process exits)
    let mut jit = Jit::new();
    let functions = (!interp).then(|| jit.prepare(spec, &db, &codes, &tx));
    let mut evm = new_evm(spec, db);
    if let Some(functions) = &functions {
        evm.set_interpreter_runner(FixedJitRunner { functions: Arc::clone(functions) });
    }
    let (mut used, mut status) = (0u64, "");
    for _ in 0..(iters / 10).max(1) {
        let r = evm.transact(&tx).unwrap().discard();
        std::hint::black_box(&r);
    }
    let c0 = counters();
    let t0 = Instant::now();
    for _ in 0..iters {
        let r = evm.transact(&tx).unwrap().discard();
        used = r.tx_gas_used();
        status = if r.stop.is_success() { "ok" } else if r.stop.is_revert() { "revert" } else { "halt" };
        std::hint::black_box(&r);
    }
    let ns = t0.elapsed().as_nanos() as f64 / iters as f64;
    if let (Some((i0, k0)), Some((i1, k1))) = (c0, counters()) {
        if std::env::var_os("EVM2REF_COUNTERS").is_some() {
            eprintln!("per tx: {:.0} instructions, {:.0} cycles", (i1 - i0) as f64 / iters as f64, (k1 - k0) as f64 / iters as f64);
        }
    }
    // after timing: one more transaction through a counting runner (same function map)
    if env_is("EVM2JIT_STATS", "1") {
        if let Some(functions) = &functions {
            let counts = Arc::new(Counts::default());
            evm.set_interpreter_runner(CountingJitRunner { functions: Arc::clone(functions), counts: Arc::clone(&counts) });
            let r = evm.transact(&tx).unwrap().discard();
            eprintln!("evm2-jit: txbench {} (gas {})", counts.line(), r.tx_gas_used());
        } else {
            eprintln!("evm2-jit: EVM2JIT_INTERP=1, interpreter only");
        }
    }
    println!("{:.1} {} {}", ns, used, status);
}

fn main() {
    // Keccak cache intentionally disabled (no keccak-cache-global feature), as evm2ref-nocache.
    let args: Vec<String> = std::env::args().collect();
    match args.get(1).map(|s| s.as_str()) {
        Some("tx") => {
            let mut jit = Jit::new();
            let stdin = std::io::stdin();
            let mut out = std::io::BufWriter::new(std::io::stdout());
            for line in stdin.lock().lines() {
                let line = line.unwrap();
                if !line.trim().is_empty() {
                    writeln!(out, "{}", run_tx(&mut jit, line.trim())).unwrap();
                }
            }
        }
        Some("txbench") => txbench(&args[2], args[3].parse().unwrap()),
        _ => eprintln!("usage: evm2ref-jit-nocache tx < lines | txbench FILE ITERS"),
    }
}
