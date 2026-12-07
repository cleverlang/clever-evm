//! The evm2 1.0.0 benchmark baseline for clever-evm, in the protocol of ref/revm (revmref):
//!
//!   evm2ref tx < lines           one `class gas_used output logs` line per `ACCOUNTS|TX` line
//!   evm2ref txbench FILE ITERS   times ITERS transactions of the case in FILE; prints
//!                                `ns_per_tx gas_used status`
//!   evm2ref txbench-llvm FILE ITERS uses the same protocol with the LLVM runner.
//!                                   Available with the `llvm` Cargo feature.
//!
//! Lines are tests/txtest.py's format: ACCOUNTS `;`-separated `addr,balance,nonce,code,storage`
//! (storage `k:v.k:v` or `-`), TX `sender,to|-,value,gas,data` (hex; gas decimal); `P!` in
//! front selects Prague, otherwise Cancun. The block, the gas price (10) and the chain are
//! revmref's, so the three engines (clever-evm, revm, evm2) run the same transaction.
//!
//! Keccak: evm2's default build caches Keccak-256 results process-wide (see main); a repeated
//! transaction then finds its hashes instead of computing them.
//!
//! Timed scope, as revmref's: one `Evm` over the prestate, and per iteration `transact` then
//! `discard` (the state diff is dropped, so each iteration starts from the prestate). Jump
//! analysis is done when the code is loaded, outside the timed loop (as evm2's own benches do).
//!
//! It is built inside evm2's workspace (deps/evm2, its Cargo.lock and `bench` profile) by
//! ref/evm2/build.sh, which copies this file to crates/cli/examples/.

use alloy_consensus::{TxLegacy, transaction::Recovered};
use alloy_primitives::{Address, Bytes, TxKind, U256};
use evm2::{
    BaseEvmTypes, Evm, Precompiles, SpecId,
    bytecode::Bytecode,
    env::{BlockEnv, BlockEnvExt},
    ethereum::{RecoveredTxEnvelope, TxEnvelope, ethereum_tx_registry},
    evm::{AccountInfo, InMemoryDB},
};
use std::io::{BufRead, Write};
use std::time::Instant;

#[cfg(feature = "llvm")]
mod llvm {
    use super::*;
    use alloy_primitives::map::B256Map;
    use evm2::{InterpreterRunner, interpreter::{InstrStop, Interpreter}};
    use evm2_jit_context::{EvmCompilerFn, can_run_compiled};
    use evm2_jit_runtime::EvmCompiler;

    #[derive(Debug)]
    struct Runner(B256Map<EvmCompilerFn>);

    impl InterpreterRunner<BaseEvmTypes> for Runner {
        fn run<'frame, 'host>(
            &self,
            interpreter: &mut Interpreter<'frame, 'host, BaseEvmTypes>,
            host: &mut Evm<'host, BaseEvmTypes>,
        ) -> Option<InstrStop> {
            if !can_run_compiled(interpreter) {
                return None;
            }
            let func = self.0.get(&interpreter.original_bytecode_hash())?;
            interpreter.prepare_run(host);
            Some(unsafe { func.call_with_interpreter(interpreter) })
        }
    }

    pub(super) fn txbench(path: &str, iters: u64) {
        let line = std::fs::read_to_string(path).unwrap();
        let (spec, accs, txs) = split(line.trim());
        let mut compiler = EvmCompiler::new_llvm(false).unwrap();
        let mut functions = B256Map::default();
        for account in accs.split(';').filter(|s| !s.is_empty()) {
            let bytes = hexd(account.split(',').nth(3).unwrap());
            if bytes.is_empty() {
                continue;
            }
            let hash = alloy_primitives::keccak256(&bytes);
            if let alloy_primitives::map::Entry::Vacant(entry) = functions.entry(hash) {
                let name = format!("contract_{hash:x}");
                let func = unsafe { compiler.jit(&name, &bytes, spec) }.unwrap();
                entry.insert(func);
                compiler.clear_ir().unwrap();
            }
        }
        let mut evm = new_evm(spec, db_of(accs));
        evm.set_interpreter_runner(Runner(functions));
        time_transactions(&mut evm, &tx_of(txs), iters);
    }
}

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

fn db_of(accs: &str) -> InMemoryDB {
    let mut db = InMemoryDB::default();
    for a in accs.split(';').filter(|a| !a.is_empty()) {
        let f: Vec<&str> = a.split(',').collect();
        let bytecode = Bytecode::from_stored(Bytes::from(hexd(f[3])));
        let _ = bytecode.legacy_jump_table();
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
    db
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

/// `class gas_used output logs`, as revmref's `tx` mode prints the head of a transaction.
fn run_tx(line: &str) -> String {
    let (spec, accs, txs) = split(line);
    let mut evm = new_evm(spec, db_of(accs));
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
    let mut evm = new_evm(spec, db_of(accs));
    time_transactions(&mut evm, &tx, iters);
}

fn time_transactions(evm: &mut E, tx: &RecoveredTxEnvelope, iters: u64) {
    let (mut used, mut status) = (0u64, "");
    for _ in 0..(iters / 10).max(1) {
        let r = evm.transact(tx).unwrap().discard();
        std::hint::black_box(&r);
    }
    let c0 = counters();
    let t0 = Instant::now();
    for _ in 0..iters {
        let r = evm.transact(tx).unwrap().discard();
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
    println!("{:.1} {} {}", ns, used, status);
}

fn main() {
    // alloy-primitives' process-global Keccak cache (keccak-cache-global, on in evm2's default
    // features): 2^17 entries unless EVM2REF_KECCAK_CACHE gives another power of two. A small
    // one (256) makes a repeated transaction compute its hashes instead of finding them.
    // Keccak cache intentionally disabled (no keccak-cache-global feature)
    let args: Vec<String> = std::env::args().collect();
    match args.get(1).map(|s| s.as_str()) {
        Some("tx") => {
            let stdin = std::io::stdin();
            let mut out = std::io::BufWriter::new(std::io::stdout());
            for line in stdin.lock().lines() {
                let line = line.unwrap();
                if !line.trim().is_empty() {
                    writeln!(out, "{}", run_tx(line.trim())).unwrap();
                }
            }
        }
        Some("txbench") => txbench(&args[2], args[3].parse().unwrap()),
        #[cfg(feature = "llvm")]
        Some("txbench-llvm") => llvm::txbench(&args[2], args[3].parse().unwrap()),
        _ => {
            eprintln!("usage: evm2ref tx < lines | txbench FILE ITERS");
            #[cfg(feature = "llvm")]
            eprintln!("       evm2ref txbench-llvm FILE ITERS");
        }
    }
}
