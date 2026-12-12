# Search short video clips

Run from the repository root with `ffmpeg` and `ffprobe` on PATH. The extractor
uses C++17 and the FFmpeg command-line tools; no additional link flags.

```bash
make all
bash tests/video.sh
```

Put one local file path per line in `build/clips.paths`. Keep this file:
the **1-based line number** is the DuckDB result ID. Use a new index directory
for each build. Only index a successful extraction.

```bash
set -e
build/video extract < build/clips.paths > build/clips.docs
echo > build/clips.examples
build/yoneda build build/clips.yoneda build/clips.docs build/clips.examples
build/duckdb -unsigned -bail -c "
  LOAD './build/yoneda.duckdb_extension';
  ATTACH 'build/clips.yoneda' AS clips (TYPE yoneda, READ_ONLY);
  SELECT id FROM yoneda_search('clips', 'vid_before_c48_c3', expand=false);"
```

The example finds red before blue with a gap. For a direct cut, search
`vid_meets_c48_c3`. To see available labels and their millisecond intervals,
run `build/video inspect FILE`. For example, `vid_during_onset_c48` finds a
sound attack strictly inside a red run. For pattern order, substitute the
two full `h…` labels from `inspect` in place of `c48` and `c3`. Search a
single `vid_kf_hash0_…` band from `clips.docs` for a looser match.

## Semantics

* The first video stream is sampled every 250 ms from time zero, padding
  a delayed start with the first frame. These are sampled keyframes, not
  codec I-frames. Each 32×32 RGB sample yields an average color bin
  `c(16R+4G+B)` (top two bits per mean channel) and a perceptual hash
  `hN` (low 8×8 luminance DCT, AC coefficients strictly above their
  median, DC bit zero). Each hash also emits eight byte bands, low byte
  first. Equal consecutive colors and hashes form independent runs.
* Optional first audio stream: 8 kHz signed 16-bit mono aligned to the
  same origin. A 20 ms window is an `onset` when its mean absolute sample
  value is at least 1024 and exceeds three times the prior window's value
  (initially zero). `vid_onset_levelN` buckets that value by 1024.
* Events are nonempty half-open intervals. `vid_before_a_b` requires
  `end(a) < start(b)`; equality means `meets`. `during` requires
  `start(b) < start(a) < end(a) < end(b)`. `overlaps` requires
  `start(a) < start(b) < end(a) < end(b)`. Atoms record existence, not
  counts. Every ordered pair is considered; split clips above 2048 events.
* `build/video intervals` reads one clip of `label start_ms end_ms` rows
  (lowercase ASCII letters/digits, nonnegative integer times), including
  `inspect` output or manual annotations. It emits the label and relation
  atoms only; hash bands and audio levels come from `extract`.
