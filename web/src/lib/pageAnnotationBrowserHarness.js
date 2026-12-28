// 批注的真浏览器测试共用:起一个无头 Chromium,通过 CDP 在隔离世界里跑批注运行时。
// 鼠标和键盘都走 Input.dispatch*,页内拿到的是可信事件,和用户真的点、真的敲一样。
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { once } from 'node:events';

export const extractRuntime = (name, delimiter) => fs.readFileSync(new URL(`../../../src/apps/desktop/${name}`, import.meta.url), 'utf8')
  .split(`R"${delimiter}(`).slice(1).map(part => part.split(`)${delimiter}"`)[0]).join('');

const webFile = (name) => fs.readFileSync(new URL(`../${name}`, import.meta.url), 'utf8').replaceAll('\r', '');
// 与主界面共用、编译时嵌进桌面壳的样式和气泡代码,拼法同 page_annotation_shared.cpp。
export const sharedAnnotationStyles = () => webFile('styles/slide-controls.css') + webFile('styles/annotations.css');
const bubbleModule = () => `(() => {${`\n${webFile('lib/annotationBubble.js')}`.replaceAll('\nexport ', '\n')
}return {path:ANNOTATION_BUBBLE_PATH, size:ANNOTATION_BUBBLE_SIZE, place:placeAnnotationMarks};})()`;
// 页内界面的完整源码,拼法同 page_annotation_session.hpp::page_annotation_runtime_expression。
export const annotationChromeSource = () => `${extractRuntime('page_annotation_chrome_runtime.hpp', 'ACECHROME')}(${
  JSON.stringify(sharedAnnotationStyles())}+${extractRuntime('page_annotation_chrome_styles.hpp', 'ACECSS')},${
  extractRuntime('page_annotation_card_runtime.hpp', 'ACECARD')},${
  extractRuntime('page_annotation_marks_runtime.hpp', 'ACEMARKS')}(${bubbleModule()}))`;

// 不起浏览器的测试用它代替页内界面:不画,只把「该画什么」留在 globalThis.annotationView。
export const viewOnlyChrome = `(env => {
  globalThis.annotationView = env.view;
  const nothing = () => {};
  return {configure:nothing, sync:nothing, refresh:nothing, settle:nothing, hold:nothing, leave:nothing, dispose:nothing,
    intent:() => null, escape:() => false, pointed:() => false};
})`;

export async function openAnnotationBrowser() {
  const executable = process.env.ACECODE_TEST_BROWSER || 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe';
  assert.ok(fs.existsSync(executable), 'Set ACECODE_TEST_BROWSER to a Chromium-compatible browser executable');
  const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'acecode-annotation-'));
  const child = spawn(executable, ['--headless=new', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
    '--disable-background-mode', '--disable-breakpad', '--remote-debugging-port=0', `--user-data-dir=${profile}`, 'about:blank'], { windowsHide: true, stdio: 'ignore' });
  const exited = once(child, 'exit');
  let socket;
  let sequence = 0;
  const pending = new Map();
  const request = (method, params = {}) => new Promise((resolve, reject) => {
    const id = ++sequence;
    const timeout = setTimeout(() => { pending.delete(id); reject(new Error(`CDP timeout: ${method}`)); }, 15000);
    pending.set(id, { resolve, reject, timeout });
    socket.send(JSON.stringify({ id, method, params }));
  });
  const evaluate = async (expression, contextId) => {
    const response = await request('Runtime.evaluate', { expression, ...(contextId ? { contextId } : {}), returnByValue: true, awaitPromise: true });
    assert.equal(response.exceptionDetails, undefined, JSON.stringify(response.exceptionDetails));
    return response.result.value;
  };
  const close = async () => {
    if (socket?.readyState === WebSocket.OPEN) await request('Browser.close').catch(() => {});
    socket?.close();
    const stopped = await Promise.race([exited.then(() => true), new Promise(resolve => setTimeout(() => resolve(false), 5000))]);
    if (!stopped) { child.kill(); await exited; }
    try { fs.rmSync(profile, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }); } catch { /* 杀毒软件占着时留给系统清理 */ }
  };
  try {
    const portFile = path.join(profile, 'DevToolsActivePort');
    const deadline = Date.now() + 20000;
    let port;
    while (!port && Date.now() < deadline) {
      try {
        const candidate = fs.readFileSync(portFile, 'utf8').split('\n')[0].trim();
        if (/^\d+$/.test(candidate)) port = candidate;
      } catch (error) {
        if (!['ENOENT', 'EBUSY'].includes(error.code)) throw error;
      }
      if (!port) await new Promise(resolve => setTimeout(resolve, 100));
    }
    assert.ok(port, 'Headless browser did not expose its debugging endpoint');
    const pages = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
    socket = new WebSocket(pages.find(page => page.type === 'page').webSocketDebuggerUrl);
    socket.addEventListener('message', event => {
      const message = JSON.parse(event.data);
      const waiter = pending.get(message.id);
      if (!waiter) return;
      clearTimeout(waiter.timeout);
      pending.delete(message.id);
      if (message.error) waiter.reject(new Error(JSON.stringify(message.error)));
      else waiter.resolve(message.result);
    });
    await once(socket, 'open');
    await request('Page.enable');
  } catch (error) {
    await close();
    throw error;
  }
  const isolatedWorld = async worldName => {
    const tree = await request('Page.getFrameTree');
    return (await request('Page.createIsolatedWorld', {
      frameId: tree.frameTree.frame.id, worldName, grantUniveralAccess: false,
    })).executionContextId;
  };
  const mouse = (type, x, y, extra = {}) => request('Input.dispatchMouseEvent', { type, x, y, button: 'left', clickCount: 1, ...extra });
  const move = (x, y, buttons = 0) => mouse('mouseMoved', x, y, { button: buttons ? 'left' : 'none', buttons, clickCount: 0 });
  const click = async (x, y) => {
    await move(x, y);
    await mouse('mousePressed', x, y, { buttons: 1 });
    await mouse('mouseReleased', x, y);
  };
  const codes = { Enter: 13, Escape: 27, Tab: 9, Backspace: 8, a: 65, ArrowDown: 40 };
  const press = async (key, { modifiers = 0, autoRepeat = false, keyCode = codes[key] } = {}) => {
    const text = key === 'Enter' && keyCode !== 229 && !(modifiers & 6) ? '\r' : undefined;
    const common = { key, code: key.length === 1 ? `Key${key.toUpperCase()}` : key, windowsVirtualKeyCode: keyCode, modifiers };
    await request('Input.dispatchKeyEvent', { type: text ? 'keyDown' : 'rawKeyDown', ...common, autoRepeat, ...(text ? { text } : {}),
      ...(key === 'a' && modifiers & 2 ? { commands: ['selectAll'] } : {}) });
    await request('Input.dispatchKeyEvent', { type: 'keyUp', ...common });
  };
  const type = async value => {
    for (const text of value) {
      await request('Input.dispatchKeyEvent', { type: 'keyDown', text, key: text });
      await request('Input.dispatchKeyEvent', { type: 'keyUp', key: text });
    }
  };
  return { request, evaluate, isolatedWorld, mouse, move, click, press, type, close };
}
