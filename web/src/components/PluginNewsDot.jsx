// 新插件红点:侧栏「插件」、设置「插件」的图标右上角(PluginNewsDot,自己订阅名单,
// 不让整个侧栏跟着重渲染),以及官方插件卡片的图标右上角(NewDot)。父元素要是 relative。

import { useSyncExternalStore } from 'react';
import { clsx } from '../lib/format.js';
import { getPluginNews, subscribePluginNews } from '../lib/pluginNewsStore.js';

export function usePluginNews() {
  return useSyncExternalStore(subscribePluginNews, getPluginNews, getPluginNews);
}

export function NewDot({ label, className }) {
  return (
    <span role="img" aria-label={label} data-plugin-news-dot="true"
      className={clsx('pointer-events-none absolute h-2 w-2 rounded-full bg-danger', className)} />
  );
}

export function PluginNewsDot({ className }) {
  const news = usePluginNews();
  if (!news.length) return null;
  return <NewDot label="有新插件" className={className} />;
}
