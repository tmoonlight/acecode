import { isBundledColorTheme, NEW_YEAR_THEME_ID } from './colorTheme.js';

// 节日主题:节日那几天第一次打开时自动换上,每台电脑只有一次。换上之后首页右下角有「还原旧主题」
// 「使用该主题」两个按钮,点了哪个都算选好;没点就关掉程序,下次打开还在(原来的外观由 daemon 记着)。
// 日期按本机日历,首尾两天都算;过了这段时间才升级的人不会被换。
export const SEASONAL_THEMES = Object.freeze([
  Object.freeze({ id: NEW_YEAR_THEME_ID, from: '2026-12-31', to: '2027-01-10' }),
]);

export function seasonalThemeFor(date) {
  const two = (value) => String(value).padStart(2, '0');
  const today = `${date.getFullYear()}-${two(date.getMonth() + 1)}-${two(date.getDate())}`;
  return SEASONAL_THEMES.find((theme) => today >= theme.from && today <= theme.to)?.id || null;
}

// 还没做的选择:{ id, previous, applied },applied 表示就是这一次打开换上的。不用选时返回 null。
// preferences 是刚从 daemon 取回、已经恢复到界面上的外观;领取和保存之间用户自己改过外观
// (这个窗口或别的窗口),以用户的为准。
export async function openSeasonalTheme({ date = new Date(), preferences, claim, read, settle, current, change }) {
  const id = seasonalThemeFor(date);
  let record = null;
  if (id) {
    const before = current();
    record = await claim(id);
    if (record?.claimed === true) {
      if (current() === before && before.colorTheme !== id) {
        await change({ colorTheme: id }, { silent: true, expectedAppearance: preferences });
        if (current().colorTheme === id) return { id, previous: record.previous, applied: true };
      }
      await settle(id);
      return null;
    }
  }
  const active = current().colorTheme;
  if (!isBundledColorTheme(active)) return null;
  if (active !== id) record = await read(active);
  return record?.previous ? { id: active, previous: record.previous, applied: false } : null;
}

// 还原:自动换主题时一起变的几项(主题风格、代码明暗)也放回去。
export function previousAppearancePatch(previous) {
  return { colorTheme: previous.color_theme, themeVariant: previous.theme_variant, codeTheme: previous.code_theme };
}
