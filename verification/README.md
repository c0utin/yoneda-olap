# What Yoneda verifies

From the repository root on Linux x86-64, with the normal build dependencies:

```sh
sudo apt-get install z3 zstd curl
make all
./verification/run.sh
```

The script downloads Lean 4.14.0 into `build/` on first use, checks the archive's
SHA-256, and uses only Lean's bundled libraries. Tested with Debian Z3 4.13.3.
It checks both Lean files with warnings as errors, checks the exact SMT answer
sequence (including two intentional counterexamples), then tests the **existing
build** against Lean. Rerun `make all` after source changes. Temporary data and
the private test index are removed on exit. No Python or running service needed.

## Direct implementation check

`Bitmap.lean` proves `eval_sound` for arbitrary lists of already parsed clauses:
a hit means some nonempty clause has every required term and no excluded term.
An all-negative clause starts from the universe; a tokenless clause contributes
nothing. The very same `evalDNF` computes the expected IDs, not a second SQL
or shell implementation. Lean generates the corpus, expected results and SQL.
The script builds the index with `build/yoneda`, loads the C++ extension into
DuckDB and compares ordered ID lists including duplicates and empty results.

The exhaustive domain is four documents (all truth assignments of `alpha` and
`beta`, plus a neutral filler) and two ordered clauses. Each term in each clause
can be absent, positive, negative or both. That gives 256 `yoneda_search` calls
and 1,024 membership decisions with `expand=false`. This exercises the actual
parser, postings and bitmap operations in `src/query.cpp` through SQL. It is
not a proof of those components, arbitrary inputs, tokenization, learned expansion,
ranking, transaction behavior or the rest of the DuckDB API.

## Abstract proofs and corrections to §§11–15

* `Yoneda.lean` proves equivalence for equal context columns and for equal class
  labels. Threshold similarity itself need not be transitive. Relabeling only
  coarsens classes. From singletons, each complete-link merge preserves a clique
  of verified undirected edges if every cross-pair passed. This prevents an
  unsupported bridge, not order dependence. For a fixed index, unions of class
  postings are representative-independent and monotone under coarsening.
* `glue` uses subsets of document extents with restriction by intersection.
  Local decisions must agree on **shared documents**, even when class labels are
  disjoint. Otherwise two disjoint classes containing the same document could
  choose opposite membership for it. Under the corrected condition the union
  is the unique supported extension. This does not assert a sheaf on arbitrary
  sets of labels.
* Arbitrary finite subsets can be selected with singleton postings. The four-ID
  example is Boolean selection, not a geometric separation theorem. `Bitmap.lean`
  proves that indistinguishable document columns cannot be separated by this DNF.
  `exact_prune` proves exact list equality for tree pruning with exact OR summaries;
  it asserts neither a probe bound nor that the extension uses this tree.
* `guards.smt2` checks eight negated properties: the clique bridge consequence,
  disjointness **if** contexts are role-tagged, separation by an irreflexive
  opposition witness, unequal byte lengths for the morphology rules, Simpson
  ≥ Jaccard on nonempty sets, the 60% frame and strict 12% row/contrast guards,
  a monotone bounded idempotent max step per query term, and rank preservation
  when the trailing score gains less than the gap and the leader does not lose.
  The last two SAT checks refute stronger claims: a 30%-weighted score of 10
  overturns 2 versus 1; two sets of size 10 sharing one item pass the 5% Jaccard
  rejection threshold but not 12% Simpson. Arithmetic is mathematical, not a
  verification of floating-point BM25, RM3, integer widths or the string parser.
* `src/learn.cpp` uses neighboring words, supported connected components and
  deterministic candidate hashes. These proofs do not establish grammatical
  typing, cohomology, MinHash independence/recall, semantic accuracy, benchmark
  results, asymptotic optimality or correctness of the C++ memory representation.

## Transactions (`Tx` in `Yoneda.lean`)

The committed map is `Nat → Option String`. Reads consult the newest private
edit first (including a delete tombstone), then the pinned map. `own` and
`untouched` cover visibility; `replay_visible` proves by induction that applying
the entire log oldest first equals that lookup for all IDs, including repeated
edits. `rollback` discards everything. `pinned`, `published` and `atomic` show
that a reader keeping one capture sees the old map, or after successful commit
the complete writer view, never a key-by-key mixture of generations.

This models one publication against a current base. Inserts have already been
assigned fresh IDs; update/delete validity and writer conflict handling are
external. One immutable snapshot capture per reader and a single publication
point are **assumptions**. The model does not prove that the engine implements
these primitives, serializability, locking, crash recovery or durability.
