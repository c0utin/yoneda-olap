import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { gunzipSync } from 'node:zlib';
import { metrics } from './metrics.mjs';

const scratch = 'build/beir';
const datasets = [
  ['scifact', 5183, 300, '536e14446a0ba56ed1398ab1055f39fe852686ecad24a6306c80c490fa8e0165'],
  ['nfcorpus', 3633, 323, 'efe5be03f8c5b86a5870102d0599d227c8c6e2484328e68c6522560385671b0b'],
];

function fetchChecked(path, url, sha) {
  if (!existsSync(path)) {
    const data = execFileSync('curl', ['-fsSL', '--retry', '3', url], { maxBuffer: 32 << 20 });
    writeFileSync(path, url.endsWith('.gz') ? gunzipSync(data) : data);
  }
  assert.equal(createHash('sha256').update(readFileSync(path)).digest('hex'), sha,
    `Checksum mismatch; remove ${path} and retry`);
}

function test() {
  const grades = new Map([['a', 2], ['b', 1], ['c', 0]]);
  assert.deepEqual(metrics(grades, ['a', 'b']), [1, 1, 1]);
  assert.deepEqual(metrics(grades, []), [0, 0, 0]);
  // Grade 1 at rank 1, unjudged at 2, grade 2 at 3.
  const [ndcg, r10, r100] = metrics(grades, ['b', 'x', 'a']);
  assert(Math.abs(ndcg - 2 / (2 + 1 / Math.log2(3))) < 1e-12);
  assert.deepEqual([r10, r100], [1, 1]);
  const hits = Array.from({ length: 101 }, (_, i) => String(i));
  hits[0] = 'c'; hits[9] = 'b'; hits[99] = 'a';
  assert.deepEqual(metrics(grades, hits).slice(1), [0.5, 1]);
  assert.deepEqual(metrics(grades, ['x', ...hits]).slice(1), [0, 0.5]);
  console.log('Graded metrics OK');
}

// Builds the same corpus through SQL: COPY the first half, INSERT the rest in one
// transaction, overwrite and restore every seventh body in another, then roll back
// a DELETE of everything. IDs must still equal corpus line numbers.
function transactional(docs, written, nDocs) {
  rmSync(written, { recursive: true, force: true });
  const half = Math.floor(nDocs / 2);
  const source = `(SELECT row_number() OVER () AS n, body FROM read_csv('${docs}', columns={'body':'VARCHAR'}, delim='\t', header=false, quote='', escape='', parallel=false))`;
  const sql = `SET threads=1;
LOAD './build/yoneda.duckdb_extension';
COPY (SELECT body FROM ${source} WHERE n <= ${half} ORDER BY n) TO '${written}' (FORMAT yoneda);
ATTACH '${written}' AS y (TYPE yoneda);
BEGIN;
INSERT INTO y.documents(body) SELECT body FROM ${source} WHERE n > ${half} ORDER BY n;
COMMIT;
BEGIN;
UPDATE y.documents SET body = 'overwritten' WHERE id % 7 = 0;
UPDATE y.documents AS d SET body = s.body FROM ${source} s WHERE d.id = s.n AND s.n % 7 = 0;
COMMIT;
BEGIN;
DELETE FROM y.documents;
ROLLBACK;
SELECT count(*), max(id), count(*) FILTER (WHERE body = 'overwritten') FROM y.documents;
SELECT count(*) FROM y.documents d JOIN ${source} s ON d.id = s.n WHERE d.body IS DISTINCT FROM s.body;
`;
  const start = process.hrtime.bigint();
  const out = execFileSync('build/duckdb', ['-unsigned', '-bail', '-csv', '-noheader'],
    { input: sql, encoding: 'utf8', maxBuffer: 8 << 20 }).trim().split('\n');
  const seconds = Number(process.hrtime.bigint() - start) / 1e9;
  assert.deepEqual(out.slice(-2), [`${nDocs},${nDocs},0`, '0'], 'Transactional writes changed the corpus');
  console.log(`${written}: ${nDocs} documents written through SQL transactions in ${seconds.toFixed(2)} s`);
}

