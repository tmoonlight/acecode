import { useCallback, useEffect, useRef, useState } from 'react';
import { toast } from '../components/Toast.jsx';
import { api } from './api.js';
import { isInstalledColorTheme } from './colorTheme.js';
import { openSeasonalTheme, previousAppearancePatch } from './seasonalTheme.js';

// 节日主题的自动启用与「还原旧主题 / 使用该主题」。controller 是外观持久化控制器,
// prepare 先把主题的配色和图片读进来;sessionOpen 表示正停在某个会话里(升级后会直接回到上次的会话,看不到首页的按钮)。
export function useSeasonalTheme({ controller, prepare, colorTheme, sessionOpen }) {
  const [choice, setChoice] = useState(null);
  const pending = useRef(null);
  const announced = useRef(false);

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

  // 选好了:按钮、提示里的按钮、在设置里改选主题都走这里,后到的不再起作用。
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
  useEffect(() => {
    if (!active?.applied || !sessionOpen || announced.current) return undefined;
    const timer = setTimeout(() => {
      announced.current = true;
      toast({
        text: '新年快乐，已换上元旦主题',
        duration: 15000,
        actions: [
          { label: '还原旧主题', onClick: restore },
          { label: '使用该主题', primary: true, onClick: () => { settle(); } },
        ],
      });
    }, 1200);
    return () => clearTimeout(timer);
  }, [active, sessionOpen, restore, settle]);

  return { active, open, settle, restore };
}
