import assert from 'node:assert/strict';
import { openSeasonalTheme, previousAppearancePatch, seasonalThemeFor } from './seasonalTheme.js';

async function run(name, fn) { await fn(); console.log(`[pass] ${name}`); }

const NEW_YEAR = 'new-year-2027';
const preferences = { theme: 'light', color_theme: 'blue', font_size: 'medium' };
const previous = { color_theme: 'blue', theme_variant: 'red', code_theme: 'light' };
// recorded 是 daemon 记着的旧外观:null = 用户已经选好。
function fixture({ claimed = true, colorTheme = 'blue', recorded = previous, save = () => true, duringClaim } = {}) {
  let current = { colorTheme, themeVariant: 'red', codeTheme: 'light' };
  const calls = [];
  return {
    calls,
    current: () => current,
    args: {
      date: new Date(2027, 0, 1, 9),
      preferences,
      claim: async (id) => { calls.push(['claim', id]); duringClaim?.((next) => { current = next; }); return { id, claimed, previous: recorded }; },
      read: async (id) => { calls.push(['read', id]); return { id, claimed: false, previous: recorded }; },
      settle: async (id) => { calls.push(['settle', id]); },
      current: () => current,
      change: async (patch, options) => { calls.push(['change', patch, options]); if (save()) current = { ...current, ...patch, codeTheme: 'auto' }; },
    },
  };
}

// 场景:用户在不同日期打开程序。
// 期望:只在 2026-12-31 到 2027-01-10(按本机日历,首尾都算)之间认元旦主题;提前几天、十一号以后、别的年份都不认。
await run('the New Year theme is seasonal only around New Year 2027', () => {
  assert.equal(seasonalThemeFor(new Date(2026, 11, 30, 23, 59)), null);
  assert.equal(seasonalThemeFor(new Date(2026, 11, 31, 0, 0)), NEW_YEAR);
  assert.equal(seasonalThemeFor(new Date(2027, 0, 10, 23, 59)), NEW_YEAR);
  assert.equal(seasonalThemeFor(new Date(2027, 0, 11, 0, 0)), null);
  assert.equal(seasonalThemeFor(new Date(2028, 0, 1)), null);
});

// 场景:元旦那天第一次打开。
// 期望:领取成功就换上,保存时带着刚取回的外观做比对(别的窗口先改过时由 daemon 拒绝);返回待选状态供两个按钮用,
// 「还原」把一起变的主题风格和代码明暗也放回去。
await run('the first open switches once and asks for a choice', async () => {
  const f = fixture();
  assert.deepEqual(await openSeasonalTheme(f.args), { id: NEW_YEAR, previous, applied: true });
  assert.deepEqual(f.calls, [['claim', NEW_YEAR], ['change', { colorTheme: NEW_YEAR }, { silent: true, expectedAppearance: preferences }]]);
  assert.deepEqual(previousAppearancePatch(previous), { colorTheme: 'blue', themeVariant: 'red', codeTheme: 'light' });
});

// 场景:换上之后没点按钮就关掉程序,节日里或一个月后再打开。
// 期望:不再换主题,但按钮还在、还原的仍是最初那个主题;已经选好、或者已经在用别的主题时就不再问。
await run('an unanswered choice comes back on later opens, even after the season', async () => {
  const waiting = fixture({ claimed: false, colorTheme: NEW_YEAR });
  assert.deepEqual(await openSeasonalTheme(waiting.args), { id: NEW_YEAR, previous, applied: false });
  assert.deepEqual(waiting.calls, [['claim', NEW_YEAR]]);
  const late = fixture({ colorTheme: NEW_YEAR });
  assert.deepEqual(await openSeasonalTheme({ ...late.args, date: new Date(2027, 1, 1) }), { id: NEW_YEAR, previous, applied: false });
  assert.deepEqual(late.calls, [['read', NEW_YEAR]]);
  assert.equal(await openSeasonalTheme(fixture({ claimed: false, colorTheme: NEW_YEAR, recorded: null }).args), null);
  assert.equal(await openSeasonalTheme(fixture({ claimed: false, colorTheme: 'orange' }).args), null);
});

// 场景:节日过后才升级的人。
// 期望:什么请求都不发,主题不变。
await run('opening after the season leaves other themes alone', async () => {
  const f = fixture();
  assert.equal(await openSeasonalTheme({ ...f.args, date: new Date(2027, 2, 1) }), null);
  assert.deepEqual(f.calls, []);
});

// 场景:领取还没回来用户已经选了别的主题;领取时本来就在用元旦主题;保存被拒。
// 期望:都以现状为准,并把选择标成已做,之后不再出现按钮。
await run('a user choice, the same theme and a refused save all count as settled', async () => {
  const raced = fixture({ duringClaim: (set) => set({ colorTheme: 'orange', themeVariant: '', codeTheme: 'auto' }) });
  assert.equal(await openSeasonalTheme(raced.args), null);
  assert.equal(raced.current().colorTheme, 'orange');
  const same = fixture({ colorTheme: NEW_YEAR });
  assert.equal(await openSeasonalTheme(same.args), null);
  for (const f of [raced, same]) assert.deepEqual(f.calls, [['claim', NEW_YEAR], ['settle', NEW_YEAR]]);
  const refused = fixture({ save: () => false });
  assert.equal(await openSeasonalTheme(refused.args), null);
  assert.deepEqual(refused.calls.at(-1), ['settle', NEW_YEAR]);
});