function benchmark(name, nDocs, nQueries, sha) {
  const dir = `${scratch}/${name}`;
  mkdirSync(dir, { recursive: true });
  fetchChecked(`${dir}.zip`, `https://public.ukp.informatik.tu-darmstadt.de/thakur/BEIR/datasets/${name}.zip`, sha);
  const lines = file => execFileSync('unzip', ['-p', `${dir}.zip`, `${name}/${file}`],
    { encoding: 'utf8', maxBuffer: 16 << 20 }).trimEnd().split(/\r?\n/);
  const corpus = lines('corpus.jsonl').map(line => JSON.parse(line));
  const ids = new Set(corpus.map(doc => doc._id));
  assert.equal(ids.size, nDocs);
  assert.equal(corpus.length, nDocs);
  const docs = `${dir}/docs.txt`;
  writeFileSync(docs, corpus.map(d => `${d.title} ${d.text}`.replace(/[\r\n\t]+/g, ' ') + '\n').join(''));
  const index = `${dir}/index.yoneda`, written = `${dir}/written.yoneda`;
  if (mode === 'yoneda') {
    rmSync(index, { recursive: true, force: true });
    execFileSync('build/yoneda', ['build', index, docs, docs], { stdio: 'inherit' });
    transactional(docs, written, nDocs);
  }

  const queries = new Map(lines('queries.jsonl').map(line => {
    const q = JSON.parse(line);
    return [q._id, q.text];
  }));
  const test = new Map();
  for (const line of lines('qrels/test.tsv').slice(1)) {
    const [qid, doc, grade] = line.split('\t');
    assert(ids.has(doc) && queries.has(qid));
    if (!test.has(qid)) test.set(qid, new Map());
    test.get(qid).set(doc, Number(grade));
  }
  assert.equal(test.size, nQueries);

  for (const method of mode === 'fts' ? ['fts'] : ['bm25', 'expanded', 'bm25_rm3', 'expanded_rm3']) {
    const sql = method === 'fts' ? [
      'SET threads=1;',
      `LOAD './${scratch}/fts.duckdb_extension';`,
      `CREATE TABLE docs AS SELECT row_number() OVER () AS id, body FROM read_csv('${docs}', columns={'body':'VARCHAR'}, delim='\t', header=false, quote='', parallel=false);`,
      `PRAGMA create_fts_index('docs', 'id', 'body');`,
    ] : [
      `LOAD './build/yoneda.duckdb_extension';`,
      `ATTACH '${index}' AS y (TYPE yoneda, READ_ONLY);`,
    ];
    for (const id of test.keys()) {
      const q = queries.get(id).replaceAll("'", "''");
      const source = method === 'fts'
        ? `fts_main_docs.match_bm25(id, '${q}') AS score FROM docs WHERE score IS NOT NULL`
        : `score FROM yoneda_rank('y', '${q}', k=100, expand=${method.startsWith('expanded')}, rm3=${method.endsWith('_rm3')})`;
      sql.push(`SELECT '${id}', id, ${source} ORDER BY score DESC, id LIMIT 100;`);
    }
    const prefix = `${dir}/${method}`;
    const batch = sql.join('\n') + '\n';
    writeFileSync(`${prefix}.sql`, batch);
    if (mode === 'prepare') continue;
    const run = input => execFileSync('build/duckdb', ['-unsigned', '-bail', '-csv', '-noheader'],
      { input, encoding: 'utf8', maxBuffer: 8 << 20 });
    const output = run(batch);
    // Literal BM25 does not use the learned model, so the SQL-written copy must rank identically.
    if (mode === 'yoneda' && !method.startsWith('expanded')) {
      assert.equal(run(batch.replace(`ATTACH '${index}' AS y (TYPE yoneda, READ_ONLY);`,
        `ATTACH '${written}' AS y (TYPE yoneda, READ_ONLY);`)), output,
        `${name} ${method}: transactional index ranks differently`);
    }
    const runs = new Map([...test.keys()].map(id => [id, []]));
    for (const row of output.trim().split('\n').filter(Boolean)) {
      const [qid, id, score] = row.split(',');
      assert(runs.has(qid) && corpus[id - 1] && score && Number.isFinite(Number(score)), row);
      runs.get(qid).push(corpus[id - 1]._id);
    }
    writeFileSync(`${prefix}.json`, JSON.stringify(Object.fromEntries(runs)) + '\n');
    const sums = [0, 0, 0];
    for (const [qid, grades] of test) {
      metrics(grades, runs.get(qid)).forEach((v, i) => sums[i] += v);
    }
    console.log(name, method, nQueries, ...sums.map(sum => (sum / nQueries).toFixed(6)));
  }
}

const mode = process.argv[2];
assert(['test', 'prepare', 'yoneda', 'fts'].includes(mode), 'Expected test, prepare, yoneda or fts');
test();
if (mode !== 'test') {
  mkdirSync(scratch, { recursive: true });
  if (mode === 'fts') fetchChecked(`${scratch}/fts.duckdb_extension`,
    'https://extensions.duckdb.org/v1.4.4/linux_amd64/fts.duckdb_extension.gz',
    '809903ff3471fee66d895a0b3931e4d9f5de9c392b32fa519912b6443e462edd');
  if (mode !== 'prepare') console.log('dataset method queries nDCG@10 Recall@10 Recall@100');
  for (const dataset of datasets) benchmark(...dataset);
}
