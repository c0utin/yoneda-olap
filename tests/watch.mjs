import { spawn, execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, watch } from 'node:fs';
import { once } from 'node:events';
import assert from 'node:assert/strict';

const tmp = mkdtempSync('build/watch-');
const db = `${tmp}/index`;
const sql = statement => execFileSync('build/duckdb', ['-unsigned', '-bail', '-list', '-noheader',
  '-c', `LOAD './build/yoneda.duckdb_extension'; ${statement}`], {encoding: 'utf8'}).trim();
const append = i => `COPY (SELECT 'row ${i}') TO '${db}' (FORMAT yoneda);`;
let worker, watcher, timer;
try {
  sql(Array.from({ length: 7 }, (_, i) => append(i + 1)).join(' '));
  const compacted = new Promise((resolve, reject) => {
    timer = setTimeout(() => reject(Error('Compaction timed out')), 10000);
    watcher = watch(db, (_, name) => {
      if (name === 'CURRENT' && readFileSync(`${db}/CURRENT`, 'utf8').trim().split('\n').length === 3) resolve();
    });
  });
  worker = spawn('build/yoneda', ['watch', db], {stdio: 'inherit'});
  const exit = once(worker, 'exit');
  sql(append(8));
  await compacted;
  watcher.close();
  const rows = sql(`ATTACH '${db}' AS y (TYPE yoneda, READ_ONLY);
    SELECT count(*) FROM yoneda_search('y','row') WHERE body='row '||id;`);
  assert.equal(rows, '8');
  worker.kill();
  assert.deepEqual(await exit, [null, 'SIGTERM']);
  console.log('Background compaction preserved all IDs');
} finally {
  clearTimeout(timer);
  watcher?.close();
  if (worker?.exitCode === null) worker.kill();
  rmSync(tmp, {recursive: true, force: true});
}
