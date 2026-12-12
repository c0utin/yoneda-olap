#!/usr/bin/env bash
set -euo pipefail
d=build/vision-photo
mkdir -p "$d/model/onnx"
while read -r digest file; do
    if ! echo "$digest  $file" | sha256sum -c --status; then
        if [[ $file == "$d/photos.parquet" ]]; then
            url=datasets/tsystems/flickr8k/resolve/81fc5f3a41274c80f17b0406426d57cac57ce6fb/data/train-00000-of-00003.parquet
        else
            url=Xenova/clip-vit-base-patch32/resolve/6b7c523703ae26e39be4b03774966f8571c7f523/${file#"$d/model/"}
        fi
        curl --retry 3 -fsSL "https://huggingface.co/$url" -o "$file"
    fi
done < benchmarks/vision/photos.sha256
sha256sum -c benchmarks/vision/photos.sha256
tmp=$(mktemp -d "$d/run.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
build/duckdb -bail -c "SET threads=2; COPY (
    SELECT sha256(image.bytes) AS digest, to_base64(image.bytes) AS jpeg, captions
    FROM '$d/photos.parquet' ORDER BY digest
) TO '$tmp/photos.jsonl' (FORMAT JSON);"
OMP_NUM_THREADS=2 node benchmarks/vision/photos.mjs "$tmp"
