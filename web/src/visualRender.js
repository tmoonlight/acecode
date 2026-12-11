// 消息通道的图片渲染页(visual-render.html):daemon 用无头浏览器打开它,把回复里的
// ```visual / ```mermaid 图画出来再截图,作为图片消息发给 IM(docs/channel-platform-plugin.md)。
//
// 图的源码经一次性的本机地址 /api/visual-render/<token> 取得(token 在地址的 # 后面)。
// visual 用与对话里相同的隔离框(sandbox 只有 allow-scripts,srcdoc 第一行是 CSP),
// mermaid 用对话里相同的渲染与检查;一律浅色主题。画完在 <body data-state="done">。
import {
  INLINE_VISUAL_PROTOCOL,
  buildInlineVisualSrcdoc,
  clampInlineVisualHeight,
  inlineVisualMessage,
  readInlineVisualTheme,
} from './lib/inlineVisualFrame.js';
import { isInlineVisualLibrary, loadInlineVisualLibrary } from './lib/inlineVisualLibraries.js';
import { createMermaidRenderAdapter } from './lib/mermaidRenderer.js';

const host = document.getElementById('figure');

function finish(state) {
  document.body.dataset.state = state;
}

function renderVisual(source) {
  const iframe = document.createElement('iframe');
  iframe.setAttribute('sandbox', 'allow-scripts');
  iframe.setAttribute('title', 'figure');
  iframe.style.height = '40px';
  iframe.srcdoc = buildInlineVisualSrcdoc({ theme: readInlineVisualTheme() });
  window.addEventListener('message', (event) => {
    if (event.source !== iframe.contentWindow) return;
    const message = inlineVisualMessage(event.data);
    if (!message) return;
    const post = (payload) => iframe.contentWindow?.postMessage({ ace_visual: INLINE_VISUAL_PROTOCOL, ...payload }, '*');
    if (message.type === 'ready') {
      post({ type: 'theme', ...readInlineVisualTheme() });
      post({ type: 'render', code: source, final: true });
    } else if (message.type === 'size') {
      const height = clampInlineVisualHeight(message.height);
      if (height) iframe.style.height = `${height}px`;
    } else if (message.type === 'rendered') {
      finish('done');
    } else if (message.type === 'library') {
      const request = message.request;
      if (!Number.isSafeInteger(request)) return;
      const reply = (code) => post({ type: 'library', request, code });
      if (!isInlineVisualLibrary(message.name)) {
        reply(null);
        return;
      }
      loadInlineVisualLibrary(message.name).then(reply, () => reply(null));
    } else if (message.type === 'error') {
      finish('error');
    }
  });
  host.append(iframe);
}

async function renderMermaid(source) {
  const result = await createMermaidRenderAdapter()(source, 'light');
  if (!result?.svg) {
    finish('error');
    return;
  }
  const image = document.createElement('img');
  image.alt = '';
  image.src = `data:image/svg+xml;charset=utf-8,${encodeURIComponent(result.svg)}`;
  if (result.width) image.style.width = `${Math.min(720, Math.round(result.width))}px`;
  image.addEventListener('load', () => finish('done'), { once: true });
  host.append(image);
}

async function main() {
  const token = new URLSearchParams(window.location.hash.slice(1)).get('token') || '';
  if (!token) {
    finish('missing');
    return;
  }
  const response = await fetch(`/api/visual-render/${encodeURIComponent(token)}`, { cache: 'no-store' });
  if (!response.ok) {
    finish('missing');
    return;
  }
  const figure = await response.json();
  const source = String(figure?.source || '');
  if (figure?.kind === 'mermaid') await renderMermaid(source);
  else renderVisual(source);
}

main().catch(() => finish('error'));
