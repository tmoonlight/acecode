import { useCallback, useRef, useState } from 'react';
import { api } from './api.js';
import { isInstalledColorTheme } from './colorTheme.js';
import { openSeasonalTheme, previousAppearancePatch } from './seasonalTheme.js';

// 节日主题的自动启用与「还原旧主题 / 使用该主题」。controller 是外观持久化控制器,
// prepare 先把主题的配色和图片读进来。换上时不弹提示(用户要求只留首页右下角的按钮):
// 停在会话里也不说,回到首页就看得到。
export function useSeasonalTheme({ controller, prepare, colorTheme }) {
  const [choice, setChoice] = useState(null);
  const pending = useRef(null);

  const open = useCallback(async (preferences) => {
    const next = await openSeasonalTheme({
      preferences,
      claim: (id) => api.claimSeasonalTheme(id),
      read: (id) => api.readSeasonalTheme(id),
      settle: (id) => api.settleSeasonalTheme(id),
      current: () => controller().current(),
      change: (patch, options) => controller().change(patch, options),
    });
    pending.current = next;
    setChoice(next);
  }, [controller]);

  // 选好了:两个按钮、在设置里改选主题都走这里,后到的不再起作用。
  const settle = useCallback(() => {
    const done = pending.current;
    pending.current = null;
    setChoice(null);
    if (done) void api.settleSeasonalTheme(done.id).catch(() => {});
    return done;
  }, []);
  const restore = useCallback(async () => {
    const done = settle();
    if (!done) return;
    const patch = previousAppearancePatch(done.previous);
    // 旧主题是下载的或自定义的:资源读好再换,不会先闪一下默认配色。读不到也照换,由保存那一步报错。
    if (isInstalledColorTheme(patch.colorTheme)) await prepare(patch.colorTheme).catch(() => {});
    await controller().change(patch);
  }, [controller, prepare, settle]);

  const active = choice?.id === colorTheme ? choice : null;

  return { active, open, settle, restore };
}
