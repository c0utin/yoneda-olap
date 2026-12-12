#!/usr/bin/env bash
# Text-to-video retrieval on the UCF101 subset: Yoneda video atoms, video plus
# frame image atoms, and CLIP zero-shot. Needs ffmpeg and benchmarks/vision/photos.sh's model.
set -euo pipefail
d=build/video-data
mkdir -p "$d"
if ! sha256sum -c --status benchmarks/video/sha256; then
    curl --retry 3 -fsSL https://huggingface.co/datasets/sayakpaul/ucf101-subset/resolve/b9984b8d2a95e4a1879e1b071e9433858d0bc24a/UCF101_subset.tar.gz -o "$d/ucf.tar.gz"
fi
sha256sum -c benchmarks/video/sha256
# The archive is a plain tar despite its name.
rm -rf "$d/raw" && mkdir "$d/raw" && tar xf "$d/ucf.tar.gz" -C "$d/raw"
[[ -f build/vision-photo/model/onnx/vision_model_quantized.onnx ]] || bash benchmarks/vision/photos.sh
tmp=$(mktemp -d "$d/run.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
OMP_NUM_THREADS=2 node benchmarks/video/ucf.mjs "$tmp"
