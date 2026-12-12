#!/usr/bin/env bash
# Dependency-parsed frames (UDPipe plugin) versus adjacent-word frames.
set -euo pipefail
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# Adjacent-word frames give refund and reimbursement one shared frame ("a _ for"),
# below the two the learner requires. The parse adds the shared relations
# obj-of "requested" and nmod:for "phone", so only the parsed build links them.
printf '%s\n' 'The customer requested a refund for the phone.' \
    'The client requested a reimbursement for the phone.' > "$tmp/examples"
printf '%s\n' 'refund approved' 'reimbursement pending' 'phone repaired' > "$tmp/docs"

model() { echo "$1/$(sed -n 2p "$1/CURRENT")"; }
search() {
    build/duckdb -unsigned -bail -list -noheader -c "LOAD './build/yoneda.duckdb_extension';
        ATTACH '$1' AS y (TYPE yoneda, READ_ONLY);
        SELECT list(id ORDER BY id) FROM yoneda_search('y','$2');"
}

build/yoneda build "$tmp/plain" "$tmp/docs" "$tmp/examples"
[[ ! -s $(model "$tmp/plain")/aliases ]]
[[ ! -e $(model "$tmp/plain")/dependencies.conllu ]]
[[ $(search "$tmp/plain" refund) == '[1]' ]]

if YONEDA_UDPIPE=build build/yoneda build "$tmp/bad" "$tmp/docs" "$tmp/examples" 2>"$tmp/error"; then exit 1; fi
grep -q 'absolute' "$tmp/error"

YONEDA_UDPIPE=$PWD/build build/yoneda build "$tmp/parsed" "$tmp/docs" "$tmp/examples"
m=$(model "$tmp/parsed")
diff -u - "$m/aliases" <<< 'refund reimbursement 2 2'
# UDPipe's CoNLL-U output is kept for audit: 2 sentences, 9 tokens each.
[[ $(grep -c '^# sent_id' "$m/dependencies.conllu") == 2 ]]
[[ $(grep -cE '^[0-9]+\s' "$m/dependencies.conllu") == 18 ]]
grep -qP '^5\trefund\trefund\tNOUN\t.*\t3\tobj\t' "$m/dependencies.conllu"
# Every audit row is: word H0 H1 relative-H1 obstruction, with H0 = vertices - rank
# >= 1 and obstruction = relative-H1 - H1 >= 0.
awk 'NF != 5 || $2 < 1 || $5 != $4 - $3 || $5 < 0 { exit 1 }' "$m/cohomology"
[[ $(search "$tmp/parsed" refund) == '[1, 2]' ]]
[[ $(search "$tmp/parsed" 'reimbursement -pending') == '[1]' ]]
echo 'Dependency-parsed learning checks passed'
