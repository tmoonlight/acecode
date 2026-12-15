// 新插件名单的页面级存储:侧栏、设置导航和插件页共用一份。第一次有组件订阅时才开始取数:
// 先 GET 一次,之后跟着 WS 推送;连接(重新)建立时再 GET 一次,补上断线期间漏掉的推送
// (推送只发给本机连接,远程打开的页面靠这两次 GET)。

import { api } from './api.js';
import { connection } from './connection.js';
import { normalizePluginNews, pluginNewsFromMessage, samePluginNews, withoutPluginNews } from './pluginNews.js';

let current = normalizePluginNews([]);
let started = false;
// 后发出的请求 / 后到的推送为准:每次取数或推送都推进版本号,晚到的旧结果丢掉。
let revision = 0;
const listeners = new Set();

function set(next) {
  const names = normalizePluginNews(next);
  if (samePluginNews(current, names)) return;
  current = names;
  for (const listener of listeners) listener();
}

function refresh() {
  const request = ++revision;
  api.getPluginNews()
    .then((data) => { if (request === revision) set(data); })
    .catch(() => {});
}

function start() {
  if (started) return;
  started = true;
  refresh();
  connection.addEventListener('message', (event) => {
    const names = pluginNewsFromMessage(event.detail);
    if (!names) return;
    revision += 1;
    set(names);
  });
  connection.addEventListener('open', refresh);
}

export function subscribePluginNews(listener) {
  start();
  listeners.add(listener);
  return () => listeners.delete(listener);
}

export function getPluginNews() {
  return current;
}

// 用户看过了这些新插件:本地立刻去掉,再告诉 daemon(其它窗口经推送跟上)。
export function acknowledgePluginNews(names) {
  const seen = normalizePluginNews(names);
  if (!seen.length) return;
  const request = ++revision;
  set(withoutPluginNews(current, seen));
  api.markPluginNewsSeen(seen)
    .then((data) => { if (request === revision) set(data); })
    .catch(() => {});
}
