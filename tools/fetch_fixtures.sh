#!/usr/bin/env bash
# deps/fixtures: the execution-spec-tests v5.4.0 stable fixtures (state tests for Cancun and
# Prague), checked against deps/fixtures/SHA256. Not in git.
set -euo pipefail
cd "$(dirname "$0")/../deps/fixtures"
mkdir -p dl v5.4.0
[[ -f dl/fixtures_stable.tar.gz ]] || curl -sSfL -o dl/fixtures_stable.tar.gz \
  https://github.com/ethereum/execution-spec-tests/releases/download/v5.4.0/fixtures_stable.tar.gz
shasum -a 256 -c SHA256
[[ -d v5.4.0/fixtures/state_tests ]] || tar -xzf dl/fixtures_stable.tar.gz -C v5.4.0
echo "fixtures: ok"
