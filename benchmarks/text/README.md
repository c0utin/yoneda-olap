# BEIR test retrieval

From the repository root on Linux x86-64, use Node.js 18+, curl, unzip and the
project's DuckDB 1.4.4 build. No npm install, Python, API keys or server.

```sh
node benchmarks/text/beir.mjs test     # offline graded and cutoff checks only
node benchmarks/text/beir.mjs prepare  # optional: download and generate Yoneda SQL only
make -j3
node benchmarks/text/beir.mjs yoneda   # rebuild both indexes; BM25 vs expansion
node benchmarks/text/beir.mjs fts      # independent DuckDB FTS baseline
```

The two evaluation commands include preparation. Downloads are SHA-256 checked
and cached in `build/beir/`: the [official BEIR archives](https://github.com/beir-cellar/beir#beir-datasets)
and, only for FTS, the [DuckDB extension](https://extensions.duckdb.org/v1.4.4/linux_amd64/fts.duckdb_extension.gz).
Each dataset's subdirectory contains `docs.txt`, the generated SQL batches and
ranked JSON results keyed by BEIR query ID, with original document IDs in order.
`yoneda` replaces `index.yoneda` there on every run. Use `-unsigned` only for
trusted local code.

`yoneda` also writes `written.yoneda` through SQL on a writable attachment.
`COPY` writes the first half of the corpus. One transaction inserts the rest,
another overwrites every seventh body and then restores it with
`UPDATE ... FROM`, and a third deletes everything and rolls back. The run fails
unless every ID still equals its corpus line, every body matches, and both
literal BM25 runs (with and without RM3) return byte-identical rankings and
scores from the two indexes. Expanded runs are not compared, because that copy
learns no model. This takes about 3 seconds per collection.

Each document is title + space + text, with tabs and line breaks flattened.
One-based row IDs follow archive order. The same corpus file supplies both
documents and unsupervised examples, separately for each collection. No queries
or labels enter the builder. Only `qrels/test.tsv` selects queries and scores
results. `yoneda_rank` uses `k=100` and `expand=false` then `true` on the same
index, both without and with RM3. BM25 uses k1=1.2, b=0.75 and positive log IDF.
RM3 estimates term probabilities from the top ten hits, weighted by softmax
of their first-pass scores. It keeps ten terms of at least two bytes found in
at most 10% of the collection and interpolates their normalized weights 50:50
with the original query. Feedback terms use literal postings only.
[DuckDB FTS](https://duckdb.org/docs/stable/core_extensions/full_text_search.html)
uses default `create_fts_index` and `match_bm25` settings on the same bodies.
Scores sort descending, then returned row IDs ascending. Unjudged documents
score zero. nDCG uses linear relevance grades divided by log2(rank + 1),
normalized by the ideal top ten. Recall counts grades above zero divided by
all relevant documents. Means include all test queries, even empty runs.

## Comparisons

| Dataset (docs / queries) | Method | nDCG@10 | Recall@10 | Recall@100 |
|---|---|---:|---:|---:|
| SciFact (5,183 / 300) | DuckDB FTS, local | 0.672958 | 0.820889 | 0.928667 |
| SciFact | MiniLM q8, local | 0.648443 | 0.783333 | 0.925000 |
| SciFact | Yoneda BM25 | 0.661676 | 0.790944 | 0.885889 |
| SciFact | Yoneda expanded | 0.662039 | 0.790944 | 0.887556 |
| SciFact | Yoneda BM25 + RM3 | 0.660126 | 0.781333 | 0.887000 |
| SciFact | Yoneda expanded + RM3 | 0.661356 | 0.778000 | 0.883667 |
| SciFact | Published BM25 | 0.665 | — | — |
| SciFact | Published TAS-B (dense) | 0.643 | — | — |
| NFCorpus (3,633 / 323) | DuckDB FTS, local | 0.318122 | 0.146834 | 0.249654 |
| NFCorpus | MiniLM q8, local | 0.318852 | 0.156882 | 0.313350 |
| NFCorpus | Yoneda BM25 | 0.306945 | 0.149150 | 0.236894 |
| NFCorpus | Yoneda expanded | 0.305926 | 0.148968 | 0.236593 |
| NFCorpus | Yoneda BM25 + RM3 | 0.325689 | 0.167798 | 0.306090 |
| NFCorpus | Yoneda expanded + RM3 | 0.324504 | 0.168032 | 0.306065 |
| NFCorpus | Published BM25 | 0.325 | — | — |
| NFCorpus | Published TAS-B (dense) | 0.319 | — | — |

Published rows are from [Thakur et al., BEIR, Table 2](https://arxiv.org/pdf/2104.08663#page=7),
which reports nDCG@10, not these recalls. They are context, not local reruns.
Tokenization, stemming, scoring and tie handling can differ across engines.
See [the optional dense run](DENSE.md) for the model, truncation and CPU settings.
All twelve local rankings were independently scored with NIST `trec_eval` 9.0.8
using `-c -m ndcg_cut.10 -m recall.10,100` and original test qrels.

Without RM3, expansion improved per-query nDCG@10 on 3 SciFact queries and
hurt 5, leaving 292 unchanged. On NFCorpus it helped 2, hurt 7 and left 314
unchanged. The small mean changes do not demonstrate a general advantage.
The largest NFCorpus gain came from feedback with expansion disabled.
