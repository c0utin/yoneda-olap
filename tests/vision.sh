#!/usr/bin/env bash
set -euo pipefail
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# 16x16 RGB PNGs: red left of blue, then the same two halves swapped.
base64 -d > "$tmp/a.png" <<< 'iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAIAAACQkWg2AAAAHElEQVQoz2P8z4AdMDJgl2FiIBGMahjVMHQ0AAA1XQIfWjMXogAAAABJRU5ErkJggg=='
base64 -d > "$tmp/b.png" <<< 'iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAIAAACQkWg2AAAAH0lEQVQoz2NkYPjPgA38Z2DEKs7EQCIY1TCqYehoAAA1WwIfsCLxQQAAAABJRU5ErkJggg=='
printf '%s\n' "$tmp"/{a,b}.png | build/vision png > "$tmp/docs"
grep -q ' vleft0_48_3 ' "$tmp/docs"
grep -q ' vleft0_3_48 ' "$tmp/docs"
printf 'flag Ação\nflag reversed\n' > "$tmp/captions"
build/vision train "$tmp/captions" hist < "$tmp/docs" > "$tmp/baseline"
[[ ! -s $tmp/baseline ]]
build/vision train "$tmp/captions" < "$tmp/docs" > "$tmp/model"
[[ -z $(build/vision query 'flag unknown' < "$tmp/model") ]]
terms=$(build/vision query 'flag AÇÃO!' < "$tmp/model")
[[ $terms == *vleft0_48_3* ]]
echo > "$tmp/empty"
build/yoneda build "$tmp/images" "$tmp/docs" "$tmp/empty"
ids=$(build/duckdb -unsigned -bail -list -noheader -c "
    LOAD './build/yoneda.duckdb_extension';
    ATTACH '$tmp/images' AS imgs (TYPE yoneda, READ_ONLY);
    SELECT id FROM yoneda_search('imgs', '$terms', expand=false);")
[[ $ids == 1 ]]

# Fail closed on misaligned captions, wrong PNG format and truncated pixels.
echo flag > "$tmp/short"
if build/vision train "$tmp/short" < "$tmp/docs" 2>/dev/null; then exit 1; fi
if build/vision png <<< "$tmp/docs" 2>/dev/null; then exit 1; fi
if printf '\0\0\10\3\0\0\0\1\0\0\0\34\0\0\0\34' | build/vision idx 2>/dev/null; then exit 1; fi
echo 'Vision checks passed'
