import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdirSync, readdirSync, writeFileSync } from 'node:fs';
import { AutoTokenizer, AutoProcessor, CLIPTextModelWithProjection, CLIPVisionModelWithProjection,
  RawImage, env } from '../../build/dense/node_modules/@huggingface/transformers/dist/transformers.node.mjs';

const tmp = process.argv[2], dir = 'build/video-data', root = `${process.cwd()}/${dir}/raw/UCF101_subset`;
const run = (cmd, args, input) => execFileSync(cmd, args, { input, encoding: 'utf8', maxBuffer: 64 << 20 });
const lines = rows => rows.join('\n') + '\n';

// Official split folders; no group (actor and scene) appears in both train and test.
const split = name => readdirSync(`${root}/${name}`).sort().flatMap(cls =>
  readdirSync(`${root}/${name}/${cls}`).filter(f => f.endsWith('.avi')).sort()
    .map(f => ({ path: `${root}/${name}/${cls}/${f}`, cls, group: f.replace(/_c\d+\.avi$/, '') })));
const train = split('train'), test = split('test');
assert.equal(train.length, 300);
assert.equal(test.length, 75);
const groups = new Set(train.map(c => c.group));
assert(test.every(c => !groups.has(c.group)));
const classes = [...new Set(train.map(c => c.cls))];
assert.equal(classes.length, 10);
const words = cls => cls.replace(/([a-z])([A-Z])/g, '$1 $2').toLowerCase();

// Four frames per clip, evenly spaced over its duration (clips run 1.5 to 19 s).
function frames(clips, name) {
  return clips.map((clip, i) => {
    const out = `${tmp}/${name}${i}`;
    mkdirSync(out);
    const seconds = Number(run('ffprobe', ['-v', 'error', '-show_entries', 'format=duration', '-of', 'csv=p=0', clip.path]));
    assert(seconds > 0, clip.path);
    run('ffmpeg', ['-v', 'error', '-i', clip.path, '-vf', `fps=${(4.5 / seconds).toFixed(6)}`, '-frames:v', '4', `${out}/%d.png`]);
    const pngs = readdirSync(out).sort().map(f => `${out}/${f}`);
    assert.equal(pngs.length, 4, clip.path);
    return pngs;
  });
}
const trainFrames = frames(train, 'train'), testFrames = frames(test, 'test');

// Union of the image atoms of a clip's frames.
function imageAtoms(all) {
  const flat = all.flat();
  const atoms = run('build/vision', ['png'], lines(flat)).trimEnd().split('\n');
  assert.equal(atoms.length, flat.length);
  let k = 0;
  return all.map(f => [...new Set(f.flatMap(() => atoms[k++].split(' ')))].join(' '));
}
const videoTrain = run('build/video', ['extract'], lines(train.map(c => c.path))).trimEnd().split('\n');
const videoTest = run('build/video', ['extract'], lines(test.map(c => c.path))).trimEnd().split('\n');
const imgTrain = imageAtoms(trainFrames), imgTest = imageAtoms(testFrames);

// Rank every test clip for each class query; AP and P@5 against the class label.
const results = {};
function report(name, rankings) {
  let ap = 0, p5 = 0;
  rankings.forEach((ids, q) => {
    assert.deepEqual([...ids].sort((a, b) => a - b), test.map((_, i) => i + 1));
    const relevant = ids.map(id => test[id - 1].cls === classes[q]);
    const total = relevant.filter(Boolean).length;
    let hits = 0, sum = 0;
    relevant.forEach((r, i) => { if (r) sum += ++hits / (i + 1); });
    ap += sum / total;
    p5 += relevant.slice(0, 5).filter(Boolean).length / 5;
  });
  results[name] = rankings;
  console.log(name.padEnd(22), `mAP=${(ap / classes.length).toFixed(3)}`, `P@5=${(p5 / classes.length).toFixed(3)}`);
}

