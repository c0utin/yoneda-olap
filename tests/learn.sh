#!/usr/bin/env bash
set -euo pipefail
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
index=$tmp/index

yoneda() {
    build/yoneda "$@"
    model=$index/$(sed -n '2p' "$index/CURRENT")
    [[ -f $model/aliases && -f $model/senses && -f $model/appositions ]]
}

cat > "$tmp/evidence" <<'EOF'
river bank erodes
muddy bank floods
river shore erodes
muddy shore floods
central bank lends
central bank invests
central lender lends
central lender invests
The coronary heart disease (CHD) cohort.
CHD (coronary heart disease)
Risk of high blood pressure (xyz)
BMI (body mass index)
EOF
printf '%s\n' 'river bank' 'central bank' 'river shore' 'central lender' 'coronary heart disease' 'CHD' 'heart disease coronary' > "$tmp/docs"
yoneda build "$index" "$tmp/docs" "$tmp/evidence"
query() {
    build/duckdb -unsigned -bail -list -noheader -c "LOAD './build/yoneda.duckdb_extension';
        ATTACH '$index' AS y (TYPE yoneda, READ_ONLY);
        SELECT list(id ORDER BY id) FROM yoneda_search('y','$1');"
}
[[ $(query 'shore') == '[1, 3]' ]]
[[ $(query 'central bank') == '[2, 4]' ]]
[[ $(query 'bank') == '[1, 2]' ]]
[[ $(query 'CHD') == '[5, 6]' ]]
[[ $(query 'coronary heart disease') == '[5, 6, 7]' ]]
diff -u - "$model/senses" <<'EOF'
bank bank_sense_1 erodes floods muddy river
bank bank_sense_2 central invests lends
EOF
diff -u - "$model/aliases" <<'EOF'
bank_sense_1 shore 2 2
bank_sense_2 lender 2 2
EOF
diff -u - "$model/appositions" <<'EOF'
bmi body mass index
chd coronary heart disease
EOF

# Distinct frames per pair avoid an accidental hub or competing edges.
while read -r a b; do
    for word in "$a" "$b"; do
        echo "left_$a $word x"
        echo "right_$a $word y"
    done
done > "$tmp/polarity" <<'EOF'
happy unhappy
valid invalid
possible impossible
legal illegal
regular irregular
toxic nontoxic
agree disagree
viral antiviral
activate deactivate
hypertension hypotension
overpaid underpaid
hopeful hopeless
car automobile
EOF
yoneda learn "$index" "$tmp/polarity"
[[ ! -s $model/senses && ! -s $model/appositions ]]
diff -u - "$model/aliases" <<< 'automobile car 2 2'

# Explicit contrast still vetoes a match when Simpson overlap falls below 12%.
for contrast in 'hot versus cold' 'hot vs cold' 'hot and not cold' 'between hot and cold'; do
    for i in {1..6}; do printf '%s\n' 'a hot x' 'a cold x' 'b hot y' 'b cold y'; done > "$tmp/opposed"
    echo "$contrast" >> "$tmp/opposed"
    yoneda learn "$index" "$tmp/opposed"
    [[ ! -s $model/aliases ]]
done

# Nine equivalent terms produce one complete eight-member class, not a chain.
for i in {1..9}; do printf '%s\n' "a item$i x" "b item$i y"; done > "$tmp/class"
yoneda learn "$index" "$tmp/class"
[[ $(wc -l < "$model/aliases") == 28 ]]
for i in {1..36}; do printf '%s\n' "a item$i x" "b item$i y"; done > "$tmp/hub"
yoneda learn "$index" "$tmp/hub"
[[ ! -s $model/aliases ]]
yoneda learn "$index" examples.txt
grep -qx 'refund reimbursement 3 4' "$model/aliases"
echo 'Yoneda learning checks passed'
