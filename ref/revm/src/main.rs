//! The revm 27.1.0 oracle and benchmark baseline for clever-evm.
//!
//!   revmref diff < cases      one result line per case line (format: tests/difftest.py)
//!   revmref bench CODE_HEX CALLDATA_HEX ITERS [STORAGE]
//!                             times ITERS transactions calling the code; prints
//!                             `ns_per_tx gas_used status`
//!
//! Case line: `code_hex calldata_hex exec_gas storage` where storage is `-` or
//! `k:v,k:v` (hex words). The transaction is a legacy call from CALLER to CONTRACT
//! with value 0, gas price 10, at the fixed block below (Cancun). Result line:
//! `class gas_used refund output_hex storage logs`, class one of ok/revert/halt, storage
//! the contract's slots after the transaction (`k:v` sorted, nonzero-changed only, `-`
//! when none), logs `n` then `topics/data` per log.

use revm::{
    context::{
        result::{ExecutionResult, Output},
        BlockEnv, CfgEnv, TxEnv,
    },
    context_interface::block::BlobExcessGasAndPrice,
    database::{CacheDB, EmptyDB},
    primitives::{hardfork::SpecId, Address, Bytes, TxKind, B256, U256},
    state::{AccountInfo, Bytecode},
    Context, ExecuteCommitEvm, ExecuteEvm, MainBuilder, MainContext,
};
use revm::database::AccountState;
use std::io::{BufRead, Write};
use std::time::Instant;

pub const CONTRACT: Address = Address::new([0x10; 20]);
pub const CALLER: Address = Address::new([0x20; 20]);
pub const COINBASE: Address = Address::new([0x30; 20]);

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

pub fn intrinsic(data: &[u8]) -> u64 {
    21000 + data.iter().map(|&b| if b == 0 { 4u64 } else { 16 }).sum::<u64>()
}

fn make_db(code: &[u8], storage: &str) -> CacheDB<EmptyDB> {
    let mut db = CacheDB::<EmptyDB>::default();
    let bc = Bytecode::new_raw(Bytes::copy_from_slice(code));
    db.insert_account_info(
        CONTRACT,
        AccountInfo { balance: U256::from(1234u64), nonce: 1, code_hash: bc.hash_slow(), code: Some(bc) },
    );
    db.insert_account_info(
        CALLER,
        AccountInfo { balance: U256::from(10u64).pow(U256::from(30u64)), nonce: 0, ..Default::default() },
    );
    if storage != "-" {
        for kv in storage.split(',') {
            let (k, v) = kv.split_once(':').unwrap();
            db.insert_account_storage(CONTRACT, word(k), word(v)).unwrap();
        }
    }
    db
}

fn block() -> BlockEnv {
    BlockEnv {
        number: U256::from(19_000_000u64),
        beneficiary: COINBASE,
        timestamp: U256::from(1_710_000_000u64),
        gas_limit: 1u64 << 40,
        basefee: 7,
        difficulty: U256::ZERO,
        prevrandao: Some(B256::from([0x55; 32])),
        blob_excess_gas_and_price: Some(BlobExcessGasAndPrice::new(0, 3338477)),
    }
}

fn tx(data: &[u8], gas: u64) -> TxEnv {
    TxEnv {
        caller: CALLER,
        gas_limit: gas,
        gas_price: 10,
        kind: TxKind::Call(CONTRACT),
        value: U256::ZERO,
        data: Bytes::copy_from_slice(data),
        nonce: 0,
        chain_id: Some(1),
        ..Default::default()
    }
}

fn cfg() -> CfgEnv {
    let mut c = CfgEnv::new_with_spec(SpecId::CANCUN);
    c.chain_id = 1;
    c.disable_nonce_check = true;
    c
}

fn run_case(line: &str) -> String {
    let f: Vec<&str> = line.split_whitespace().collect();
    let code = hexd(f[0]);
    let data = hexd(f[1]);
    let exec_gas: u64 = f[2].parse().unwrap();
    let storage = f.get(3).copied().unwrap_or("-");
    let db = make_db(&code, storage);
    let mut evm = Context::mainnet().with_db(db).with_block(block()).with_cfg(cfg()).build_mainnet();
    let r = match evm.transact(tx(&data, exec_gas + intrinsic(&data))) {
        Ok(r) => r,
        Err(e) => return format!("error {:?}", e).replace(' ', "_"),
    };
    let mut slots: Vec<(U256, U256)> = vec![];
    if let Some(acc) = r.state.get(&CONTRACT) {
        for (k, s) in acc.storage.iter() {
            if s.present_value != s.original_value {
                slots.push((*k, s.present_value));
            }
        }
    }
    slots.sort();
    let st = if slots.is_empty() {
        "-".to_string()
    } else {
        slots.iter().map(|(k, v)| format!("{:x}:{:x}", k, v)).collect::<Vec<_>>().join(",")
    };
    match r.result {
        ExecutionResult::Success { gas_used, gas_refunded, logs, output, .. } => {
            let out = match output {
                Output::Call(b) => b,
                Output::Create(b, _) => b,
            };
            let mut ls = format!("{}", logs.len());
            for l in logs.iter() {
                let t: Vec<String> = l.data.topics().iter().map(|t| hexe(t.as_slice())).collect();
                ls += &format!(" {}/{}", if t.is_empty() { "-".into() } else { t.join(".") }, hexe(&l.data.data));
            }
            format!("ok {} {} {} {} {}", gas_used, gas_refunded, hexe(&out), st, ls)
        }
        ExecutionResult::Revert { gas_used, output } => {
            format!("revert {} 0 {} - 0", gas_used, hexe(&output))
        }
        ExecutionResult::Halt { gas_used, reason } => {
            format!("halt {} 0 - - 0 #{:?}", gas_used, reason).replace(", ", ",")
        }
    }
}

