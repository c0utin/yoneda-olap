#!/usr/bin/env bash
set -euo pipefail
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
index=$tmp/support

sql() {
    build/duckdb -unsigned -bail -list -noheader -c "
        LOAD './build/yoneda.duckdb_extension';
        ATTACH '$index' AS y (TYPE yoneda, READ_ONLY);
        $1"
}

expect() {
    local actual
    actual=$(sql "$1")
    if [[ $actual != "$2" ]]; then
        printf 'Query: %s\nExpected: %s\nGot: %s\n' "$1" "$2" "$actual" >&2
        exit 1
    fi
}

head -n 7 examples.txt > "$tmp/partial"
build/yoneda build "$index" tickets.txt "$tmp/partial"
expect "SELECT type, readonly FROM duckdb_databases() WHERE database_name='y'" 'yoneda|true'
expect "SELECT list(id ORDER BY id) FROM yoneda_search('y','mobile reimbursement')" '[8]'
sha256sum "$index"/part-*/{lexicon,postings,offsets,documents,lengths} > "$tmp/digests"
build/yoneda learn "$index" examples.txt
sha256sum -c "$tmp/digests"
expect "SELECT id FROM yoneda_search('y','active subscription')" 6
expect "SELECT shared_frames,total_frames FROM y.aliases WHERE term='refund'" '3|4'
expect "SELECT count(*) FROM y.documents" 8
expect "SELECT count(*) FROM yoneda_search('y','mobile reimbursement', expand=false)" 0
expect "SELECT list(id ORDER BY id) FROM yoneda_search('y','Mobile reimbursement')" '[1, 8]'
expect "SELECT body FROM yoneda_search('y','mobile reimbursement') WHERE id=1" 'Refund missing in the phone app.'
expect "SELECT count(*) FROM yoneda_search('y','unknown mobile')" 0
expect "SELECT count(*) FROM yoneda_search('y','')" 0
expect "SELECT list(id ORDER BY id) FROM yoneda_search('y','refund -desktop | payment -mobile',expand=false)" '[1, 8]'
expect "SELECT list(id ORDER BY id) FROM y.documents WHERE yoneda_match('y',id,'mobile reimbursement') AND id<8" '[1]'
expect "SELECT list(id ORDER BY id) FROM y.documents WHERE yoneda_match('y',id,'mobile reimbursement') OR id=7" '[1, 7, 8]'
sql "EXPLAIN SELECT body FROM y.documents WHERE yoneda_match('y',id,'mobile reimbursement')" | grep -q 'Yoneda bitmap'
expect "SELECT count(*) FROM yoneda_rank('y','reimbursement',expand=false)" 0
expect "SELECT count(*) FROM yoneda_rank('y','reimbursement',k=2)" 2
expect "SELECT count(*) FROM yoneda_rank('y','reimbursement',k=0)" 0
if sql 'CREATE TABLE y.bad(i INT)' 2>"$tmp/error"; then exit 1; fi
grep -q 'read-only mode' "$tmp/error"

# Require all three cross-pairs before merging and block asymmetric co-occurrence.
printf '%s\n' 'in alpha a' 'in alpha b' 'in beta a' 'in beta b' 'in beta c' \
    'in gamma b' 'in gamma c' 'a rare x' 'a rare y' 'a common x' 'a common y' \
    'rare and common' > "$tmp/bridge"
for i in {1..20}; do echo common; done >> "$tmp/bridge"
build/yoneda learn "$index" "$tmp/bridge"
expect 'FROM y.aliases' 'alpha|beta|2|3'

# Cross DuckDB vector and Roaring container boundaries with asymmetric inputs.
index=$tmp/large
awk 'BEGIN {for (i=1;i<=100000;i++) print (i%3 ? "desktop" : "phone"), (i%5 ? "store" : "refund"), "Ação"}' > "$tmp/docs"
build/yoneda build "$index" "$tmp/docs" examples.txt
expect "SELECT count(*), min(id), max(id), sum(id) FROM yoneda_search('y','mobile reimbursement AÇÃO')" '6666|15|99990|333316665'
expect "SELECT count(*) FROM (SELECT id FROM yoneda_search('y','mobile reimbursement') EXCEPT ALL SELECT id FROM y.documents WHERE body='phone refund Ação')" 0
expect "SELECT count(*) FROM yoneda_search('y','ação')" 100000
truncate -s 0 "$index"/part-*/documents
expect "SELECT count(id) FROM yoneda_search('y','mobile reimbursement')" 6666
if sql "SELECT body FROM yoneda_search('y','mobile reimbursement')" 2>"$tmp/error"; then exit 1; fi
grep -q 'Invalid document offsets' "$tmp/error"
echo 'Yoneda integration checks passed'