// Unmatched clips follow the votes in ascending ID order, as the engine would return them.
function yoneda(name, trainDocs, testDocs) {
  writeFileSync(`${tmp}/captions`, lines(train.map(c => words(c.cls))));
  const model = run('build/vision', ['ground', `${tmp}/captions`], lines(trainDocs));
  writeFileSync(`${dir}/${name}.model`, model);
  writeFileSync(`${tmp}/${name}.docs`, lines(testDocs));
  writeFileSync(`${tmp}/empty`, '\n');
  run('build/yoneda', ['build', `${tmp}/${name}.yoneda`, `${tmp}/${name}.docs`, `${tmp}/empty`]);
  const terms = run('build/vision', ['queries', `${dir}/${name}.model`], lines(classes.map(words))).split('\n');
  assert.equal(terms.pop(), '');
  const sql = terms.map((s, q) => {
    assert(/^[a-z0-9_ ]*$/.test(s));
    return s ? `SELECT ${q}, id FROM yoneda_votes('v', '${s}', k=${test.length}) ORDER BY score DESC, id;` : '';
  });
  const out = run('build/duckdb', ['-unsigned', '-bail', '-noheader', '-csv'],
    `LOAD './build/yoneda.duckdb_extension';\nATTACH '${tmp}/${name}.yoneda' AS v (TYPE yoneda, READ_ONLY);\n` + lines(sql));
  const rankings = classes.map(() => []);
  for (const row of out.trim().split('\n').filter(Boolean)) {
    const [q, id] = row.split(',').map(Number);
    rankings[q].push(id);
  }
  report(name, rankings.map(ids => [...ids, ...test.map((_, i) => i + 1).filter(id => !ids.includes(id))]));
}
yoneda('yoneda_video', videoTrain, videoTest);
yoneda('yoneda_video_image', videoTrain.map((v, i) => `${v} ${imgTrain[i]}`), videoTest.map((v, i) => `${v} ${imgTest[i]}`));

// CLIP zero-shot: mean of normalized frame embeddings against one prompt per class.
env.allowRemoteModels = false;
const model = './build/vision-photo/model';
const options = { dtype: 'q8', device: 'cpu', session_options: { intraOpNumThreads: 2, interOpNumThreads: 1 } };
const processor = await AutoProcessor.from_pretrained(model);
const vision = await CLIPVisionModelWithProjection.from_pretrained(model, options);
const clips = [];
for (const pngs of testFrames) {
  const mean = new Float32Array(512);
  for (const png of pngs) {
    const { image_embeds } = await vision(await processor(await RawImage.read(png)));
    image_embeds.normalize(2, -1).data.forEach((x, k) => mean[k] += x / pngs.length);
  }
  clips.push(mean);
}
await vision.dispose();
const tokenizer = await AutoTokenizer.from_pretrained(model);
const text = await CLIPTextModelWithProjection.from_pretrained(model, options);
const prompts = classes.map(c => `a photo of a person doing ${words(c)}.`);
const { text_embeds } = await text(tokenizer(prompts, { padding: true, truncation: true }));
await text.dispose();
report('clip_zero_shot', text_embeds.normalize(2, -1).tolist().map(t => clips
  .map((v, j) => ({ id: j + 1, score: t.reduce((s, x, k) => s + x * v[k], 0) }))
  .sort((a, b) => b.score - a.score || a.id - b.id).map(r => r.id)));

// Chance: mean AP of 1,000 seeded random rankings. With classes of 4 to 11 clips
// this is well above the class prevalence.
let seed = 1;
const random = () => (seed = (seed * 16807) % 2147483647) / 2147483647;
let chance = 0;
for (let k = 0; k < 1000; ++k)
  chance += classes.reduce((sum, c) => {
    const ids = test.map((_, i) => i + 1);
    for (let i = ids.length - 1; i > 0; --i) {
      const j = Math.floor(random() * (i + 1));
      [ids[i], ids[j]] = [ids[j], ids[i]];
    }
    let hits = 0, ap = 0;
    ids.forEach((id, i) => { if (test[id - 1].cls === c) ap += ++hits / (i + 1); });
    return sum + ap / hits / classes.length;
  }, 0) / 1000;
console.log('random ranking'.padEnd(22), `mAP=${chance.toFixed(3)}`);
writeFileSync(`${dir}/results.json`, JSON.stringify({ classes, test: test.map(c => c.cls), results }) + '\n');
