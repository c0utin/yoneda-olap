#!/usr/bin/env bash
set -euo pipefail
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
dir=$tmp/db
sql() {
    build/duckdb -unsigned -bail -list -noheader -c "LOAD './build/yoneda.duckdb_extension'; $1"
}
attach="ATTACH '$dir' AS y (TYPE yoneda, READ_ONLY);"
sql "COPY (VALUES ('phone'),('phone roof'),('')) TO '$dir' (FORMAT yoneda);"
[[ $(sql "$attach COPY (VALUES ('phone phone'),('roof')) TO '$dir' (FORMAT yoneda); SELECT count(*) FROM y.documents;") == 3 ]]
[[ $(wc -l < "$dir/CURRENT") == 4 ]]
cp "$dir/CURRENT" "$tmp/before"
if sql "COPY (VALUES ('bad'),(NULL)) TO '$dir' (FORMAT yoneda)" 2>"$tmp/error"; then exit 1; fi
grep -q 'cannot be NULL' "$tmp/error"
cmp "$tmp/before" "$dir/CURRENT"
build/yoneda learn "$dir" examples.txt
[[ $(sql "$attach SELECT list(id ORDER BY id) FROM yoneda_search('y','mobile');") == '[1, 2, 4]' ]]
rank="SELECT id,body,score FROM yoneda_rank('y','phone') ORDER BY score DESC,id;"
sql "$attach $rank" > "$tmp/ranked"
[[ $(cut -d'|' -f1 "$tmp/ranked" | paste -sd,) == 4,1,2 ]]
# N=5, df=3, dl=2, avgdl=1.2, tf=2. Duplicate query terms count once.
[[ $(sql "$attach SELECT abs(score - ln(6.0/3.5)*4.4/3.8)<1e-10 FROM yoneda_rank('y','phone phone') WHERE id=4;") == true ]]
build/yoneda compact "$dir"
[[ $(wc -l < "$dir/CURRENT") == 3 ]]
sql "$attach $rank" | cmp - "$tmp/ranked"
[[ $(sql "$attach SELECT list(id ORDER BY id) FROM yoneda_search('y','mobile');") == '[1, 2, 4]' ]]
[[ $(sql "$attach SELECT list(score ORDER BY id) FROM yoneda_votes('y','phone phone roof')") == '[1.0, 2.0, 1.0, 1.0]' ]]
# RM3 can reach a second document through a rare word in the initial result.
sql "COPY (SELECT CASE i WHEN 1 THEN 'seed bridge' WHEN 2 THEN 'bridge' ELSE 'neutral' END FROM range(1,21) t(i)) TO '$dir' (FORMAT yoneda);"
[[ $(sql "$attach SELECT list(id ORDER BY id) FROM yoneda_rank('y','seed',rm3=true)") == '[6, 7]' ]]
[[ $(sql "$attach SELECT list(id ORDER BY id) FROM yoneda_rank('y','seed',rm3=false)") == '[6]' ]]
echo 'SQL append, failure isolation, ranking and compaction passed'
