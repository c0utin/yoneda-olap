#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d /tmp/yoneda-proof.XXXXXXXX)
trap 'rm -rf "$tmp"' EXIT

release=lean-4.14.0-linux
lean=build/$release/bin/lean
if [[ ! -x $lean ]]; then
    curl -fLsS "https://github.com/leanprover/lean4/releases/download/v4.14.0/$release.tar.zst" -o "$tmp/lean.tar.zst"
    echo "320f18e7d58271d95fced740522b5a5ed41b85b2af5bf0e8ab9a8dbc380e450a  $tmp/lean.tar.zst" | sha256sum -c
    mkdir -p build
    tar -C build -xf "$tmp/lean.tar.zst"
fi
"$lean" --version
"$lean" -DwarningAsError=true verification/Yoneda.lean
"$lean" -DwarningAsError=true --run verification/Bitmap.lean "$tmp"
echo 'Lean models and bitmap oracle checked'

z3 --version
z3 -T:30 verification/guards.smt2 > "$tmp/results"
printf '%s\n' unsat unsat unsat unsat unsat unsat unsat unsat sat sat | diff -u - "$tmp/results"
echo 'Z3: 8 unsat, 2 expected sat counterexamples'

build/yoneda build "$tmp/index" "$tmp/docs" "$tmp/docs"
{
    echo "LOAD './build/yoneda.duckdb_extension';"
    echo "ATTACH '$tmp/index' AS y (TYPE yoneda, READ_ONLY);"
    cat "$tmp/cases.sql"
} | build/duckdb -init /dev/null -unsigned -bail -list -noheader > "$tmp/actual"
test "$(sort -u "$tmp/expected" | wc -l)" -eq 256
diff -u "$tmp/expected" "$tmp/actual"
echo 'DuckDB: 256 SQL result sets matched Lean (1,024 document decisions)'