fn addr(s: &str) -> Address {
    let b = hexd(s);
    let mut a = [0u8; 20];
    a[20 - b.len()..].copy_from_slice(&b);
    Address::new(a)
}

/// `tx` mode: `ACCOUNTS|TX`, ACCOUNTS `;`-separated `addr,balance,nonce,code,storage`
/// (storage `k:v.k:v` or `-`), TX `sender,to|-,value,gas,data` (hex; gas decimal). Prints
/// `class gas_used output logs | post` with post the nonempty accounts, sorted:
/// `addr:balance:nonce:codehash:k=v.k=v`.
fn run_tx(line: &str) -> String {
    // `P!` in front: Prague; more `|`-separated transactions run in order on the same state
    let (spec, line) = match line.strip_prefix("P!") {
        Some(rest) => (SpecId::PRAGUE, rest),
        None => (SpecId::CANCUN, line),
    };
    let (accs, txs_all) = line.split_once('|').unwrap();
    let mut db = CacheDB::<EmptyDB>::default();
    for a in accs.split(';').filter(|a| !a.is_empty()) {
        let f: Vec<&str> = a.split(',').collect();
        let bc = Bytecode::new_raw(Bytes::from(hexd(f[3])));
        db.insert_account_info(
            addr(f[0]),
            AccountInfo { balance: word(f[1]), nonce: f[2].parse().unwrap(), code_hash: bc.hash_slow(), code: Some(bc) },
        );
        if f[4] != "-" {
            for kv in f[4].split('.') {
                let (k, v) = kv.split_once(':').unwrap();
                db.insert_account_storage(addr(f[0]), word(k), word(v)).unwrap();
            }
        }
    }
    let mut c = cfg();
    c.spec = spec;
    let mut evm = Context::mainnet().with_db(db).with_block(block()).with_cfg(c).build_mainnet();
    let mut heads: Vec<String> = vec![];
    for txs in txs_all.split('|') {
    let t: Vec<&str> = txs.split(',').collect();
    let data = hexd(t[4]);
    let mut txe = tx(&data, t[3].parse().unwrap());
    txe.caller = addr(t[0]);
    txe.kind = if t[1] == "-" { TxKind::Create } else { TxKind::Call(addr(t[1])) };
    txe.value = word(t[2]);
    let r = match evm.transact_commit(txe) {
        Ok(r) => r,
        Err(e) => { heads.push(format!("invalid {:?}", e).replace(' ', "_")); continue }
    };
    let head = match r {
        ExecutionResult::Success { gas_used, logs, output, .. } => {
            let out = match output {
                Output::Call(b) => b,
                Output::Create(b, _) => b,
            };
            let mut ls = format!("{}", logs.len());
            for l in logs.iter() {
                let t: Vec<String> = l.data.topics().iter().map(|t| hexe(t.as_slice())).collect();
                ls += &format!(" {}/{}", if t.is_empty() { "-".into() } else { t.join(".") }, hexe(&l.data.data));
            }
            format!("ok {} {} {}", gas_used, hexe(&out), ls)
        }
        ExecutionResult::Revert { gas_used, output } => format!("revert {} {} 0", gas_used, hexe(&output)),
        ExecutionResult::Halt { gas_used, .. } => format!("halt {} - 0", gas_used),
    };
    heads.push(head);
    }
    let head = heads.join(" ; ");
    let db = &evm.ctx.journaled_state.database;
    let mut post: Vec<String> = vec![];
    let mut keys: Vec<&Address> = db.cache.accounts.keys().collect();
    keys.sort();
    for a in keys {
        let acc = &db.cache.accounts[a];
        if acc.account_state == AccountState::NotExisting || acc.info.is_empty() {
            continue;
        }
        let mut sl: Vec<(&U256, &U256)> = acc.storage.iter().filter(|(_, v)| !v.is_zero()).collect();
        sl.sort();
        let st: Vec<String> = sl.iter().map(|(k, v)| format!("{:x}={:x}", k, v)).collect();
        post.push(format!(
            "{}:{:x}:{}:{}:{}",
            hexe(a.as_slice()),
            acc.info.balance,
            acc.info.nonce,
            hexe(acc.info.code_hash.as_slice()),
            if st.is_empty() { "-".into() } else { st.join(".") }
        ));
    }
    format!("{} | {}", head, post.join(" "))
}

