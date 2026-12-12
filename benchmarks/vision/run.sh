#!/usr/bin/env bash
set -euo pipefail
d=build/vision-data
mkdir -p "$d"
while read -r digest file; do
    if ! echo "$digest  $file" | sha256sum -c --status; then
        curl --retry 3 -fsSL "https://storage.googleapis.com/cvdf-datasets/mnist/${file##*/}" -o "$file"
    fi
done < benchmarks/vision/sha256
sha256sum -c benchmarks/vision/sha256

digits=(zero one two three four five six seven eight nine)
labels() {
    gzip -dc "$d/$1-labels-idx1-ubyte.gz" | od -An -tu1 -j8 -v -w1 |
        awk -v names="${digits[*]}" 'BEGIN {split(names,a)} {print a[$1+1]}'
}
labels train > "$d/train.txt"
gzip -dc "$d/train-images-idx3-ubyte.gz" | build/vision idx > "$d/train.atoms"
build/vision train "$d/train.txt" hist < "$d/train.atoms" > "$d/hist.model"
build/vision train "$d/train.txt" < "$d/train.atoms" > "$d/full.model"

gzip -dc "$d/t10k-images-idx3-ubyte.gz" | build/vision idx > "$d/test.atoms"
[[ $(wc -l < "$d/test.atoms") == 10000 ]]
tmp=$(mktemp -d "$d/run.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
# One empty observation: no text aliases.
echo > "$tmp/empty"
build/yoneda build "$tmp/images" "$d/test.atoms" "$tmp/empty"

# Each matching term contributes one vote, even when other terms are absent.
{
    echo "LOAD './build/yoneda.duckdb_extension'; ATTACH '$tmp/images' AS imgs (TYPE yoneda, READ_ONLY);"
    for model in hist full; do
        for word in "${digits[@]}"; do
            terms=$(build/vision query "$word" < "$d/$model.model")
            [[ -n $terms ]]
            echo "SELECT '$model', '$word', id, score::INT FROM yoneda_votes('imgs', '$terms', k=100) ORDER BY score DESC, id;"
        done
    done
} > "$tmp/queries.sql"
build/duckdb -unsigned -bail -noheader -csv < "$tmp/queries.sql" > "$d/results.csv"

# Test labels are decoded only after saving all rankings.
labels t10k > "$tmp/truth"
awk -F, '
    NR==FNR {label[NR]=$1; relevant[$1]++; next}
    { m=$1; q=$2; k=++n[m,q]; if (label[$3]==q) {hit[m,q]++; if(k<=10) top[m,q]++} }
    END {
        print "model query P@10 P@100 R@100"
        split("hist full",models," ")
        split("zero one two three four five six seven eight nine",queries," ")
        for(i=1;i<=2;i++) {
            m=models[i]; a=b=c=0
            for(j=1;j<=10;j++) {
                q=queries[j]; if(n[m,q]!=100) exit 1
                x=top[m,q]/10; y=hit[m,q]/100; z=hit[m,q]/relevant[q]
                printf "%s %s %.3f %.3f %.4f\n",m,q,x,y,z
                a+=x; b+=y; c+=z
            }
            printf "%s macro %.3f %.3f %.4f\n",m,a/10,b/10,c/10
        }
    }' "$tmp/truth" "$d/results.csv"
