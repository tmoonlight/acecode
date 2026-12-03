// 插件特效层:用户发起的一轮对话结束时,按已启用插件声明的特效盖一层全窗口、点击穿透的
// 隔离框播放插件页面,到时间移除。启用状态与选项每次触发时按会话所在目录现取。

import { useEffect, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import {
  buildPluginEffectSrcdoc,
  effectsForEvent,
  normalizeEffectList,
  PLUGIN_TURN_END_EVENT,
  pluginEffectKey,
} from '../lib/pluginEffects.js';

const LAYER_STYLE = {
  position: 'fixed',
  inset: 0,
  width: '100vw',
  height: '100vh',
  border: 0,
  pointerEvents: 'none',
  background: 'transparent',
  colorScheme: 'normal',
  zIndex: 2147483000,
};

export function PluginEffectsLayer() {
  const [playing, setPlaying] = useState([]);
  const sequenceRef = useRef(0);

  useEffect(() => {
    let disposed = false;
    const timers = new Set();
    const play = async (event) => {
      const eventName = event?.detail?.event || 'Stop';
      const scope = { session: event?.detail?.sessionId || '', workspace: event?.detail?.workspace || '' };
      let effects = [];
      try {
        effects = effectsForEvent(normalizeEffectList(await api.listPluginEffects(scope)), eventName);
      } catch {
        return;
      }
      for (const effect of effects) {
        let html = '';
        try {
          html = await api.getPluginEffectPage(effect.plugin, effect.name, scope);
        } catch {
          continue;
        }
        if (disposed) return;
        sequenceRef.current += 1;
        const key = pluginEffectKey(effect, sequenceRef.current);
        const srcdoc = buildPluginEffectSrcdoc(html);
        setPlaying((prev) => [...prev, { key, srcdoc }]);
        const timer = setTimeout(() => {
          timers.delete(timer);
          setPlaying((prev) => prev.filter((item) => item.key !== key));
        }, effect.durationMs);
        timers.add(timer);
      }
    };
    window.addEventListener(PLUGIN_TURN_END_EVENT, play);
    return () => {
      disposed = true;
      window.removeEventListener(PLUGIN_TURN_END_EVENT, play);
      for (const timer of timers) clearTimeout(timer);
    };
  }, []);

  if (playing.length === 0) return null;
  return playing.map((item) => (
    <iframe
      key={item.key}
      title="plugin effect"
      aria-hidden="true"
      tabIndex={-1}
      sandbox="allow-scripts"
      referrerPolicy="no-referrer"
      srcDoc={item.srcdoc}
      style={LAYER_STYLE}
    />
  ));
}
