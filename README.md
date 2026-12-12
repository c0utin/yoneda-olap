# Yoneda storage for DuckDB

Yoneda is a C++17 `StorageExtension` for DuckDB 1.4.4. DuckDB handles SQL, joins, and aggregation. Yoneda owns the files and evaluates keyword search against compressed bitmaps before reading matching documents. No database server, embedding model, or Python runtime is involved.

## Run on Linux x86-64

```sh
sudo apt-get install g++ make curl unzip perl libroaring-dev libutf8proc-dev libpng-dev nodejs
make -j3 demo
make test
make benchmark
build/duckdb -unsigned
```

The build downloads and checksums the pinned DuckDB headers, library, and CLI. Keep the extension beside `libduckdb.so`. Use `-unsigned` only in a trusted development session with locally built code.

```sql
LOAD './build/yoneda.duckdb_extension';
ATTACH 'build/support.yoneda' AS support (TYPE yoneda, READ_ONLY);
FROM support.aliases;
FROM support.documents;
FROM yoneda_search('support', 'mobile reimbursement', expand=false);
FROM yoneda_search('support', 'mobile reimbursement');
EXPLAIN SELECT body FROM support.documents WHERE yoneda_match('support', id, 'mobile reimbursement');
FROM yoneda_rank('support', 'mobile reimbursement', k=5, expand=true, rm3=false);
```

The literal query finds nothing. Expansion finds IDs 1 and 8: `(mobile OR phone) AND (reimbursement OR refund)`. ID 1 contains neither query word. `support.aliases` reports shared and total frame counts. `EXPLAIN` shows `Yoneda bitmap` when DuckDB pushes the constant match predicate into the document scan. Other expressions such as SQL `OR` can use the scalar fallback.

`yoneda_search` and `yoneda_match` interpret whitespace as AND, `|` as OR between clauses, and `-word` as exclusion. An empty query returns no matches. `yoneda_rank` instead treats the input as a bag of distinct words and accepts partial matches. It takes the best weighted BM25 contribution per word (exact 1, apposition 0.5, alias 0.3) and breaks ties by ascending ID. `rm3=true` enables pseudo-relevance feedback. `yoneda_votes` counts distinct matching visual atoms per document.

## Open evaluations

`make benchmark` downloads checksummed public data. The [BEIR comparison](benchmarks/text/README.md) covers 623 SciFact and NFCorpus test queries. Expansion alone slightly improved SciFact nDCG@10 and lowered NFCorpus nDCG@10. The [image benchmark](benchmarks/vision/README.md) uses ten digit-name queries against 10,000 held-out MNIST images, plus a separate PNG spatial-order test. On 100 Flickr8k photos with 500 captions, local CLIP ViT-B/32 retrieves the right photo in the top 10 for 475 captions; Yoneda's caption grounding manages 88, so it does not compete with neural encoders on natural photos. On 75 held-out [UCF101 action clips](benchmarks/video/README.md), Yoneda's video and frame atoms reach 0.331 mAP against 0.147 for random rankings and 0.820 for zero-shot CLIP. Node.js 18+ runs the evaluation harness, not the storage engine.

## Build and refresh an index

```sh
build/yoneda build support.yoneda tickets.txt examples.txt
build/yoneda learn support.yoneda examples.txt
```

Supply UTF-8 files, one document or observation per line. IDs start at 1 in input order. `build` requires a new directory. `learn` publishes all three model files together without changing the postings. Rebuild indexes made by the old `YONEDA1` prototype from source.

## SQL writes append immutable segments

```sql
LOAD './build/yoneda.duckdb_extension';
COPY (VALUES ('first document'), ('second document')) TO 'notes.yoneda' (FORMAT yoneda);
COPY (SELECT 'another document') TO 'notes.yoneda' (FORMAT yoneda);
ATTACH 'notes.yoneda' AS notes (TYPE yoneda, READ_ONLY);
FROM notes.documents;
```

