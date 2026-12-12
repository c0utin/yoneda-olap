# Text-to-video retrieval on UCF101

```sh
make -j3 all
bash benchmarks/video/run.sh   # also part of make benchmark
```

The script downloads a pinned, checksummed [UCF101 subset](https://huggingface.co/datasets/sayakpaul/ucf101-subset) (10 action classes, 300 training and 75 test clips, 320×240 AVI). It needs `ffmpeg` and the CLIP weights from `benchmarks/vision/photos.sh`, which it runs first when they are missing. The test clips come from 30 actor/scene groups, and none of those groups appears in training.

Each class name, such as `basketball dunk`, is one query, and every query ranks all 75 test clips. A clip counts as relevant when its class matches the query.

| System | mAP | P@5 |
|---|---:|---:|
| Random ranking (1,000 seeded shuffles) | 0.147 | — |
| Yoneda video atoms | 0.260 | 0.260 |
| Yoneda video + frame image atoms | 0.331 | 0.300 |
| CLIP ViT-B/32 zero-shot (q8, CPU) | 0.820 | 0.800 |

Random mAP sits above the 10% class prevalence because the classes are small (4 to 11 clips).

## How each system works

**Yoneda video atoms.** `build/video extract` turns each clip into one document: color runs, perceptual-hash bands, audio onsets, and their Allen relations (before, meets, during, overlaps). Exact frame hashes almost never repeat across videos, so the color, band and onset atoms carry the signal.

**Yoneda video + frame image atoms.** This adds `build/vision png` atoms from four frames spaced evenly across each clip. In both Yoneda variants, `build/vision ground` learns atom–word links from the 300 training clips, using their class names as captions. The test clips go into a Yoneda index, and `yoneda_votes` ranks them. Clips with no votes follow in ascending ID order.

**CLIP zero-shot.** CLIP averages its normalized embeddings of the same four frames per clip and scores them against `a photo of a person doing <class>.` It sees no training clips.

## What the results mean

Yoneda finds real signal: twice chance with both atom families. Still, its atoms describe colors, regions and timing, not people or actions, so it stays far behind a neural encoder. Rankings are saved in `build/video-data/results.json`, and the learned groundings in `build/video-data/*.model`.
