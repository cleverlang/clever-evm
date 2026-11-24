//! RLP and Merkle Patricia Trie oracle and baseline for clever-evm: alloy-rlp 0.3 and
//! alloy-trie 0.9 (the `HashBuilder` reth-trie computes state roots with).
//!
//!   trieref rlp < lines         per hex line: `ok` (exactly one canonical item) or `bad`
//!   trieref mpt < lines         per line `k:v,k:v,...` (hex, keys sorted): the root, hex
//!   trieref mptbench N ITERS    root of N pairs keccak(i) -> rlp(i + 1); prints
//!                               `ns_per_root root_hex`
use alloy_primitives::{keccak256, B256};
use alloy_rlp::{Encodable, Header};
use alloy_trie::{HashBuilder, Nibbles};
use std::io::{BufRead, Write};
use std::time::Instant;

fn hexd(s: &str) -> Vec<u8> {
    if s == "-" {
        return vec![];
    }
    (0..s.len() / 2).map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap()).collect()
}

fn hexe(b: &[u8]) -> String {
    b.iter().map(|x| format!("{:02x}", x)).collect()
}

// one canonical item, every nested list canonical, at most 64 levels
fn item(buf: &mut &[u8], depth: usize) -> bool {
    if depth > 64 {
        return false;
    }
    let h = match Header::decode(buf) {
        Ok(h) => h,
        Err(_) => return false,
    };
    let (payload, rest) = buf.split_at(h.payload_length);
    *buf = rest;
    if h.list {
        let mut p = payload;
        while !p.is_empty() {
            if !item(&mut p, depth + 1) {
                return false;
            }
        }
    }
    true
}

fn rlp_ok(b: &[u8]) -> bool {
    let mut buf = b;
    item(&mut buf, 1) && buf.is_empty()
}

fn root(pairs: &[(Vec<u8>, Vec<u8>)]) -> B256 {
    let mut hb = HashBuilder::default();
    for (k, v) in pairs {
        hb.add_leaf(Nibbles::unpack(k), v);
    }
    hb.root()
}

fn bench_pairs(n: usize) -> Vec<(Vec<u8>, Vec<u8>)> {
    let mut v: Vec<(Vec<u8>, Vec<u8>)> = (0..n as u64)
        .map(|i| {
            let mut val = vec![];
            (i + 1).encode(&mut val);
            (keccak256(i.to_be_bytes()).to_vec(), val)
        })
        .collect();
    v.sort();
    v
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let stdin = std::io::stdin();
    let mut out = std::io::BufWriter::new(std::io::stdout());
    match args.get(1).map(|s| s.as_str()) {
        Some("rlp") => {
            for line in stdin.lock().lines() {
                let l = line.unwrap();
                writeln!(out, "{}", if rlp_ok(&hexd(l.trim())) { "ok" } else { "bad" }).unwrap();
            }
        }
        Some("mpt") => {
            for line in stdin.lock().lines() {
                let l = line.unwrap();
                let l = l.trim();
                let pairs: Vec<(Vec<u8>, Vec<u8>)> = if l == "-" {
                    vec![]
                } else {
                    l.split(',')
                        .map(|kv| {
                            let (k, v) = kv.split_once(':').unwrap();
                            (hexd(k), hexd(v))
                        })
                        .collect()
                };
                writeln!(out, "{}", hexe(root(&pairs).as_slice())).unwrap();
            }
        }
        Some("mptbench") => {
            let n: usize = args[2].parse().unwrap();
            let iters: u64 = args[3].parse().unwrap();
            let pairs = bench_pairs(n);
            let mut r = root(&pairs);
            let t0 = Instant::now();
            for _ in 0..iters {
                r = std::hint::black_box(root(std::hint::black_box(&pairs)));
            }
            let ns = t0.elapsed().as_nanos() as f64 / iters as f64;
            println!("{:.1} {}", ns, hexe(r.as_slice()));
        }
        _ => eprintln!("usage: trieref rlp | mpt | mptbench N ITERS"),
    }
}