Each nonempty `COPY` writes one non-null VARCHAR column and publishes one segment. Use `ORDER BY` when input order matters. A new index starts with no learned aliases. Attachments pin a read-only snapshot; detach and reattach to see later copies or learning. `COPY` is an external file operation outside DuckDB rollback. For row-level `INSERT`, `UPDATE` and `DELETE` inside DuckDB transactions, see [Transactional writes](#transactional-writes).

Run `build/yoneda compact notes.yoneda` once or supervise `build/yoneda watch notes.yoneda` as a separate Linux process. The watcher compacts at eight segments. Compaction streams the original bodies in ID order and rebuilds one segment. A single writer lock serializes append and compaction; existing readers retain open files. The writer syncs files before swapping `CURRENT` by rename. An interrupted process may leave an unreferenced part directory; the next publish removes it. Use trusted local storage with POSIX locking and rename semantics.

| File | What the engine reads |
|---|---|
| `CURRENT` | YONEDA2 version, model and ordered segment directories |
| `lexicon` | Term → byte ranges, loaded at attach |
| `aliases`, `senses`, `appositions` | Verified pairs, disambiguating cues and acronym definitions |
| `postings` | Portable CRoaring bitmaps and optional 32-bit term frequencies |
| `lengths` | Document token counts, loaded once on first ranking |
| `offsets` | Adjacent 64-bit little-endian boundaries for each requested body |
| `documents` | UTF-8 bodies, read for projection, phrase verification and feedback |

The builder lowercases Unicode words and indexes ordered `left _ right` frames. Disconnected groups of frames with sufficient support form separate senses. A cue in a query can select a sense; reverse expansion requires a cue in the document. The learner proposes pairs with 64 integer MinHashes in 32 two-row bands on frames with 2–35 fillers. Verification requires two shared frames, at least 60% Jaccard similarity, no explicit or morphological opposition, and co-occurrence below 12% of the rarer term's lines. Strongest pairs merge first; every cross-pair must pass and classes stop at eight members.

## Scope and scale

`make test` compares indexed results with a scan on 100,000 synthetic documents, checks pushdown and verifies that relearning changes results without rewriting postings. To exercise larger document IDs with the same five-word vocabulary:

```sh
awk 'BEGIN {for(i=1;i<=10000000;i++) print (i%3?"desktop":"phone"),(i%5?"store":"refund"),"Ação"}' | build/yoneda build build/scale.yoneda /dev/stdin examples.txt
build/duckdb -unsigned -bail -c "LOAD './build/yoneda.duckdb_extension'; ATTACH 'build/scale.yoneda' AS y (TYPE yoneda, READ_ONLY); SELECT count(*),min(id),max(id),count(*) FILTER (WHERE id%15!=0) AS wrong FROM yoneda_search('y','mobile reimbursement AÇÃO');"
```

Expected: 666,666 matches, IDs 15 through 9,999,990 in steps of 15, zero wrong. This checks storage and set algebra. MinHash can miss candidates. Vocabulary, discovery state and ranking candidates must fit in memory. The index supports at most 4,294,967,295 documents.

## Transactional writes

Attach without `READ_ONLY` to run `INSERT INTO y.documents(body) ...`, `UPDATE y.documents SET body = ... WHERE ...` and `DELETE FROM y.documents WHERE ...` inside ordinary DuckDB transactions. A transaction reads a fixed snapshot plus its own writes, including through `yoneda_search` and `yoneda_rank`. Each statement rewrites only the segments holding touched IDs and appends inserts as a new segment; commit publishes them with one atomic `CURRENT` swap. If another writer committed first, commit fails with `write conflict: retry transaction` and nothing is published (first committer wins, per index, across processes). IDs are assigned in order and never reused; deleted IDs are kept as tombstones until `yoneda compact`, and BM25 counts only live documents. Staged directories of crashed writers are removed by the next publish. `tests/transactions.cpp` checks this with concurrent sessions in separate DuckDB instances and a killed writer process. The schema is fixed: DDL, explicit IDs, `RETURNING` and `ON CONFLICT` are rejected.

## Language, cohomology, video and proofs

`make parser` builds an optional UDPipe 1.3.1 plugin and downloads the English EWT 2.5 model. With `YONEDA_UDPIPE=$PWD/build`, the learner uses dependency relations (`obj` of `requested`, `nmod:for` of `phone`) as frames instead of adjacent words and saves the parse as `dependencies.conllu`; `tests/language.sh` shows a pair that only the parse links. The learner writes a `cohomology` audit per word: H0 and H1 over F2 of its frame graph, and the extra H1 classes that block extending one label across strongly supported senses. This is exact for that graph, but the graph is a heuristic, not the paper's sheaf. [`video/README.md`](video/README.md) indexes FFmpeg-sampled frames and audio onsets with Allen interval relations. `make verify` runs the [Lean and Z3 checks](verification/README.md); they prove properties of models of the engine, and test the built engine against a Lean oracle on an exhaustive small domain, not the C++ itself.
