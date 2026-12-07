#!/usr/bin/env bash
# Runs the pinned Clever compiler, deps/clever/clever (a build of cleverlang main at the commit
# deps/clever/COMMIT names: CleverLang 0.2.1 or later, which reads the src/ module layout of
# clever.toml + src/<module>/), or $CLEVER_BIN if set.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
export PATH="$HOME/.elan/bin:$PATH"
# `proof by lean:` proofs are audited (allowed axioms) by the toolchain's audit file
export CLEVER_PROOF_AUDIT="${CLEVER_PROOF_AUDIT:-$here/../cleverlang/tools/proof_audit.lean}"
bin=${CLEVER_BIN:-$here/deps/clever/clever}
[[ -x $bin ]] || { echo "tools/clever.sh: no compiler at $bin (link deps/clever/clever to a cleverlang build, or set CLEVER_BIN)" >&2; exit 2; }
exec "$bin" "$@"
