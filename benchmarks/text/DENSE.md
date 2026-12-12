# Optional local dense retrieval

Run from the repository root with Node.js, npm, curl and unzip. Tested with
Node 26.13.1 on Linux x86-64. No Python, DuckDB build, GPU or API key is required.

```sh
node benchmarks/text/beir.mjs prepare
mkdir -p build/dense
npm install --prefix build/dense --ignore-scripts --no-fund --no-audit @huggingface/transformers@3.7.2
node benchmarks/text/dense.mjs
```

Preparation verifies the official BEIR archives and writes the same title + text
documents used for lexical retrieval. The dense runner reads those prepared files
from `build/beir/`. It downloads and SHA-256 checks the [pinned Xenova ONNX
conversion](https://huggingface.co/Xenova/all-MiniLM-L6-v2/tree/751bff37182d3f1213fa05d7196b954e230abad9)
in `build/dense/model/`. Subsequent runs of the last command work offline and
recompute all embeddings. `build/dense/{scifact,nfcorpus}.json` map test query
IDs to the top 100 original document IDs in rank order.

## Measured results

| BEIR test set | Documents | Queries | nDCG@10 | Recall@10 | Recall@100 |
|---|---:|---:|---:|---:|---:|
| SciFact | 5,183 | 300 | 0.648443 | 0.783333 | 0.925000 |
| NFCorpus | 3,633 | 323 | 0.318852 | 0.156882 | 0.313350 |

The full run took 5m14s with cached downloads on a four-CPU orb. Compared with
the local DuckDB FTS run, this model scored lower on all three SciFact metrics.
On NFCorpus, nDCG@10 was close (FTS 0.318122), while Recall@100 rose from
0.249654 to 0.313350.

## Method and limits

- [all-MiniLM-L6-v2](https://huggingface.co/sentence-transformers/all-MiniLM-L6-v2),
  q8 weights, Transformers.js 3.7.2 and native ONNX Runtime Node 1.21.0 on CPU
  with four intra-op threads. Batches of eight follow archive order for documents
  and first appearance in test qrels for queries. Quantization, batch composition
  and CPU kernels can affect rankings. This is not a full-precision benchmark.
- Both sides use the same encoder without prompts or fine-tuning. The sentence
  model's [256-token limit](https://huggingface.co/sentence-transformers/all-MiniLM-L6-v2/blob/main/sentence_bert_config.json)
  includes special tokens. No chunking: 3,681 SciFact and 2,864 NFCorpus documents
  exceeded this limit. Mean-pool the last hidden states over non-padding tokens,
  then L2-normalize each 384-dimensional vector.
- Rank every document by dot product (cosine), breaking ties by corpus order.
  No lexical prefilter or reranker. Test labels select the query set and score
  the run only; pretraining overlap was not audited. `metrics.mjs` computes
  macro averages via per-query linear-gain nDCG and positive-grade recall.
