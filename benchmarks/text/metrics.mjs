import assert from 'node:assert/strict';

// trec_eval ndcg_cut uses the grade itself, not 2^grade - 1.
export function metrics(grades, ranked) {
  const dcg = gains => gains.slice(0, 10).reduce((sum, g, i) => sum + g / Math.log2(i + 2), 0);
  const ideal = [...grades.values()].filter(g => g > 0).sort((a, b) => b - a);
  assert(ideal.length > 0);
  assert.equal(new Set(ranked).size, ranked.length, 'Duplicate hit');
  const gains = ranked.map(id => grades.get(id) ?? 0);
  const recall = k => gains.slice(0, k).filter(g => g > 0).length / ideal.length;
  return [dcg(gains) / dcg(ideal), recall(10), recall(100)];
}