/// `txbench LINE_FILE ITERS`: times ITERS `transact` calls of the case in LINE_FILE (the
/// `tx` format) against the same CacheDB (state changes are discarded, as each iteration
/// starts from the prestate). Prints `ns_per_tx gas_used status`.
fn txbench(path: &str, iters: u64) {
    let line = std::fs::read_to_string(path).unwrap();
    let line = line.trim();
    let (spec, line) = match line.strip_prefix("P!") {
        Some(rest) => (SpecId::PRAGUE, rest),
        None => (SpecId::CANCUN, line),
    };
    let (accs, txs) = line.split_once('|').unwrap();
    let mut db = CacheDB::<EmptyDB>::default();
    for a in accs.split(';').filter(|a| !a.is_empty()) {
        let f: Vec<&str> = a.split(',').collect();
        let bc = Bytecode::new_raw(Bytes::from(hexd(f[3])));
        db.insert_account_info(
            addr(f[0]),
            AccountInfo { balance: word(f[1]), nonce: f[2].parse().unwrap(), code_hash: bc.hash_slow(), code: Some(bc) },
        );
        if f[4] != "-" {
            for kv in f[4].split('.') {
                let (k, v) = kv.split_once(':').unwrap();
                db.insert_account_storage(addr(f[0]), word(k), word(v)).unwrap();
            }
        }
    }
    let t: Vec<&str> = txs.split(',').collect();
    let data = hexd(t[4]);
    let gas: u64 = t[3].parse().unwrap();
    // the transaction is built once, outside the timed loop (as bench/c/txbench.c parses
    // its case once); each iteration passes a clone, since `transact` takes it by value
    let base_tx = {
        let mut txe = tx(&data, gas);
        txe.caller = addr(t[0]);
        txe.kind = if t[1] == "-" { TxKind::Create } else { TxKind::Call(addr(t[1])) };
        txe.value = word(t[2]);
        txe
    };
    let mut c = cfg();
    c.spec = spec;
    let mut evm = Context::mainnet().with_db(db).with_block(block()).with_cfg(c).build_mainnet();
    let mut used = 0u64;
    let mut status: &'static str = "";
    for _ in 0..(iters / 10).max(1) {
        let r = evm.transact(base_tx.clone()).unwrap();
        std::hint::black_box(&r);
    }
    let t0 = Instant::now();
    for _ in 0..iters {
        let r = evm.transact(base_tx.clone()).unwrap();
        used = r.result.gas_used();
        status = match r.result {
            ExecutionResult::Success { .. } => "ok",
            ExecutionResult::Revert { .. } => "revert",
            ExecutionResult::Halt { .. } => "halt",
        };
        std::hint::black_box(&r.state);
    }
    let ns = t0.elapsed().as_nanos() as f64 / iters as f64;
    println!("{:.1} {} {}", ns, used, status);
}

fn bench(code: &str, data: &str, iters: u64, storage: &str) {
    let code = hexd(code);
    let data = hexd(data);
    let db = make_db(&code, storage);
    let mut evm = Context::mainnet().with_db(db).with_block(block()).with_cfg(cfg()).build_mainnet();
    let gas = 30_000_000u64;
    let mut used = 0u64;
    let mut status = String::new();
    // warm up
    for _ in 0..(iters / 10).max(1) {
        let r = evm.transact(tx(&data, gas)).unwrap();
        std::hint::black_box(&r);
    }
    let t0 = Instant::now();
    for _ in 0..iters {
        let r = evm.transact(tx(&data, gas)).unwrap();
        used = r.result.gas_used();
        status = match r.result {
            ExecutionResult::Success { .. } => "ok".into(),
            ExecutionResult::Revert { .. } => "revert".into(),
            ExecutionResult::Halt { .. } => "halt".into(),
        };
        std::hint::black_box(&r.state);
    }
    let ns = t0.elapsed().as_nanos() as f64 / iters as f64;
    println!("{:.1} {} {}", ns, used, status);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    match args.get(1).map(|s| s.as_str()) {
        Some("diff") => {
            let stdin = std::io::stdin();
            let mut out = std::io::BufWriter::new(std::io::stdout());
            for line in stdin.lock().lines() {
                let line = line.unwrap();
                if line.trim().is_empty() {
                    continue;
                }
                writeln!(out, "{}", run_case(&line)).unwrap();
            }
        }
        Some("tx") => {
            let stdin = std::io::stdin();
            let mut out = std::io::BufWriter::new(std::io::stdout());
            for line in stdin.lock().lines() {
                let line = line.unwrap();
                if line.trim().is_empty() {
                    continue;
                }
                writeln!(out, "{}", run_tx(line.trim())).unwrap();
            }
        }
        Some("txbench") => txbench(&args[2], args[3].parse().unwrap()),
        Some("bench") => {
            let storage = args.get(5).map(|s| s.as_str()).unwrap_or("-");
            bench(&args[2], &args[3], args[4].parse().unwrap(), storage)
        }
        _ => eprintln!("usage: revmref diff | bench CODE DATA ITERS [STORAGE]"),
    }
}
