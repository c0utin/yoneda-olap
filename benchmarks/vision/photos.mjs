import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createReadStream, writeFileSync } from 'node:fs';
import { createInterface } from 'node:readline';
import sharp from '../../build/dense/node_modules/sharp/lib/index.js';
import { AutoProcessor, AutoTokenizer, CLIPTextModelWithProjection, CLIPVisionModelWithProjection,
  RawImage, env } from '../../build/dense/node_modules/@huggingface/transformers/dist/transformers.node.mjs';

const tmp = process.argv[2], dir = 'build/vision-photo', gallery = 100;
const images = [], queries = [], truth = [], train = [], paths = [];
const lines = rows => rows.join('\n') + '\n';
sharp.concurrency(2);
let previous = '';
for await (const line of createInterface({ input: createReadStream(`${tmp}/photos.jsonl`) })) {
  const { jpeg, captions, digest } = JSON.parse(line);
  assert(digest > previous); // no repeated JPEG, deterministic split
  previous = digest;
  assert.equal(captions.length, 5);
  assert(captions.every(s => s.trim() && !/[\r\n]/.test(s)));
  const path = `${tmp}/${paths.length}.png`;
  await sharp(Buffer.from(jpeg, 'base64')).removeAlpha().png({ compressionLevel: 0 }).toFile(path);
  paths.push(path);
  if (paths.length <= gallery) {
    images.push(path);
    queries.push(...captions);
    for (const _ of captions) truth.push(paths.length);
  } else train.push(captions.join(' '));
}
assert.equal(paths.length, 2697);

function report(name, runs) {
  assert.equal(runs.length, truth.length);
  writeFileSync(`${dir}/${name}.json`, JSON.stringify(runs) + '\n');
  console.log(name, ...[1, 5, 10].map(k => {
    const hits = runs.filter((ids, i) => ids.slice(0, k).includes(truth[i])).length;
    return `R@${k}=${hits}/${truth.length}`;
  }));
}

env.allowRemoteModels = false;
const model = `./${dir}/model`;
const options = { dtype: 'q8', device: 'cpu', session_options: { intraOpNumThreads: 2, interOpNumThreads: 1 } };
const processor = await AutoProcessor.from_pretrained(model);
const vision = await CLIPVisionModelWithProjection.from_pretrained(model, options);
const vectors = [];
for (const path of images) {
  const inputs = await processor(await RawImage.read(path));
  const { image_embeds } = await vision(inputs);
  vectors.push(image_embeds.normalize(2, -1).data);
}
await vision.dispose();
const tokenizer = await AutoTokenizer.from_pretrained(model);
const text = await CLIPTextModelWithProjection.from_pretrained(model, options);
const clip = [];
for (let i = 0; i < queries.length; i += 8) {
  const batch = tokenizer(queries.slice(i, i + 8), { padding: true, truncation: true, max_length: 77 });
  const { text_embeds } = await text(batch);
  for (const query of text_embeds.normalize(2, -1).tolist()) {
    const scored = vectors.map((v, j) => {
      assert.equal(query.length, v.length);
      const score = query.reduce((sum, x, k) => sum + x * v[k], 0);
      assert(Number.isFinite(score));
      return { id: j + 1, score };
    });
    clip.push(scored.sort((a, b) => b.score - a.score || a.id - b.id).slice(0, 10).map(r => r.id));
  }
}
await text.dispose();
report('clip', clip);

const run = (cmd, args, input) => execFileSync(cmd, args, { input, encoding: 'utf8', maxBuffer: 16 << 20 });
const engine = process.env.VISION || 'build/vision';
const atoms = run(engine, ['png'], lines(paths)).trimEnd().split('\n');
assert.equal(atoms.length, paths.length);
writeFileSync(`${tmp}/train`, lines(train));
writeFileSync(`${dir}/ground.model`, run(engine, ['ground', `${tmp}/train`], lines(atoms.slice(gallery))));
writeFileSync(`${tmp}/gallery`, lines(atoms.slice(0, gallery)));
writeFileSync(`${tmp}/empty`, '\n');
run('build/yoneda', ['build', `${tmp}/index`, `${tmp}/gallery`, `${tmp}/empty`]);
const terms = run(engine, ['queries', `${dir}/ground.model`], lines(queries)).split('\n');
assert.equal(terms.pop(), '');
assert.equal(terms.length, queries.length);
const sql = terms.map((s, i) => {
  assert(/^[a-z0-9_ ]*$/.test(s));
  return `SELECT ${i}, id FROM yoneda_votes('imgs', '${s}', k=10) ORDER BY score DESC, id;`;
});
const results = run('build/duckdb', ['-unsigned', '-bail', '-noheader', '-csv'],
  `SET threads=2; LOAD './build/yoneda.duckdb_extension';
   ATTACH '${tmp}/index' AS imgs (TYPE yoneda, READ_ONLY);\n` + lines(sql));
const runs = queries.map(() => []);
for (const row of results.trim().split('\n')) {
  const [q, id] = row.split(',').map(Number);
  assert(id >= 1 && id <= gallery);
  runs[q].push(id);
}
report('ground', runs);
