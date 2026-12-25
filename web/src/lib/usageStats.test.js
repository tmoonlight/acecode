import assert from 'node:assert/strict';
import { formatTurnTokens, formatUsageTokens, normalizeUsageStats, usageDataNote } from './usageStats.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('normalizeUsageStats maps summary, models, workspaces and estimates', () => {
  const stats = normalizeUsageStats({
    summary: {
      records: 3,
      estimated_records: 1,
      session_count: 2,
      totals: {
        prompt_tokens: 1000,
        completion_tokens: 300,
        total_tokens: 1300,
        cache_read_tokens: 200,
        reasoning_tokens: 50,
      },
    },
    daily: [
      { date: '2026-06-05', tokens: 100, records: 1, totals: { total_tokens: 100 } },
      { date: '2026-06-06', tokens: 1200, records: 2, estimated_records: 1, totals: { total_tokens: 1200 } },
    ],
    models: [
      { label: 'small', records: 1, totals: { total_tokens: 100 } },
      { label: 'large', records: 2, estimated_records: 1, totals: { total_tokens: 1200 } },
    ],
    workspaces: [
      { workspace_hash: 'w1', workspace_name: 'repo', records: 3, totals: { total_tokens: 1300 } },
    ],
    metadata: { days: 7, forward_only: true },
  });

  assert.equal(stats.hasData, true);
  assert.equal(stats.hasEstimates, true);
  assert.equal(stats.summary.totals.promptTokens, 1000);
  assert.equal(stats.summary.totals.totalTokens, 1300);
  assert.equal(stats.summary.estimatedRecords, 1);
  assert.equal(stats.maxDailyTokens, 1200);
  assert.equal(stats.models[0].label, 'large');
  assert.equal(stats.workspaces[0].workspaceName, 'repo');
  assert.match(usageDataNote(stats), /包含 1 条/);
});

run('normalizeUsageStats keeps empty state forward-only', () => {
  const stats = normalizeUsageStats({ summary: { records: 0, totals: {} }, metadata: { days: 30 } });
  assert.equal(stats.hasData, false);
  assert.equal(stats.daily.length, 0);
  assert.match(usageDataNote(stats), /从此版本开始记录/);
});

run('normalizeUsageStats accepts flat snake_case usage buckets', () => {
  const stats = normalizeUsageStats({
    summary: {
      records: 4,
      sessions: 2,
      input_tokens: 2000,
      output_tokens: 500,
      total_tokens: 2500,
    },
    daily: [
      { date: '2026-06-06', total_tokens: 2500 },
    ],
    models: [
      { model: 'gpt-4o', records: 4, input_tokens: 2000, output_tokens: 500, total_tokens: 2500 },
    ],
    workspaces: [
      { cwd: 'C:/repo', records: 4, total_tokens: 2500 },
    ],
  });

  assert.equal(stats.summary.totals.promptTokens, 2000);
  assert.equal(stats.summary.totals.completionTokens, 500);
  assert.equal(stats.summary.totals.totalTokens, 2500);
  assert.equal(stats.summary.sessionCount, 2);
  assert.equal(stats.daily[0].tokens, 2500);
  assert.equal(stats.models[0].totals.totalTokens, 2500);
  assert.equal(stats.workspaces[0].totals.totalTokens, 2500);
});

run('formatUsageTokens uses the active language to choose units before rounding', () => {
  for (const [tokens, chinese, english] of [
    [0, '0', '0'],
    [1_000, '1000', '1K'],
    [9_999, '9999', '10K'],
    [10_000, '1万', '10K'],
    [79_800, '7.98万', '79.8K'],
    [1_000_000, '100万', '1M'],
    [57_901_234, '5790.12万', '57.9M'],
    [99_999_999, '10000万', '100M'],
    [100_000_000, '1亿', '100M'],
    [150_000_000, '1.5亿', '150M'],
    [1_000_000_000, '10亿', '1000M'],
  ]) {
    assert.equal(formatUsageTokens(tokens, 'zh-CN'), chinese);
    assert.equal(formatUsageTokens(tokens, 'en-US'), english);
  }
});

// 触发场景:回复末尾栏显示一轮的 token 数。用户要求不用「7.05万」,改成 K / M / G 并保留两位小数。
// 期望行为:不足一千是原数;其余固定两位小数;舍入后满一千进到下一档。
run('formatTurnTokens uses K / M / G with two decimals in every language', () => {
  for (const [tokens, expected] of [
    [0, '0'], [999, '999'], [1_000, '1.00K'], [6_234, '6.23K'], [70_500, '70.50K'],
    [999_994, '999.99K'], [999_999, '1.00M'], [12_345_678, '12.35M'],
    [999_999_999, '1.00G'], [2_500_000_000, '2.50G'], [-5, '0'], ['x', '0'],
  ]) assert.equal(formatTurnTokens(tokens), expected);
});

run('formatUsageTokens keeps stable thresholds, precision, and safe inputs', () => {
  assert.equal(formatUsageTokens(0), '0');
  assert.equal(formatUsageTokens(999), '999');
  assert.equal(formatUsageTokens(1_000), '1K');
  assert.equal(formatUsageTokens(1_200), '1.2K');
  assert.equal(formatUsageTokens(1_250), '1.25K');
  assert.equal(formatUsageTokens(999_999), '1000K');
  assert.equal(formatUsageTokens(1_000_000), '1M');
  assert.equal(formatUsageTokens(1_500_000), '1.5M');
  assert.equal(formatUsageTokens(1_000_000_000), '1000M');
  assert.equal(formatUsageTokens(-10), '0');
  assert.equal(formatUsageTokens('not-a-number'), '0');
  assert.equal(formatUsageTokens(Number.POSITIVE_INFINITY), '0');
});
