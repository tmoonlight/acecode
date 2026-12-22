// 演讲者窗口和观众窗口之间的通道。观众窗口是同一个应用的另一个页面(地址带 ace_show=1),自己打开文件、自己画,
// 只从演讲者窗口拿「放到哪了」;在观众窗口里点鼠标、按键会传回来。桌面壳按 ace_panel= 把它开成独立窗口。
import { PANEL_WINDOW_QUERY_KEY, canOpenPanelWindow, closePanelWindow, newPanelWindowId, panelWindowHostIdFromSearch } from '../panelWindow.js';

const SHOW_QUERY_KEY = 'ace_show';
const HELLO_RETRY_MS = 500;

export function audienceShowId(search = '') {
  return new URLSearchParams(search).get(SHOW_QUERY_KEY) === '1' ? panelWindowHostIdFromSearch(search) : '';
}

export const canOpenAudienceWindow = canOpenPanelWindow;

const channelFor = (id) => new BroadcastChannel(`acecode.slide-show.${id}`);

// 页面活着就一直占着一把锁,对面排队等它:页面没了(关掉、重载、崩溃)锁自己放开。
// 不用定时问答判断:窗口被挡住时定时器会慢到一分钟一次,会把好好的放映关掉。
// onHeld 在占到以后调。返回放开它的函数,还没占到时就是不要了。
function holdLock(win, name, onHeld = () => {}) {
  let stopped = false;
  let release = () => {};
  const held = () => {
    if (stopped) return undefined;
    onHeld();
    return new Promise((resolve) => { release = resolve; });
  };
  if (win.navigator.locks) win.navigator.locks.request(name, held);
  else held();
  return () => {
    stopped = true;
    release();
  };
}
function whenReleased(win, name, callback) {
  const stop = new AbortController();
  win.navigator.locks?.request(name, { signal: stop.signal }, callback).catch(() => {});
  return () => stop.abort();
}

// 有第二块屏幕就开在那边并占满,没有就开一个普通大小的窗口。
async function placement(win) {
  const fallback = 'width=960,height=540';
  if (!win.screen?.isExtended || typeof win.getScreenDetails !== 'function') return fallback;
  const details = await win.getScreenDetails().catch(() => null);
  const other = details?.screens.find((screen) => screen !== details.currentScreen);
  return other ? `left=${other.availLeft},top=${other.availTop},width=${other.availWidth},height=${other.availHeight}` : fallback;
}

// 演讲者这边。welcome 是观众窗口打开文件需要的:{ token, cwd, path };share() 是现在放到哪了。
export class AudienceWindow {
  constructor({ welcome, share, onInput, onChange, win = window }) {
    Object.assign(this, { share, onChange, win });
    this.connected = false;
    this.id = newPanelWindowId(win.crypto);
    this.unlock = holdLock(win, `acecode-show-${this.id}`);
    this.channel = channelFor(this.id);
    this.channel.onmessage = ({ data }) => {
      if (data.type === 'input') onInput(data);
      else if (data.type === 'bye') this.setConnected(false);
      else if (data.type === 'hello') {
        this.channel.postMessage({ type: 'welcome', ...welcome, state: share() });
        this.setConnected(true);
        this.stopWatching?.();
        this.stopWatching = whenReleased(win, `acecode-show-${this.id}-audience`, () => this.setConnected(false));
      }
    };
  }

  async open() {
    const query = new URLSearchParams({ [PANEL_WINDOW_QUERY_KEY]: this.id, [SHOW_QUERY_KEY]: '1' });
    const features = await placement(this.win);
    this.win.open(`${this.win.location.origin}${this.win.location.pathname}?${query}`, `acecode-show-${this.id}`, `popup=1,noopener=1,${features}`);
  }

  setConnected(value) {
    if (this.connected === value) return;
    this.connected = value;
    this.onChange();
  }

  update() {
    if (this.connected) this.channel.postMessage({ type: 'state', state: this.share() });
  }

  close() {
    this.channel.postMessage({ type: 'end' });
    this.stopWatching?.();
    this.unlock();
    this.channel.close();
  }
}

// 观众那边。onWelcome 只调一次;演讲者窗口没了就关掉自己。返回 { input, stop }。
export function followShow(id, { onWelcome, onState, win = window }) {
  const channel = channelFor(id);
  const leave = () => closePanelWindow(win);
  let welcomed = false;
  let stopWatching = () => {};
  channel.onmessage = ({ data }) => {
    if (data.type === 'state') onState(data.state);
    else if (data.type === 'end') leave();
    else if (data.type === 'welcome' && !welcomed) {
      welcomed = true;
      stopWatching = whenReleased(win, `acecode-show-${id}`, leave);
      onWelcome(data);
    }
  };
  const hello = () => { if (!welcomed) channel.postMessage({ type: 'hello' }); };
  // 占到锁才报到:演讲者收到以后就去排这把锁,它要是先拿到,会以为这边已经关了。
  let timer = 0;
  const unlock = holdLock(win, `acecode-show-${id}-audience`, () => {
    timer = setInterval(hello, HELLO_RETRY_MS);
    hello();
  });
  const bye = () => channel.postMessage({ type: 'bye' });
  win.addEventListener('pagehide', bye);
  return {
    input: (message) => channel.postMessage({ type: 'input', ...message }),
    stop() {
      clearInterval(timer);
      stopWatching();
      unlock();
      win.removeEventListener('pagehide', bye);
      channel.close();
    },
  };
}
