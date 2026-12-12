import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { AutoModel, AutoTokenizer, env, mean_pooling } from '../../build/dense/node_modules/@huggingface/transformers/dist/transformers.node.mjs';
import { metrics } from './metrics.mjs';

const dir = 'build/dense';
const revision = '751bff37182d3f1213fa05d7196b954e230abad9';
mkdirSync(`${dir}/model/onnx`, { recursive: true });
for (const [file, hash] of Object.entries({
  'onnx/model_quantized.onnx': 'afdb6f1a0e45b715d0bb9b11772f032c399babd23bfc31fed1c170afc848bdb1',
  'tokenizer.json': 'da0e79933b9ed51798a3ae27893d3c5fa4a201126cef75586296df9b4d2c62a0',
  'tokenizer_config.json': '9261e7d79b44c8195c1cada2b453e55b00aeb81e907a6664974b4d7776172ab3',
  'config.json': '7135149f7cffa1a573466c6e4d8423ed73b62fd2332c575bf738a0d033f70df7',
})) {
  const path = `${dir}/model/${file}`;
  if (!existsSync(path)) execFileSync('curl', ['-fsSL', '-o', path,
    `https://huggingface.co/Xenova/all-MiniLM-L6-v2/resolve/${revision}/${file}`]);
  assert.equal(createHash('sha256').update(readFileSync(path)).digest('hex'), hash, path);
}

env.allowRemoteModels = false;
const tokenizer = await AutoTokenizer.from_pretrained(`./${dir}/model`);
const model = await AutoModel.from_pretrained(`./${dir}/model`, {
  dtype: 'q8', device: 'cpu', session_options: { intraOpNumThreads: 4 },
});

async function embed(texts) {
  const vectors = [];
  for (let i = 0; i < texts.length; i += 8) {
    const batch = tokenizer(texts.slice(i, i + 8), { padding: true, truncation: true, max_length: 256 });
    const { last_hidden_state } = await model(batch);
    const pooled = mean_pooling(last_hidden_state, batch.attention_mask).normalize(2, -1);
    assert.equal(pooled.dims[1], 384);
    for (let j = 0; j < pooled.dims[0]; j++) vectors.push(pooled.data.subarray(j * 384, (j + 1) * 384));
    if (vectors.length % 1000 === 0) console.error(`Encoded ${vectors.length}/${texts.length}`);
  }
  assert.equal(vectors.length, texts.length);
  return vectors;
}

function top100(query, docs, ids) {
  const scores = docs.map((doc, i) => {
    let score = 0;
    for (let j = 0; j < query.length; j++) score += query[j] * doc[j];
    assert(Number.isFinite(score));
    return { i, score };
  });
  scores.sort((a, b) => b.score - a.score || a.i - b.i);
  return scores.slice(0, 100).map(({ i }) => ids[i]);
}

console.log('dataset method queries nDCG@10 Recall@10 Recall@100');
for (const [name, nDocs, nQueries] of [['scifact', 5183, 300], ['nfcorpus', 3633, 323]]) {
  const base = `build/beir/${name}`; // verified by beir.mjs prepare
  const lines = file => execFileSync('unzip', ['-p', `${base}.zip`, `${name}/${file}`],
    { encoding: 'utf8', maxBuffer: 16 << 20 }).trimEnd().split(/\r?\n/);
  const ids = lines('corpus.jsonl').map(line => JSON.parse(line)._id);
  const bodies = readFileSync(`${base}/docs.txt`, 'utf8').trimEnd().split('\n');
  assert.equal(ids.length, nDocs);
  assert.equal(bodies.length, nDocs);
  const queries = new Map(lines('queries.jsonl').map(line => {
    const q = JSON.parse(line);
    return [q._id, q.text];
  }));
  const grades = new Map();
  for (const row of lines('qrels/test.tsv').slice(1)) {
    const [qid, id, grade] = row.split('\t');
    if (!grades.has(qid)) grades.set(qid, new Map());
    grades.get(qid).set(id, Number(grade));
  }
  assert.equal(grades.size, nQueries);
  const docs = await embed(bodies);
  const qids = [...grades.keys()];
  const vectors = await embed(qids.map(id => queries.get(id)));
  const runs = {};
  const sums = [0, 0, 0];
  qids.forEach((qid, i) => {
    runs[qid] = top100(vectors[i], docs, ids);
    metrics(grades.get(qid), runs[qid]).forEach((value, j) => sums[j] += value);
  });
  writeFileSync(`${dir}/${name}.json`, JSON.stringify(runs) + '\n');
  console.log(name, 'MiniLM-q8', nQueries, ...sums.map(sum => (sum / nQueries).toFixed(6)));
}
