# Text-to-image retrieval on MNIST

From the repository root, install `libpng-dev` in addition to the main build dependencies. The scripts use Bash, gzip, GNU coreutils and awk; extraction and learning are native C++17.

```sh
make -j3 all
bash tests/vision.sh
bash benchmarks/vision/run.sh
```

The benchmark downloads the [MNIST handwritten digits](https://www.tensorflow.org/datasets/catalog/mnist) from the [CVDF mirror](https://storage.googleapis.com/cvdf-datasets/mnist/train-images-idx3-ubyte.gz). `sha256` lists all four files and pinned hashes. `build/vision-data/` retains the downloads, models, atom files and `results.csv` (model, query, 1-based test ID, votes; no header). The temporary index is removed on exit.

## Measured results

Train on the official 60,000 images with digit names as captions. Index the 10,000 official test images using only their 28×28 grayscale pixels. Query each English digit name once. The script decodes test labels only after retrieving all rankings; a hit means the retrieved image depicts that digit.

| Model | Macro precision@10 | Macro precision@100 | Macro recall@100 |
|---|---:|---:|---:|
| Global brightness histogram only | 21.0% | 22.8% | 2.19% |
| All visual atoms | 100.0% | 98.1% | 9.84% |

Precision divides hits by K, recall by all relevant test images, then each metric is averaged equally across the ten queries. The full model found 981 correct images in 1,000 returned slots. Its lowest precision@100 was 93% for both `four` and `nine`. There are roughly 1,000 relevant images per query, so even a perfect top 100 only retrieves about a tenth of them.

This is a class retrieval protocol on an open dataset, **not** the standard MNIST classification task. It does not measure unseen concepts, natural photographs, open-ended caption understanding or robustness to changes of position and scale. Color order is checked separately with two swapped PNG fixtures, not evaluated on grayscale digits.

## How it works

Each image becomes 101 distinct tokens: eight global luminance histogram percentages (`vh`), eight bands of a 64-bit difference hash (`vd`), 49 quantized block means (`vb`), horizontal and vertical edge densities in 16 regions (`vx`, `vy`), and four ordered pairs of quantized RGB quadrant means (`vleft`, `vabove`). These relations describe regions, not detected objects. No OCR or neural encoder is used.

For each caption word, keep up to 64 atoms with the largest positive `(P(atom | word) − P(atom | word absent)) / sqrt(training images containing atom)`. This is supervised association, not MinHash alias discovery. The histogram baseline uses the same training and ranking rules but selects only `vh` terms. `yoneda_votes('imgs', 'visual terms', k=100)` sums one vote per distinct matching token and breaks ties by ascending ID.

## Bring your own PNGs

Use one PNG path per line (at least 9×8, at most 32 megapixels) and one UTF-8 caption per training path. The model needs contrasting examples; terms present in every caption cannot discriminate. The index ID is the line number in `gallery.paths`.

```sh
build/vision png < train.paths > train.atoms
build/vision train captions.txt < train.atoms > model.txt
build/vision png < gallery.paths > gallery.atoms
echo > empty.txt
build/yoneda build gallery.yoneda gallery.atoms empty.txt
build/vision query 'red flag' < model.txt
```

The last command prints the union of learned tokens for known words, or a blank line for no evidence. See `run.sh` for the partial-match SQL and `tests/vision.sh` for a small exact-match example. For raw unsigned-byte IDX image tensors use `build/vision idx < images.idx` instead of `png`.

## Natural photos: Flickr8k versus CLIP

`bash benchmarks/vision/photos.sh` (also run by `make benchmark`) downloads a pinned Flickr8k shard and the quantized `Xenova/clip-vit-base-patch32` ONNX weights, both checksummed in `photos.sha256`. Photos are sorted by JPEG SHA-256; the first 100 form the gallery and their 500 captions are the queries. The other 2,597 photos and their captions train Yoneda's grounding, which proposes atom–word links with MinHash and verifies them on exact row sets.

| System | R@1 | R@5 | R@10 |
|---|---:|---:|---:|
| CLIP ViT-B/32 (q8, CPU) | 342/500 | 454/500 | 475/500 |
| Yoneda visual atoms + grounding | 17/500 | 53/500 | 88/500 |

Chance R@10 is 50/500. Region statistics carry little of what captions describe, so on natural photos this engine is far behind a neural encoder. Per-query rankings are saved in `build/vision-photo/{clip,ground}.json`.
